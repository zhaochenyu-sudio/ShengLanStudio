#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <objbase.h>
#include <unknwn.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propsys.h>
#include <propvarutil.h>
#include <mmsystem.h>
#include <timeapi.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <algorithm>
#include <memory>

// ASIO SDK headers bundled with JUCE (ABI-only use; the driver binary is our own implementation).
#include "iasiodrv.h"

// {a45c254e-df1c-4efd-8020-67d146a850e0}, 14  (kPKEY_Device_FriendlyName)
    static const PROPERTYKEY kPKEY_Device_FriendlyName =
        { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };

namespace slasio
{
    // 64-bit COM CLSID / ASIO interface identifier for the ShengLan ASIO driver.
    // {D3A9C571-8B2E-4F64-9C71-2E5B6A4D8F10}
    static const GUID CLSID_ShengLanAsio =
        { 0xD3A9C571, 0x8B2E, 0x4F64, { 0x9C, 0x71, 0x2E, 0x5B, 0x6A, 0x4D, 0x8F, 0x10 } };

    static const wchar_t* const kDriverKeyName    = L"ShengLan ASIO";
    static const wchar_t* const kDriverDisplayName = L"声澜 ASIO";
    static const char*    const kDriverNameAscii  = "ShengLan ASIO";

    // {00000003-0000-0010-8000-00AA00389B71} KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
    static const GUID kSubTypeFloat =
        { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };

    static constexpr int kMinBufferSize = 64;
    static constexpr int kMaxBufferSize = 2048;

    inline int clampPreferredBuffer(int n)
    {
        static const int allowed[] = { 64, 128, 256, 512, 1024, 2048 };
        int best = 512;
        int bestDelta = 1 << 30;
        for (int a : allowed)
        {
            const int d = std::abs(a - n);
            if (d < bestDelta) { bestDelta = d; best = a; }
        }
        return best;
    }

    inline std::string toUtf8(const std::wstring& w)
    {
        if (w.empty()) return {};
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
        if (n <= 0) return {};
        std::string out((size_t)n, 0);
        WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), n, nullptr, nullptr);
        return out;
    }

    inline std::wstring fromUtf8(const std::string& s)
    {
        if (s.empty()) return {};
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
        if (n <= 0) return {};
        std::wstring out((size_t)n, 0);
        MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n);
        return out;
    }

    inline std::wstring getLocalAppDataDir()
    {
        wchar_t buf[MAX_PATH * 2] = {};
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
        if (n == 0 || n >= sizeof(buf) / sizeof(buf[0]))
            return L".";
        return std::wstring(buf);
    }

    inline void appendLogLine(const std::string& line)
    {
        static std::mutex logMutex;
        std::lock_guard<std::mutex> lock(logMutex);
        const std::wstring dir = getLocalAppDataDir() + L"\\ShengLanStudio";
        CreateDirectoryW(dir.c_str(), nullptr);
        const std::wstring path = dir + L"\\AsioDriver.log";
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"ab") != 0 || f == nullptr)
            return;
        SYSTEMTIME st; GetLocalTime(&st);
        char out[2304];
        const int len = snprintf(out, sizeof(out), "[%04d-%02d-%02d %02d:%02d:%02d.%03d] %s\n",
                                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, line.c_str());
        if (len > 0)
            fwrite(out, 1, (size_t)(std::min)(len, (int)sizeof(out) - 1), f);
        fclose(f);
    }

    inline void logf(const char* fmt, ...)
    {
        char buf[2048];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        buf[sizeof(buf) - 1] = 0;
        OutputDebugStringA(buf);
        OutputDebugStringA("\n");
        appendLogLine(buf);
    }

    inline const char* hrText(HRESULT hr, char* tmp, size_t n)
    {
        snprintf(tmp, n, "0x%08lX", (unsigned long)hr);
        return tmp;
    }

    struct EndpointInfo
    {
        std::wstring id;
        std::wstring name;
    };

    struct AsioConfig
    {
        std::wstring outputId;       // empty = system default render endpoint
        std::wstring inputId;        // empty = system default capture endpoint
        bool enableInput = true;
        int preferredBufferSize = 512;
    };

    inline std::wstring regString(HKEY key, const wchar_t* name, const std::wstring& def = {})
    {
        wchar_t buf[2048] = {};
        DWORD type = REG_SZ, size = sizeof(buf);
        if (RegQueryValueExW(key, name, nullptr, &type, (LPBYTE)buf, &size) == ERROR_SUCCESS && type == REG_SZ)
            return std::wstring(buf, wcsnlen(buf, 2047));
        return def;
    }

    inline DWORD regDword(HKEY key, const wchar_t* name, DWORD def)
    {
        DWORD type = REG_DWORD, val = def, size = sizeof(val);
        if (RegQueryValueExW(key, name, nullptr, &type, (LPBYTE)&val, &size) == ERROR_SUCCESS && type == REG_DWORD)
            return val;
        return def;
    }

    inline AsioConfig loadConfig()
    {
        AsioConfig cfg;
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\ShengLanStudio\\AsioDriver", 0, KEY_READ, &key) == ERROR_SUCCESS)
        {
            cfg.outputId = regString(key, L"OutputId");
            cfg.inputId = regString(key, L"InputId");
            cfg.enableInput = regDword(key, L"EnableInput", 1) != 0;
            cfg.preferredBufferSize = clampPreferredBuffer((int)regDword(key, L"BufferSize", 512));
            RegCloseKey(key);
        }
        return cfg;
    }

    inline bool saveConfig(const AsioConfig& cfg)
    {
        HKEY key = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\ShengLanStudio\\AsioDriver", 0, nullptr, 0,
                            KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
            return false;
        bool ok = true;
        auto setStr = [&](const wchar_t* name, const std::wstring& v) {
            if (RegSetValueExW(key, name, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t))) != ERROR_SUCCESS)
                ok = false;
        };
        auto setDword = [&](const wchar_t* name, DWORD v) {
            if (RegSetValueExW(key, name, 0, REG_DWORD, (const BYTE*)&v, sizeof(v)) != ERROR_SUCCESS)
                ok = false;
        };
        setStr(L"OutputId", cfg.outputId);
        setStr(L"InputId", cfg.inputId);
        setDword(L"EnableInput", cfg.enableInput ? 1 : 0);
        setDword(L"BufferSize", (DWORD)clampPreferredBuffer(cfg.preferredBufferSize));
        RegCloseKey(key);
        return ok;
    }

    inline std::vector<EndpointInfo> listEndpoints(EDataFlow flow)
    {
        std::vector<EndpointInfo> out;
        const HRESULT initHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IMMDeviceEnumerator* enumerator = nullptr;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      __uuidof(IMMDeviceEnumerator), (void**)&enumerator);
        if (FAILED(hr) || enumerator == nullptr)
        {
            logf("listEndpoints: CoCreateInstance enumerator failed 0x%08lX", (unsigned long)hr);
            return out;
        }

        IMMDeviceCollection* collection = nullptr;
        hr = enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &collection);
        if (SUCCEEDED(hr) && collection != nullptr)
        {
            UINT count = 0;
            collection->GetCount(&count);
            for (UINT i = 0; i < count; ++i)
            {
                IMMDevice* dev = nullptr;
                if (FAILED(collection->Item(i, &dev)) || dev == nullptr)
                    continue;
                EndpointInfo info;
                LPWSTR idStr = nullptr;
                if (SUCCEEDED(dev->GetId(&idStr)) && idStr != nullptr)
                {
                    info.id = idStr;
                    CoTaskMemFree(idStr);
                }
                IPropertyStore* ps = nullptr;
                if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps)) && ps != nullptr)
                {
                    PROPVARIANT pv;
                    PropVariantInit(&pv);
                    if (SUCCEEDED(ps->GetValue(kPKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal != nullptr)
                        info.name = pv.pwszVal;
                    PropVariantClear(&pv);
                    ps->Release();
                }
                if (info.name.empty()) info.name = info.id.empty() ? L"音频设备" : info.id;
                if (!info.id.empty()) out.push_back(std::move(info));
                dev->Release();
            }
            collection->Release();
        }
        enumerator->Release();
        if (SUCCEEDED(initHr))
            CoUninitialize();
        return out;
    }

    inline std::wstring endpointFriendlyName(IMMDevice* dev)
    {
        if (!dev) return {};
        IPropertyStore* ps = nullptr;
        std::wstring name;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps)) && ps != nullptr)
        {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(ps->GetValue(kPKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal != nullptr)
                name = pv.pwszVal;
            PropVariantClear(&pv);
            ps->Release();
        }
        return name;
    }

    // ASIO v2.3 error strings for debugging.
    inline const char* asioErrorName(ASIOError e)
    {
        switch (e)
        {
            case ASE_OK: return "ASE_OK";
            case ASE_SUCCESS: return "ASE_SUCCESS";
            case ASE_NotPresent: return "ASE_NotPresent";
            case ASE_HWMalfunction: return "ASE_HWMalfunction";
            case ASE_InvalidParameter: return "ASE_InvalidParameter";
            case ASE_InvalidMode: return "ASE_InvalidMode";
            case ASE_SPNotAdvancing: return "ASE_SPNotAdvancing";
            case ASE_NoClock: return "ASE_NoClock";
            case ASE_NoMemory: return "ASE_NoMemory";
            default: return "ASE_Unknown";
        }
    }
}