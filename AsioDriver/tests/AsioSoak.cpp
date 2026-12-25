// Minimal ASIO host smoke/soak test for the ShengLan ASIO driver.
#include <windows.h>
#include <objbase.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <atomic>
#include <chrono>
#include <thread>

#include "iasiodrv.h"

static const GUID CLSID_ShengLanAsio =
    { 0xD3A9C571, 0x8B2E, 0x4F64, { 0x9C, 0x71, 0x2E, 0x5B, 0x6A, 0x4D, 0x8F, 0x10 } };

static std::atomic<long> g_calls{0};
static std::atomic<long> g_resets{0};
static long g_block = 512;
static long g_outCh = 0;
static double g_rate = 48000.0;
static double g_phase = 0.0;
static bool g_sine = false;
static void* g_out0[2] = { nullptr, nullptr };
static void* g_out1[2] = { nullptr, nullptr };

static void hostBufferSwitch(long index, ASIOBool)
{
    void** bufs = (index & 1) ? g_out1 : g_out0;
    for (long c = 0; c < g_outCh; ++c)
    {
        float* p = (float*)bufs[c];
        if (!p) continue;
        for (long i = 0; i < g_block; ++i)
            p[i] = (g_sine && c == 0)
                ? (float)(0.12 * std::sin(g_phase + 6.283185307179586 * 440.0 * (double)i / g_rate))
                : 0.0f;
    }
    if (g_sine)
        g_phase += 6.283185307179586 * 440.0 * (double)g_block / g_rate;
    g_calls.fetch_add(1);
}

static ASIOTime* hostBufferSwitchTimeInfo(ASIOTime*, long index, ASIOBool now)
{
    hostBufferSwitch(index, now);
    return nullptr;
}

static void hostSampleRateChanged(ASIOSampleRate) {}

static long hostAsioMessage(long selector, long, void*, double*)
{
    if (selector == kAsioResetRequest) { g_resets.fetch_add(1); return 1; }
    return 0;
}

static bool runCase(IASIO* drv, long block, double rate, bool withInput, double seconds, bool sine)
{
    drv->stop();
    drv->disposeBuffers();

    long minB = 0, maxB = 0, prefB = 0, gran = 0;
    if (drv->getBufferSize(&minB, &maxB, &prefB, &gran) != ASE_OK) { std::printf("  getBufferSize FAIL\n"); return false; }
    if (block < minB || block > maxB) { std::printf("  block %ld out of range [%ld,%ld]\n", block, minB, maxB); return false; }
    if (drv->canSampleRate(rate) != ASE_OK) { std::printf("  rate %.0f not supported\n", rate); return false; }
    drv->setSampleRate(rate);

    long nIn = 0, nOut = 0;
    drv->getChannels(&nIn, &nOut);
    if (nOut < 2) { std::printf("  channels FAIL out=%ld\n", nOut); return false; }
    if (withInput && nIn < 2) nIn = 0;

    ASIOChannelInfo ci = {};
    ci.isInput = 0;
    ci.channel = 0;
    drv->getChannelInfo(&ci);
    const bool isFloat = (ci.type == ASIOSTFloat32LSB);

    std::vector<ASIOBufferInfo> infos;
    std::vector<std::vector<float>> storage;
    auto addChannel = [&](bool input, long ch) {
        storage.emplace_back((size_t)block, 0.0f);
        storage.emplace_back((size_t)block, 0.0f);
        ASIOBufferInfo bi = {};
        bi.isInput = input ? 1 : 0;
        bi.channelNum = ch;
        bi.buffers[0] = storage[storage.size() - 2].data();
        bi.buffers[1] = storage[storage.size() - 1].data();
        infos.push_back(bi);
    };

    if (withInput)
        for (long i = 0; i < nIn && i < 2; ++i) addChannel(true, i);
    const long outOffset = (long)infos.size();
    for (long i = 0; i < 2 && i < nOut; ++i) addChannel(false, i);

    g_block = block;
    g_rate = rate;
    g_sine = sine;
    g_phase = 0.0;
    g_calls.store(0);
    g_resets.store(0);
    g_outCh = 2;
    for (long i = 0; i < g_outCh; ++i)
    {
        g_out0[i] = infos[(size_t)outOffset + i].buffers[0];
        g_out1[i] = infos[(size_t)outOffset + i].buffers[1];
    }

    ASIOCallbacks cb = {};
    cb.bufferSwitch = &hostBufferSwitch;
    cb.bufferSwitchTimeInfo = &hostBufferSwitchTimeInfo;
    cb.sampleRateDidChange = &hostSampleRateChanged;
    cb.asioMessage = &hostAsioMessage;

    ASIOError e = drv->createBuffers(infos.data(), (long)infos.size(), block, &cb);
    if (e != ASE_OK) { std::printf("  createBuffers FAIL err=%d\n", (int)e); return false; }

    e = drv->start();
    if (e != ASE_OK) { std::printf("  start FAIL err=%d\n", (int)e); drv->disposeBuffers(); return false; }

    const auto start = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds((long)(seconds * 1000.0)));
    ASIOSamples sp = {}; ASIOTimeStamp ts = {};
    drv->getSamplePosition(&sp, &ts);
    const uint64_t pos = ((uint64_t)sp.hi << 32) | (uint64_t)sp.lo;
    drv->stop();
    const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const long calls = g_calls.load();
    drv->disposeBuffers();

    const double expected = elapsed * rate / (double)block;
    const double posSec = (double)pos / rate;
    const bool ok = calls > 5 && std::fabs((double)calls - expected) < expected * 0.25 + 8.0;
    std::printf("  %s block=%ld rate=%.0f %s%s calls=%ld expected~%.0f pos=%llu (%.2fs) resets=%ld\n",
                ok ? "PASS" : "FAIL", block, rate, isFloat ? "float32 " : "nonfloat ", withInput ? "2in+2out" : "2out",
                calls, expected, (unsigned long long)pos, posSec, g_resets.load());
    return ok;
}

int main(int argc, char** argv)
{
    if (argc > 1 && strcmp(argv[1], "panel") == 0)
    {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        IASIO* drv = nullptr;
        const HRESULT hr = CoCreateInstance(CLSID_ShengLanAsio, nullptr, CLSCTX_INPROC_SERVER, CLSID_ShengLanAsio, (void**)&drv);
        if (FAILED(hr) || !drv) { std::printf("CoCreateInstance FAIL hr=0x%08lX\n", (unsigned long)hr); return 2; }
        drv->init(nullptr);
        drv->controlPanel();
        drv->Release();
        CoUninitialize();
        return 0;
    }
    const double seconds = (argc > 1) ? atof(argv[1]) : 3.0;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IASIO* drv = nullptr;
    const HRESULT hr = CoCreateInstance(CLSID_ShengLanAsio, nullptr, CLSCTX_INPROC_SERVER, CLSID_ShengLanAsio, (void**)&drv);
    if (FAILED(hr) || !drv)
    {
        std::printf("CoCreateInstance FAIL hr=0x%08lX\n", (unsigned long)hr);
        return 2;
    }
    if (!drv->init(nullptr))
    {
        std::printf("init FAIL\n");
        drv->Release();
        return 3;
    }
    char name[256] = {}; char err[512] = {};
    drv->getDriverName(name);
    drv->getErrorMessage(err);
    std::printf("driver=%s version=0x%lX err=%s\n", name, drv->getDriverVersion(), err);

    bool allOk = true;
    allOk &= runCase(drv, 64, 48000, false, seconds, false);
    allOk &= runCase(drv, 128, 48000, false, seconds, false);
    allOk &= runCase(drv, 256, 48000, false, seconds, false);
    allOk &= runCase(drv, 512, 48000, false, seconds, true);
    allOk &= runCase(drv, 1024, 48000, false, seconds, false);
    allOk &= runCase(drv, 256, 44100, true, seconds, false);
    allOk &= runCase(drv, 512, 96000, false, seconds, false);

    drv->Release();
    CoUninitialize();
    std::printf("RESULT=%s\n", allOk ? "PASS" : "FAIL");
    return allOk ? 0 : 1;
}

