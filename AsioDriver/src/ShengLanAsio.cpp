// ShengLan ASIO Driver ("声澜 ASIO") — original 64-bit ASIO driver implementation.
// This is NOT a wrapper around any third-party ASIO driver: it implements IASIO directly
// and opens Windows audio endpoints through WASAPI (shared, event-driven, auto-convert).

#include "AsioCommon.h"

#include <limits>

namespace slasio
{
    // ------------------------------------------------------------------------
    // Stereo interleaved float ring buffer (single-thread owned).
    // ------------------------------------------------------------------------
    class StereoRing
    {
    public:
        void init(size_t maxFrames)
        {
            capFrames = (std::max)((size_t)16, maxFrames);
            data.assign(capFrames * 2, 0.0f);
            readFrame = writeFrame = countFrames = 0;
        }

        size_t size() const { return countFrames; }
        size_t capacity() const { return capFrames; }

        void clear()
        {
            readFrame = writeFrame = countFrames = 0;
            std::fill(data.begin(), data.end(), 0.0f);
        }

        void discardOldest(size_t frames)
        {
            if (frames >= countFrames)
            {
                readFrame = writeFrame = countFrames = 0;
                return;
            }
            readFrame = (readFrame + frames) % capFrames;
            countFrames -= frames;
        }

        void push(const float* src, size_t frames)
        {
            if (src == nullptr || frames == 0 || capFrames == 0)
                return;
            if (frames >= capFrames)
            {
                src += (frames - capFrames) * 2;
                frames = capFrames;
                clear();
            }
            if (countFrames + frames > capFrames)
                discardOldest(countFrames + frames - capFrames);

            const size_t first = (std::min)(frames, capFrames - writeFrame);
            std::memcpy(&data[writeFrame * 2], src, first * 2 * sizeof(float));
            if (frames > first)
                std::memcpy(&data[0], src + first * 2, (frames - first) * 2 * sizeof(float));
            writeFrame = (writeFrame + frames) % capFrames;
            countFrames += frames;
        }

        void pushSilence(size_t frames)
        {
            if (frames == 0 || capFrames == 0)
                return;
            if (frames > capFrames)
                frames = capFrames;
            if (countFrames + frames > capFrames)
                discardOldest(countFrames + frames - capFrames);

            auto zeroChunk = [this](size_t startFrame, size_t n) {
                for (size_t i = 0; i < n; ++i)
                {
                    data[(startFrame + i) * 2] = 0.0f;
                    data[(startFrame + i) * 2 + 1] = 0.0f;
                }
            };
            const size_t first = (std::min)(frames, capFrames - writeFrame);
            zeroChunk(writeFrame, first);
            if (frames > first)
                zeroChunk(0, frames - first);
            writeFrame = (writeFrame + frames) % capFrames;
            countFrames += frames;
        }

        size_t pop(float* dst, size_t frames)
        {
            if (dst == nullptr || frames == 0 || countFrames == 0)
                return 0;
            const size_t n = (std::min)(frames, countFrames);
            const size_t first = (std::min)(n, capFrames - readFrame);
            std::memcpy(dst, &data[readFrame * 2], first * 2 * sizeof(float));
            if (n > first)
                std::memcpy(dst + first * 2, &data[0], (n - first) * 2 * sizeof(float));
            readFrame = (readFrame + n) % capFrames;
            countFrames -= n;
            return n;
        }

    private:
        std::vector<float> data;
        size_t capFrames = 0;
        size_t readFrame = 0;
        size_t writeFrame = 0;
        size_t countFrames = 0;
    };

    struct WasapiStream
    {
        IMMDevice* device = nullptr;
        IAudioClient* client = nullptr;
        IAudioRenderClient* renderClient = nullptr;
        IAudioCaptureClient* captureClient = nullptr;
        IAudioClock* clock = nullptr;
        UINT64 clockFrequency = 0;
        UINT32 bufferFrames = 0;
        std::wstring deviceName;
        bool isCapture = false;
    };

    static WAVEFORMATEXTENSIBLE makeFloatStereoFormat(DWORD sampleRate)
    {
        WAVEFORMATEXTENSIBLE wf = {};
        wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        wf.Format.nChannels = 2;
        wf.Format.nSamplesPerSec = sampleRate;
        wf.Format.wBitsPerSample = 32;
        wf.Format.nBlockAlign = (WORD)(wf.Format.nChannels * wf.Format.wBitsPerSample / 8);
        wf.Format.nAvgBytesPerSec = wf.Format.nSamplesPerSec * wf.Format.nBlockAlign;
        wf.Format.cbSize = (WORD)(sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX));
        wf.Samples.wValidBitsPerSample = 32;
        wf.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        wf.SubFormat = kSubTypeFloat;
        return wf;
    }

    std::atomic<LONG> g_objectCount{0};

    class AsioDriver;

    // ------------------------------------------------------------------------
    // IASIO driver object
    // ------------------------------------------------------------------------
    class AsioDriver final : public IASIO
    {
    public:
        AsioDriver()
        {
            g_objectCount.fetch_add(1);
        }

        ~AsioDriver()
        {
            stop();
            closeWorkerEvents();
            g_objectCount.fetch_sub(1);
        }

        // ----- IUnknown -----
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
        {
            if (ppv == nullptr)
                return E_POINTER;
            if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, CLSID_ShengLanAsio))
            {
                *ppv = static_cast<IASIO*>(this);
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }

        ULONG STDMETHODCALLTYPE AddRef() override
        {
            return (ULONG)refCount.fetch_add(1) + 1;
        }

        ULONG STDMETHODCALLTYPE Release() override
        {
            const LONG newCount = refCount.fetch_sub(1) - 1;
            if (newCount == 0)
            {
                delete this;
                return 0;
            }
            return (ULONG)newCount;
        }

        // ----- IASIO -----
        ASIOBool init(void* sysHandle) override
        {
            hostWindow = (HWND)sysHandle;
            cfg = loadConfig();
            currentRate = 48000.0;
            availableInputChannels = (cfg.enableInput && hasUsableCaptureEndpoint(cfg)) ? 2 : 0;
            errorMessage.clear();
            logf("AsioDriver::init host=%p config(input=%d, buffer=%d, outId=%s, inId=%s) inputs=%ld",
                 sysHandle, cfg.enableInput ? 1 : 0, cfg.preferredBufferSize,
                 toUtf8(cfg.outputId.empty() ? L"<default>" : cfg.outputId).c_str(),
                 toUtf8(cfg.inputId.empty() ? L"<default>" : cfg.inputId).c_str(),
                 (long)availableInputChannels);
            return ASIOTrue;
        }

        void getDriverName(char* name) override
        {
            if (name) std::strcpy(name, kDriverNameAscii);
        }

        long getDriverVersion() override
        {
            return 0x0100; // 1.0
        }

        void getErrorMessage(char* string) override
        {
            if (string) std::strcpy(string, errorMessage.c_str());
        }

        ASIOError start() override
        {
            if (!buffersCreated || !callbacksReady)
                return fail(ASE_InvalidMode, "start: buffers not created");
            if (audioThread.joinable())
                return ASE_OK; // already running

            cfg = loadConfig();
            availableInputChannels = (cfg.enableInput && hasUsableCaptureEndpoint(cfg)) ? 2 : 0;
            errorMessage.clear();
            samplePosition.store(0);
            doubleBufferIndex = 0;
            callbacksDone.store(0);
            underrunCount.store(0);
            outputLatencyFrames.store(0);
            inputLatencyFrames.store(0);

            closeWorkerEvents();
            streamStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            readyEvent      = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            renderEvent     = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            captureEvent    = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!streamStopEvent || !readyEvent || !renderEvent || !captureEvent)
            {
                closeWorkerEvents();
                return fail(ASE_HWMalfunction, "start: CreateEvent failed");
            }

            readySignaled.exchange(false);
            startError.clear();
            {
                std::lock_guard<std::mutex> lock(readyMutex);
                startError.clear();
            }
            streamActive.store(true);
            audioThread = std::thread([this] { workerMain(); });

            const DWORD waitResult = WaitForSingleObject(readyEvent, 8000);
            bool ok = false;
            std::string err;
            {
                std::lock_guard<std::mutex> lock(readyMutex);
                ok = (waitResult == WAIT_OBJECT_0) && startError.empty();
                err = startError;
            }
            if (!ok)
            {
                if (waitResult != WAIT_OBJECT_0)
                    err = "start: driver backend startup timed out";
                if (streamStopEvent) SetEvent(streamStopEvent);
                if (audioThread.joinable())
                    audioThread.join();
                closeWorkerEvents();
                streamActive.store(false);
                return fail(ASE_HWMalfunction, err.empty() ? "start: audio backend failed" : err);
            }
            return ASE_OK;
        }

        ASIOError stop() override
        {
            if (streamStopEvent) SetEvent(streamStopEvent);
            if (audioThread.joinable())
            {
                if (audioThread.get_id() != std::this_thread::get_id())
                    audioThread.join();
            }
            closeWorkerEvents();
            streamActive.store(false);
            return ASE_OK;
        }

        ASIOError getChannels(long* numInputChannels, long* numOutputChannels) override
        {
            if (numInputChannels) *numInputChannels = (long)availableInputChannels;
            if (numOutputChannels) *numOutputChannels = 2;
            return ASE_OK;
        }

        ASIOError getLatencies(long* inputLatency, long* outputLatency) override
        {
            const long bs = buffersCreated ? (long)bufferSize.load() : 512;
            if (inputLatency)
                *inputLatency = (long)inputLatencyFrames.load() > 0 ? (long)inputLatencyFrames.load() : (availableInputChannels > 0 ? bs * 2 : 0);
            if (outputLatency)
                *outputLatency = (long)outputLatencyFrames.load() > 0 ? (long)outputLatencyFrames.load() : bs * 2;
            return ASE_OK;
        }

        ASIOError getBufferSize(long* minSize, long* maxSize, long* preferredSize, long* granularity) override
        {
            cfg = loadConfig();
            if (minSize) *minSize = kMinBufferSize;
            if (maxSize) *maxSize = kMaxBufferSize;
            if (preferredSize) *preferredSize = cfg.preferredBufferSize;
            if (granularity) *granularity = -1; // powers of two from minSize to maxSize
            return ASE_OK;
        }

        ASIOError canSampleRate(ASIOSampleRate sampleRate) override
        {
            return isSupportedRate(sampleRate) ? ASE_OK : ASE_NoClock;
        }

        ASIOError getSampleRate(ASIOSampleRate* sampleRate) override
        {
            if (sampleRate)
            {
                if (currentRate <= 0.0)
                {
                    *sampleRate = 0.0;
                    return ASE_NoClock;
                }
                *sampleRate = currentRate;
            }
            return ASE_OK;
        }

        ASIOError setSampleRate(ASIOSampleRate sampleRate) override
        {
            if (sampleRate == 0.0)
                return fail(ASE_InvalidMode, "setSampleRate: external sync not supported");
            if (!isSupportedRate(sampleRate))
                return fail(ASE_NoClock, "setSampleRate: unsupported sample rate");
            if (streamActive.load() || audioThread.joinable())
            {
                // Hosts normally call setSampleRate while stopped; apply on next start if active.
                logf("setSampleRate %.1f while streaming (will take effect on next start)", sampleRate);
            }
            currentRate = sampleRate;
            logf("setSampleRate -> %.1f", sampleRate);
            return ASE_OK;
        }

        ASIOError getClockSources(ASIOClockSource* clocks, long* numSources) override
        {
            if (numSources) *numSources = 0;
            (void)clocks;
            return ASE_OK;
        }

        ASIOError setClockSource(long reference) override
        {
            (void)reference;
            return ASE_InvalidParameter;
        }

        ASIOError getSamplePosition(ASIOSamples* sPos, ASIOTimeStamp* tStamp) override
        {
            const uint64_t pos = samplePosition.load();
            if (sPos)
            {
                if (sizeof(unsigned long) == 8)
                    sPos->lo = (unsigned long)pos;
                else
                {
                    sPos->hi = (unsigned long)(pos >> 32);
                    sPos->lo = (unsigned long)(pos & 0xffffffffULL);
                }
            }
            if (tStamp)
            {
                LARGE_INTEGER qpc, freq;
                QueryPerformanceCounter(&qpc);
                QueryPerformanceFrequency(&freq);
                const uint64_t ns = (uint64_t)((double)qpc.QuadPart * 1000000000.0 / (double)freq.QuadPart);
                if (sizeof(unsigned long) == 8)
                    tStamp->lo = (unsigned long)ns;
                else
                {
                    tStamp->hi = (unsigned long)(ns >> 32);
                    tStamp->lo = (unsigned long)(ns & 0xffffffffULL);
                }
            }
            return streamActive.load() ? ASE_OK : ASE_SPNotAdvancing;
        }

        ASIOError getChannelInfo(ASIOChannelInfo* info) override
        {
            if (info == nullptr)
                return ASE_InvalidParameter;
            if (info->isInput)
            {
                if (info->channel < 0 || info->channel >= (long)availableInputChannels)
                    return ASE_InvalidParameter;
                std::snprintf(info->name, sizeof(info->name), "ShengLan In %ld", info->channel + 1);
            }
            else
            {
                if (info->channel < 0 || info->channel >= 2)
                    return ASE_InvalidParameter;
                std::snprintf(info->name, sizeof(info->name), "ShengLan Out %ld", info->channel + 1);
            }
            info->channelGroup = 0;
            info->type = ASIOSTFloat32LSB;
            if (buffersCreated)
            {
                bool active = false;
                for (const auto& c : channels)
                    if (c.isInput == (info->isInput != 0) && c.channel == info->channel)
                        active = true;
                info->isActive = active ? ASIOTrue : ASIOFalse;
            }
            else
                info->isActive = ASIOTrue;
            return ASE_OK;
        }

        ASIOError createBuffers(ASIOBufferInfo* bufferInfos, long numChannels, long bufferSizeIn, ASIOCallbacks* callbacksIn) override
        {
            if (bufferInfos == nullptr || callbacksIn == nullptr || numChannels <= 0)
                return fail(ASE_InvalidParameter, "createBuffers: invalid arguments");
            if (bufferSizeIn < kMinBufferSize || bufferSizeIn > kMaxBufferSize)
                return fail(ASE_InvalidMode, "createBuffers: buffer size out of range");

            stop();
            channels.clear();
            // ASIO 规范：缓冲区由驱动分配，并在 ASIOBufferInfo::buffers 中回填指针。
            // JUCE 等宿主会以 nullptr 传入并直接使用驱动回填的地址。
            asioBufferStorage.assign((size_t)numChannels * 2 * (size_t)bufferSizeIn, 0.0f);
            channels.reserve((size_t)numChannels);
            for (long i = 0; i < numChannels; ++i)
            {
                ASIOBufferInfo& bi = bufferInfos[i];
                const bool isInput = bi.isInput != 0;
                if (bi.channelNum < 0 || bi.channelNum >= 2)
                    return fail(ASE_InvalidParameter, "createBuffers: channel number out of range");
                DriverChannel ch;
                ch.isInput = isInput;
                ch.channel = bi.channelNum;
                float* base = asioBufferStorage.data() + (size_t)i * 2 * (size_t)bufferSizeIn;
                ch.buffers[0] = base;
                ch.buffers[1] = base + bufferSizeIn;
                bi.buffers[0] = ch.buffers[0];
                bi.buffers[1] = ch.buffers[1];
                channels.push_back(ch);
            }
            callbacks = *callbacksIn;
            callbacksReady = (callbacks.bufferSwitch != nullptr);
            hostHasInputBuffers = std::any_of(channels.begin(), channels.end(), [](const DriverChannel& c) { return c.isInput; });
            bufferSize.store(bufferSizeIn);
            buffersCreated = true;
            logf("createBuffers: channels=%ld block=%ld inBufs=%d outBufs=%d firstPtrs=%p/%p",
                 numChannels, bufferSizeIn,
                 (int)std::count_if(channels.begin(), channels.end(), [](const DriverChannel& c) { return c.isInput; }),
                 (int)std::count_if(channels.begin(), channels.end(), [](const DriverChannel& c) { return !c.isInput; }),
                 channels.empty() ? nullptr : channels[0].buffers[0],
                 channels.empty() ? nullptr : channels[0].buffers[1]);
            return ASE_OK;
        }

        ASIOError disposeBuffers() override
        {
            stop();
            channels.clear();
            asioBufferStorage.clear();
            asioBufferStorage.shrink_to_fit();
            callbacks = {};
            callbacksReady = false;
            buffersCreated = false;
            hostHasInputBuffers = false;
            return ASE_OK;
        }

        ASIOError controlPanel() override
        {
            showControlPanel();
            return ASE_OK;
        }

        ASIOError future(long selector, void* opt) override
        {
            (void)selector;
            (void)opt;
            return ASE_InvalidParameter;
        }

        ASIOError outputReady() override
        {
            return ASE_OK;
        }

        void onControlPanelSaved(const AsioConfig& saved);

    private:
        struct DriverChannel
        {
            bool isInput = false;
            long channel = 0;
            void* buffers[2] = { nullptr, nullptr };
        };

        ASIOError fail(ASIOError err, const std::string& msg)
        {
            errorMessage = msg;
            logf("ERROR %s: %s", asioErrorName(err), msg.c_str());
            return err;
        }

        static bool isSupportedRate(double rate)
        {
            static const double rates[] = { 32000.0, 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0 };
            for (double r : rates)
                if (std::fabs(rate - r) < 0.5)
                    return true;
            return false;
        }

        static bool hasUsableCaptureEndpoint(const AsioConfig& cfg)
        {
            const HRESULT initHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            IMMDeviceEnumerator* en = nullptr;
            HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                          __uuidof(IMMDeviceEnumerator), (void**)&en);
            if (FAILED(hr) || !en)
            {
                if (SUCCEEDED(initHr)) CoUninitialize();
                return false;
            }
            IMMDevice* dev = nullptr;
            if (!cfg.inputId.empty())
                hr = en->GetDevice(cfg.inputId.c_str(), &dev);
            else
                hr = en->GetDefaultAudioEndpoint(eCapture, eConsole, &dev);
            if (dev) dev->Release();
            en->Release();
            if (SUCCEEDED(initHr)) CoUninitialize();
            return SUCCEEDED(hr);
        }

        void signalReady(bool ok, const std::string& err)
        {
            {
                std::lock_guard<std::mutex> lock(readyMutex);
                startError = ok ? std::string() : err;
            }
            readySignaled.store(true);
            if (readyEvent) SetEvent(readyEvent);
        }

        void closeWorkerEvents()
        {
            if (streamStopEvent) { CloseHandle(streamStopEvent); streamStopEvent = nullptr; }
            if (readyEvent)      { CloseHandle(readyEvent);      readyEvent = nullptr; }
            if (renderEvent)     { CloseHandle(renderEvent);     renderEvent = nullptr; }
            if (captureEvent)    { CloseHandle(captureEvent);    captureEvent = nullptr; }
        }

        bool openStream(bool capture, WasapiStream& s, std::string& err)
        {
            const EDataFlow flow = capture ? eCapture : eRender;
            const std::wstring& wantId = capture ? cfg.inputId : cfg.outputId;
            const std::wstring debugName = capture ? L"capture" : L"render";

            IMMDeviceEnumerator* en = nullptr;
            HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                          __uuidof(IMMDeviceEnumerator), (void**)&en);
            if (FAILED(hr) || !en)
            {
                char t[32]; err = std::string("MMDeviceEnumerator failed ") + hrText(hr, t, sizeof(t));
                return false;
            }

            IMMDevice* dev = nullptr;
            if (!wantId.empty())
            {
                hr = en->GetDevice(wantId.c_str(), &dev);
                if (FAILED(hr) || !dev)
                {
                    logf("%s configured device id not available (hr=0x%08lX), falling back to default",
                         toUtf8(debugName).c_str(), (unsigned long)hr);
                    dev = nullptr;
                }
            }
            if (!dev)
                hr = en->GetDefaultAudioEndpoint(flow, eConsole, &dev);
            en->Release();
            if (FAILED(hr) || !dev)
            {
                char t[32]; err = std::string(toUtf8(debugName)) + " default endpoint unavailable " + hrText(hr, t, sizeof(t));
                return false;
            }

            s.isCapture = capture;
            s.deviceName = endpointFriendlyName(dev);
            if (s.deviceName.empty()) s.deviceName = L"默认音频设备";

            hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&s.client);
            if (FAILED(hr) || !s.client)
            {
                char t[32]; err = std::string("IAudioClient activate failed ") + hrText(hr, t, sizeof(t));
                dev->Release();
                return false;
            }

            WAVEFORMATEXTENSIBLE wf = makeFloatStereoFormat((DWORD)std::llround(currentRate));
            const DWORD baseFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
                                    | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            hr = s.client->Initialize(AUDCLNT_SHAREMODE_SHARED, baseFlags, 100000, 0, (WAVEFORMATEX*)&wf, nullptr);
            if (FAILED(hr))
            {
                logf("%s Initialize(AUTOCONVERT, 10ms) failed 0x%08lX; retrying with 0 duration",
                     toUtf8(debugName).c_str(), (unsigned long)hr);
                hr = s.client->Initialize(AUDCLNT_SHAREMODE_SHARED, baseFlags, 0, 0, (WAVEFORMATEX*)&wf, nullptr);
            }
            if (FAILED(hr))
            {
                char t[32]; err = std::string(toUtf8(debugName)) + " Initialize failed " + hrText(hr, t, sizeof(t));
                s.client->Release(); s.client = nullptr;
                dev->Release();
                return false;
            }

            s.bufferFrames = 0;
            hr = s.client->GetBufferSize(&s.bufferFrames);
            if (FAILED(hr) || s.bufferFrames == 0)
            {
                char t[32]; err = std::string(toUtf8(debugName)) + " GetBufferSize failed " + hrText(hr, t, sizeof(t));
                s.client->Release(); s.client = nullptr;
                dev->Release();
                return false;
            }

            if (capture)
            {
                hr = s.client->GetService(__uuidof(IAudioCaptureClient), (void**)&s.captureClient);
                if (FAILED(hr) || !s.captureClient)
                {
                    char t[32]; err = std::string("GetService(IAudioCaptureClient) failed ") + hrText(hr, t, sizeof(t));
                    s.client->Release(); s.client = nullptr;
                    dev->Release();
                    return false;
                }
            }
            else
            {
                hr = s.client->GetService(__uuidof(IAudioRenderClient), (void**)&s.renderClient);
                if (FAILED(hr) || !s.renderClient)
                {
                    char t[32]; err = std::string("GetService(IAudioRenderClient) failed ") + hrText(hr, t, sizeof(t));
                    s.client->Release(); s.client = nullptr;
                    dev->Release();
                    return false;
                }
                if (SUCCEEDED(s.client->GetService(__uuidof(IAudioClock), (void**)&s.clock)) && s.clock)
                {
                    if (FAILED(s.clock->GetFrequency(&s.clockFrequency)) || s.clockFrequency == 0)
                        s.clockFrequency = (UINT64)std::llround(currentRate);
                }
            }

            hr = s.client->SetEventHandle(capture ? captureEvent : renderEvent);
            if (FAILED(hr))
            {
                char t[32]; err = std::string(toUtf8(debugName)) + " SetEventHandle failed " + hrText(hr, t, sizeof(t));
                closeStream(s);
                dev->Release();
                return false;
            }

            s.device = dev;
            logf("%s stream opened: [%s] rate=%.0f bufferFrames=%u",
                 toUtf8(debugName).c_str(), toUtf8(s.deviceName).c_str(), currentRate, s.bufferFrames);
            return true;
        }

        static void closeStream(WasapiStream& s)
        {
            if (s.client) s.client->Stop();
            if (s.renderClient) { s.renderClient->Release(); s.renderClient = nullptr; }
            if (s.captureClient) { s.captureClient->Release(); s.captureClient = nullptr; }
            if (s.clock) { s.clock->Release(); s.clock = nullptr; }
            s.clockFrequency = 0;
            if (s.client) { s.client->Release(); s.client = nullptr; }
            if (s.device) { s.device->Release(); s.device = nullptr; }
            s.bufferFrames = 0;
            s.deviceName.clear();
        }

        void processHostBlock(const float* inInterleaved, float* outInterleaved)
        {
            const long idx = doubleBufferIndex.load();
            const int n = (int)bufferSize.load();
            const long i0 = idx & 1;

            for (const auto& ch : channels)
            {
                if (!ch.isInput) continue;
                float* dst = (float*)ch.buffers[i0];
                if (!dst) continue;
                const int c = (int)ch.channel;
                for (int i = 0; i < n; ++i)
                    dst[i] = (inInterleaved && c < 2) ? inInterleaved[i * 2 + c] : 0.0f;
            }

            if (callbacks.bufferSwitch)
                callbacks.bufferSwitch((long)i0, ASIOFalse);

            std::fill(outInterleaved, outInterleaved + (size_t)n * 2, 0.0f);
            for (const auto& ch : channels)
            {
                if (ch.isInput) continue;
                const float* src = (const float*)ch.buffers[i0];
                if (!src) continue;
                const int c = (int)ch.channel;
                for (int i = 0; i < n; ++i)
                    if (c < 2) outInterleaved[i * 2 + c] = src[i];
            }

            samplePosition.fetch_add((uint64_t)n);
            doubleBufferIndex.store((idx + 1) & 1);
            const uint64_t cc = callbacksDone.fetch_add(1) + 1;
            if (cc == 1)
                logf("first ASIO bufferSwitch: block=%d rate=%.0f", n, currentRate);
            else if ((cc % 2000) == 0)
                logf("ASIO heartbeat: callbacks=%llu pos=%llu outRing=%zu inRing=%zu underruns=%llu",
                     (unsigned long long)cc, (unsigned long long)samplePosition.load(),
                     outRing.size(), inRing.size(), (unsigned long long)underrunCount.load());
        }

        void produceAsioBlock()
        {
            const size_t bs = (size_t)bufferSize.load();
            inScratch.assign(bs * 2, 0.0f);
            outScratch.assign(bs * 2, 0.0f);

            if (inRing.size() > bs * 2)
                inRing.discardOldest(inRing.size() - bs);
            const size_t got = inRing.pop(inScratch.data(), bs);
            if (got < bs)
                std::fill(inScratch.begin() + (ptrdiff_t)(got * 2), inScratch.end(), 0.0f);

            processHostBlock(inScratch.data(), outScratch.data());

            if (outRing.size() + bs > outRing.capacity())
            {
                const size_t drop = outRing.size() + bs - outRing.capacity();
                outRing.discardOldest(drop);
                if (overrunLogs++ < 5)
                    logf("output FIFO overrun: dropped %zu frames (callbacks=%llu)", drop, (unsigned long long)callbacksDone.load());
            }
            outRing.push(outScratch.data(), bs);
        }

        void pumpByDeviceClock()
        {
            const int bs = (int)bufferSize.load();
            if (bs <= 0) return;

            if (renderStream.clock && renderStream.clockFrequency > 0)
            {
                UINT64 pos = 0;
                if (SUCCEEDED(renderStream.clock->GetPosition(&pos, nullptr)))
                {
                    const double consumedFrames = (double)pos * currentRate / (double)renderStream.clockFrequency;
                    const uint64_t consumed = (uint64_t)consumedFrames;
                    // Keep enough in flight to cover one full WASAPI endpoint buffer plus a host block;
                    // this also absorbs the burst of two engine-period requests right after Start().
                    const uint64_t endpointTarget = (uint64_t)renderStream.bufferFrames + (uint64_t)bs * 2;
                    const uint64_t target = (std::max)((uint64_t)bs * 4, endpointTarget);
                    const uint64_t before = samplePosition.load();
                    for (int i = 0; i < 32; ++i)
                    {
                        const uint64_t produced = samplePosition.load();
                        if (produced + (uint64_t)bs <= consumed + target)
                            produceAsioBlock();
                        else
                            break;
                    }
                    if (pumpLogs.fetch_add(1) < 10)
                        logf("pump: pos=%llu clockFreq=%llu consumed=%llu producedBefore=%llu producedAfter=%llu target=%llu fifo=%zu",
                             (unsigned long long)pos, (unsigned long long)renderStream.clockFrequency,
                             (unsigned long long)consumed, (unsigned long long)before,
                             (unsigned long long)samplePosition.load(), (unsigned long long)target, outRing.size());
                    return;
                }
                if (pumpLogs.fetch_add(1) < 10)
                    logf("pump: IAudioClock GetPosition failed, fallback");
            }

            // Fallback without a device clock: gentle timer-driven production.
            if (outRing.size() + (size_t)bs <= outRing.capacity())
            {
                produceAsioBlock();
                if (pumpLogs.fetch_add(1) < 10)
                    logf("pump fallback: produced=%llu fifo=%zu", (unsigned long long)samplePosition.load(), outRing.size());
            }
        }

        void fillRenderEndpoint()
        {
            if (!renderStream.client || !renderStream.renderClient)
                return;
            UINT32 padding = 0;
            HRESULT hr = renderStream.client->GetCurrentPadding(&padding);
            if (FAILED(hr))
            {
                handleStreamFailure("render GetCurrentPadding", hr);
                return;
            }
            if (padding >= renderStream.bufferFrames) return;
            const UINT32 avail = renderStream.bufferFrames - padding;
            BYTE* data = nullptr;
            hr = renderStream.renderClient->GetBuffer(avail, &data);
            if (FAILED(hr) || !data)
            {
                handleStreamFailure("render GetBuffer", hr);
                return;
            }
            float* dst = (float*)data;
            const size_t got = outRing.pop(dst, avail);
            if (got < avail)
            {
                std::memset(dst + got * 2, 0, (avail - got) * 2 * sizeof(float));
                underrunCount.fetch_add(1);
                if (underrunLogs++ < 8)
                    logf("render underrun: wanted=%u got=%zu fifo=%zu callbacks=%llu", avail, got, outRing.size(),
                         (unsigned long long)callbacksDone.load());
            }
            hr = renderStream.renderClient->ReleaseBuffer(avail, 0);
            if (FAILED(hr))
                handleStreamFailure("render ReleaseBuffer", hr);
        }

        void drainCaptureEndpoint()
        {
            if (!captureStream.client || !captureStream.captureClient)
                return;
            for (int guard = 0; guard < 128; ++guard)
            {
                UINT32 packet = 0;
                HRESULT hr = captureStream.captureClient->GetNextPacketSize(&packet);
                if (FAILED(hr))
                {
                    handleStreamFailure("capture GetNextPacketSize", hr);
                    return;
                }
                if (packet == 0) break;

                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                hr = captureStream.captureClient->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if (hr == AUDCLNT_S_BUFFER_EMPTY) break;
                if (FAILED(hr))
                {
                    handleStreamFailure("capture GetBuffer", hr);
                    return;
                }
                if (frames > 0)
                {
                    if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || data == nullptr)
                        inRing.pushSilence(frames);
                    else
                        inRing.push((const float*)data, frames);
                }
                captureStream.captureClient->ReleaseBuffer(frames);

                if (inRing.size() > (size_t)bufferSize.load() * 4)
                    inRing.discardOldest(inRing.size() - (size_t)bufferSize.load() * 2);
            }
        }

        void handleStreamFailure(const char* what, HRESULT hr)
        {
            if (streamErrorLogs.fetch_add(1) < 6)
                logf("%s failed hr=0x%08lX", what, (unsigned long)hr);
            if (!deviceErrorNotified.exchange(true))
            {
                deviceErrorMessage = std::string(what) + " failed";
                if (callbacks.asioMessage)
                    callbacks.asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
            }
        }

        void armTimer(std::chrono::steady_clock::time_point deadline)
        {
            const auto now = std::chrono::steady_clock::now();
            auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count();
            if (ns < 100000LL) ns = 100000LL; // 0.1 ms minimum
            LARGE_INTEGER due;
            due.QuadPart = -(LONGLONG)(ns / 100); // relative, in 100ns units
            SetWaitableTimer(timerEvent, &due, 0, nullptr, nullptr, FALSE);
        }

        void workerMain()
        {
            const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            timeBeginPeriod(1);
            bool readySent = false;
            std::string err;
            timerEvent = nullptr;
            bool captureOk = false;

            auto finishReadyFailure = [&](const std::string& e) {
                err = e;
                if (!readySent) { signalReady(false, err); readySent = true; }
            };

            const int bs = (int)bufferSize.load();
            const double rate = currentRate;
            const auto blockDuration = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                std::chrono::duration<double>((double)bs / (rate > 0.0 ? rate : 48000.0)));
            const LONGLONG blockDuration100ns = (LONGLONG)(10000000.0 * (double)bs / (rate > 0.0 ? rate : 48000.0));

            std::fill(inScratch.begin(), inScratch.end(), 0.0f);
            inScratch.resize((size_t)bs * 2);
            outScratch.resize((size_t)bs * 2);
            inRing.init((size_t)(std::max)(bs * 8, 8192));
            inRing.clear();
            outRing.init((size_t)(std::max)(bs * 16, 16384));
            outRing.clear();

            timerEvent = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
            if (!timerEvent) timerEvent = CreateWaitableTimerW(nullptr, FALSE, nullptr);
            if (!timerEvent)
            {
                finishReadyFailure("CreateWaitableTimer failed");
                goto cleanup;
            }

            if (!openStream(false, renderStream, err))
            {
                finishReadyFailure(err);
                goto cleanup;
            }

            captureOk = false;
            if (hostHasInputBuffers.load() && cfg.enableInput && availableInputChannels > 0)
            {
                std::string capErr;
                if (openStream(true, captureStream, capErr))
                    captureOk = true;
                else
                    logf("capture stream disabled: %s", capErr.c_str());
            }

            // Prime the endpoint with silence so Start() has valid audio to consume; host callbacks
            // begin only after start() has returned and the worker reports ready.
            if (renderStream.client && renderStream.renderClient && renderStream.bufferFrames > 0)
            {
                BYTE* data = nullptr;
                const UINT32 n = renderStream.bufferFrames;
                const HRESULT gbh = renderStream.renderClient->GetBuffer(n, &data);
                if (SUCCEEDED(gbh) && data)
                {
                    float* dst = (float*)data;
                    const size_t got = outRing.pop(dst, n);
                    if (got < n) std::memset(dst + got * 2, 0, (n - got) * 2 * sizeof(float));
                    const HRESULT rbh = renderStream.renderClient->ReleaseBuffer(n, 0);
                    logf("prefill endpoint: frames=%u got=%zu getHr=0x%08lX relHr=0x%08lX", n, got, (unsigned long)gbh, (unsigned long)rbh);
                }
                else
                {
                    logf("prefill endpoint failed: frames=%u getHr=0x%08lX", n, (unsigned long)gbh);
                }
            }

            HRESULT hr = renderStream.client->Start();
            if (FAILED(hr))
            {
                char t[32];
                finishReadyFailure(std::string("render Start failed ") + hrText(hr, t, sizeof(t)));
                goto cleanup;
            }
            if (captureOk)
            {
                hr = captureStream.client->Start();
                if (FAILED(hr))
                {
                    logf("capture Start failed hr=0x%08lX; continuing output-only", (unsigned long)hr);
                    closeStream(captureStream);
                    captureOk = false;
                }
            }

            outputLatencyFrames.store((long)(bs * 2 + (long)renderStream.bufferFrames));
            inputLatencyFrames.store(captureOk ? (long)(bs * 2 + (long)captureStream.bufferFrames) : 0);

            logf("worker started: [out=%s%s] block=%d rate=%.0f endpointOut=%u endpointIn=%u comHr=0x%08lX dur100ns=%lld hostIn=%d",
                 toUtf8(renderStream.deviceName).c_str(),
                 captureOk ? (std::string(" | in=") + toUtf8(captureStream.deviceName)).c_str() : " | in=<disabled>",
                 bs, rate, renderStream.bufferFrames, captureOk ? captureStream.bufferFrames : 0u,
                 (unsigned long)comHr, blockDuration100ns, hostHasInputBuffers.load() ? 1 : 0);

            {
                auto nextTick = std::chrono::steady_clock::now() + blockDuration;
                armTimer(nextTick);
                HANDLE waits[4] = { streamStopEvent, renderEvent, captureEvent, timerEvent };
                streamActive.store(true);
                signalReady(true, {});
                readySent = true;
                pumpByDeviceClock();

                for (;;)
                {
                    const DWORD w = WaitForMultipleObjects(4, waits, FALSE, INFINITE);
                    if (w == WAIT_OBJECT_0)
                        break;
                    if (w == WAIT_OBJECT_0 + 1)
                    {
                        fillRenderEndpoint();
                        pumpByDeviceClock();
                    }
                    else if (w == WAIT_OBJECT_0 + 2)
                    {
                        if (captureOk) drainCaptureEndpoint();
                    }
                    else if (w == WAIT_OBJECT_0 + 3)
                    {
                        pumpByDeviceClock();
                        nextTick += blockDuration;
                        const auto now = std::chrono::steady_clock::now();
                        if (nextTick < now - blockDuration)
                        {
                            if (timerLagLogs++ < 5)
                                logf("timer lag > one block, resynchronizing (callbacks=%llu)", (unsigned long long)callbacksDone.load());
                            nextTick = now + blockDuration;
                        }
                        armTimer(nextTick);
                    }
                    else if (w == WAIT_FAILED)
                    {
                        logf("WaitForMultipleObjects failed err=%lu", GetLastError());
                        break;
                    }
                }
            }

        cleanup:
            if (!readySent)
                signalReady(false, err.empty() ? "driver worker failed" : err);
            if (timerEvent) { CancelWaitableTimer(timerEvent); CloseHandle(timerEvent); timerEvent = nullptr; }
            // Stop capture first, then render.
            if (captureStream.client) captureStream.client->Stop();
            if (renderStream.client) renderStream.client->Stop();
            closeStream(captureStream);
            closeStream(renderStream);
            timeEndPeriod(1);
            if (SUCCEEDED(comHr))
                CoUninitialize();
            streamActive.store(false);
            logf("worker stopped: callbacks=%llu underruns=%llu", (unsigned long long)callbacksDone.load(), (unsigned long long)underrunCount.load());
        }

        void showControlPanel();

    private:
        std::atomic<LONG> refCount{1};
        HWND hostWindow = nullptr;
        AsioConfig cfg;
        double currentRate = 48000.0;
        long availableInputChannels = 2;

        std::atomic<bool> buffersCreated{false};
        std::atomic<bool> hostHasInputBuffers{false};
        std::atomic<bool> callbacksReady{false};
        std::atomic<int> bufferSize{512};
        std::atomic<bool> streamActive{false};
        std::atomic<uint64_t> samplePosition{0};
        std::atomic<long> doubleBufferIndex{0};
        std::atomic<uint64_t> callbacksDone{0};
        std::atomic<uint64_t> underrunCount{0};
        std::atomic<long> outputLatencyFrames{0};
        std::atomic<long> inputLatencyFrames{0};

        ASIOCallbacks callbacks = {};
        std::vector<DriverChannel> channels;
        std::vector<float> asioBufferStorage;

        std::thread audioThread;
        HANDLE streamStopEvent = nullptr;
        HANDLE readyEvent = nullptr;
        HANDLE renderEvent = nullptr;
        HANDLE captureEvent = nullptr;
        HANDLE timerEvent = nullptr;
        std::mutex readyMutex;
        std::string startError;
        std::atomic<bool> readySignaled{false};

        WasapiStream renderStream;
        WasapiStream captureStream;
        StereoRing outRing;
        StereoRing inRing;
        std::vector<float> inScratch;
        std::vector<float> outScratch;

        std::atomic<int> overrunLogs{0};
        std::atomic<int> underrunLogs{0};
        std::atomic<int> timerLagLogs{0};
        std::atomic<int> pumpLogs{0};
        std::atomic<int> streamErrorLogs{0};
        std::atomic<bool> deviceErrorNotified{false};
        std::string deviceErrorMessage;
        std::string errorMessage;
    };

    // ------------------------------------------------------------------------
    // Control panel (simple native Win32 dialog — output/input endpoint, buffer, input toggle)
    // ------------------------------------------------------------------------
    namespace
    {
        struct FindOwnerCtx
{
    DWORD pid = 0;
    HWND best = nullptr;
    LONG bestArea = 0;
};

static BOOL CALLBACK enumVisibleOwnerProc(HWND hwnd, LPARAM lp)
{
    auto* ctx = (FindOwnerCtx*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ctx->pid || !IsWindowVisible(hwnd))
        return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != nullptr)
        return TRUE;
    if (GetWindowTextLengthW(hwnd) <= 0)
        return TRUE;
    RECT rc = {};
    if (!GetWindowRect(hwnd, &rc))
        return TRUE;
    const LONG w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w < 320 || h < 200)
        return TRUE;
    const LONG area = w * h;
    if (area > ctx->bestArea)
    {
        ctx->bestArea = area;
        ctx->best = hwnd;
    }
    return TRUE;
}

static HWND findVisibleOwnerWindow(HWND hint)
{
    // 优先挂到当前前台窗口（例如声澜 Studio 的「音频设备设置」窗口），避免挂到已被
    // 模态窗口禁用的主窗口上，导致驱动面板连同被禁用而无法点击。
    HWND fg = GetForegroundWindow();
    if (fg != nullptr && IsWindow(fg) && IsWindowVisible(fg) && IsWindowEnabled(fg))
    {
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        if (pid == GetCurrentProcessId() && GetWindow(fg, GW_OWNER) == nullptr && GetWindowTextLengthW(fg) > 0)
            return fg;
    }
    if (hint && IsWindow(hint) && IsWindowVisible(hint))
        return hint;
    FindOwnerCtx ctx;
    ctx.pid = GetCurrentProcessId();
    EnumWindows(enumVisibleOwnerProc, (LPARAM)&ctx);
    return ctx.best ? ctx.best : hint;
}

struct PanelState
        {
            AsioConfig cfg;
            std::vector<EndpointInfo> outs;
            std::vector<EndpointInfo> ins;
            bool saved = false;
            HWND hwnd = nullptr;
            HWND outCombo = nullptr;
            HWND inCombo = nullptr;
            HWND bufCombo = nullptr;
            HWND inputCheck = nullptr;
        };

        static HWND g_openPanel = nullptr;

        static const int kIdOutCombo = 101;
        static const int kIdInCombo = 102;
        static const int kIdBufCombo = 103;
        static const int kIdInputCheck = 104;
        static const int kIdOk = IDOK;
        static const int kIdCancel = IDCANCEL;

        static void fillComboFromEndpoints(HWND combo, const std::vector<EndpointInfo>& eps, const std::wstring& selectedId)
        {
            SendMessageW(combo, CB_RESETCONTENT, 0, 0);
            SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)L"系统默认设备");
            int sel = 0;
            for (size_t i = 0; i < eps.size(); ++i)
            {
                SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)eps[i].name.c_str());
                if (!selectedId.empty() && eps[i].id == selectedId)
                    sel = (int)i + 1;
            }
            SendMessageW(combo, CB_SETCURSEL, (WPARAM)sel, 0);
        }

        static LRESULT CALLBACK panelWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
        {
            PanelState* st = (PanelState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
            switch (msg)
            {
                case WM_COMMAND:
                {
                    const int id = LOWORD(wParam);
                    if (id == kIdOk && st != nullptr)
                    {
                        const int oi = (int)SendMessageW(st->outCombo, CB_GETCURSEL, 0, 0);
                        const int ii = (int)SendMessageW(st->inCombo, CB_GETCURSEL, 0, 0);
                        const int bi = (int)SendMessageW(st->bufCombo, CB_GETCURSEL, 0, 0);
                        AsioConfig newCfg = st->cfg;
                        newCfg.outputId = (oi > 0 && oi - 1 < (int)st->outs.size()) ? st->outs[(size_t)oi - 1].id : L"";
                        newCfg.inputId  = (ii > 0 && ii - 1 < (int)st->ins.size()) ? st->ins[(size_t)ii - 1].id : L"";
                        newCfg.enableInput = SendMessageW(st->inputCheck, BM_GETCHECK, 0, 0) == BST_CHECKED;
                        static const int bufs[] = { 64, 128, 256, 512, 1024, 2048 };
                        newCfg.preferredBufferSize = clampPreferredBuffer((bi >= 0 && bi < 6) ? bufs[bi] : 512);
                        saveConfig(newCfg);
                        st->cfg = newCfg;
                        st->saved = true;
                        DestroyWindow(hwnd);
                        return 0;
                    }
                    if (id == kIdCancel)
                    {
                        DestroyWindow(hwnd);
                        return 0;
                    }
                    break;
                }
                case WM_CLOSE:
                    DestroyWindow(hwnd);
                    return 0;
                case WM_DESTROY:
                    if (g_openPanel == hwnd)
                        g_openPanel = nullptr;
                    PostQuitMessage(0);
                    return 0;
                case WM_NCDESTROY:
                    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                    return 0;
            }
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
    } // namespace

    void AsioDriver::onControlPanelSaved(const AsioConfig& savedCfg)
    {
        cfg = savedCfg;
        logf("control panel saved config: out=%s in=%s input=%d buf=%d",
             toUtf8(savedCfg.outputId.empty() ? L"<default>" : savedCfg.outputId).c_str(),
             toUtf8(savedCfg.inputId.empty() ? L"<default>" : savedCfg.inputId).c_str(),
             savedCfg.enableInput ? 1 : 0, savedCfg.preferredBufferSize);
        logf("control panel closed, requesting ASIO reset (active=%d)", streamActive.load() ? 1 : 0);
        if (streamActive.load() && callbacks.asioMessage)
            callbacks.asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
    }

    void AsioDriver::showControlPanel()
    {
        if (g_openPanel != nullptr && IsWindow(g_openPanel))
        {
            ShowWindow(g_openPanel, SW_SHOW);
            SetForegroundWindow(g_openPanel);
            logf("control panel already open, bringing to front: hwnd=%p", g_openPanel);
            return;
        }

        PanelState st;
        st.cfg = loadConfig();
        st.outs = listEndpoints(eRender);
        st.ins = listEndpoints(eCapture);

        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = panelWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"ShengLanAsioControlPanel";
        RegisterClassExW(&wc);

        HWND owner = findVisibleOwnerWindow(hostWindow);
        RECT ownerRect = { 100, 100, 580, 440 };
        if (owner && IsWindow(owner)) GetWindowRect(owner, &ownerRect);
        const int width = 520, height = 360;
        int x = ownerRect.left + (ownerRect.right - ownerRect.left - width) / 2;
        int y = ownerRect.top + (ownerRect.bottom - ownerRect.top - height) / 2;
        if (x < 40) x = 40;
        if (y < 40) y = 40;

        HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"ShengLanAsioControlPanel", L"声澜 ASIO 驱动控制面板",
                                    WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, x, y, width, height,
                                    owner, nullptr, wc.hInstance, nullptr);
        if (!hwnd)
        {
            logf("control panel CreateWindowExW failed: err=%lu", GetLastError());
            MessageBoxW(owner, L"无法打开声澜 ASIO 驱动控制面板。", L"声澜 ASIO", MB_ICONERROR | MB_OK);
            return;
        }
        st.hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)&st);
        g_openPanel = hwnd;

        HINSTANCE hi = wc.hInstance;
        HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        auto mk = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int cx, int cy, int cw, int ch, int id) {
            HWND h = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, cx, cy, cw, ch, hwnd, (HMENU)(INT_PTR)id, hi, nullptr);
            if (h && font) SendMessageW(h, WM_SETFONT, (WPARAM)font, TRUE);
            return h;
        };

        mk(L"STATIC", L"声澜自研 64 位 ASIO 驱动 · 直接驱动 Windows 音频端点（WASAPI），不包装任何第三方 ASIO 驱动", SS_LEFT, 20, 16, 475, 38, 0);
        mk(L"STATIC", L"输出设备", SS_LEFT, 20, 66, 80, 22, 0);
        st.outCombo = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 110, 62, 385, 200, kIdOutCombo);
        fillComboFromEndpoints(st.outCombo, st.outs, st.cfg.outputId);

        mk(L"STATIC", L"输入设备", SS_LEFT, 20, 102, 80, 22, 0);
        st.inCombo = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 110, 98, 385, 200, kIdInCombo);
        fillComboFromEndpoints(st.inCombo, st.ins, st.cfg.inputId);

        mk(L"STATIC", L"首选缓冲区", SS_LEFT, 20, 138, 80, 22, 0);
        st.bufCombo = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 110, 134, 150, 200, kIdBufCombo);
        static const wchar_t* bufs[] = { L"64 samples", L"128 samples", L"256 samples", L"512 samples", L"1024 samples", L"2048 samples" };
        static const int bufVals[] = { 64, 128, 256, 512, 1024, 2048 };
        int bufIdx = 3;
        for (int i = 0; i < 6; ++i)
        {
            SendMessageW(st.bufCombo, CB_ADDSTRING, 0, (LPARAM)bufs[i]);
            if (bufVals[i] == st.cfg.preferredBufferSize) bufIdx = i;
        }
        SendMessageW(st.bufCombo, CB_SETCURSEL, (WPARAM)bufIdx, 0);

        st.inputCheck = mk(L"BUTTON", L"启用双通道输入（默认录音/线路输入）", BS_AUTOCHECKBOX, 110, 170, 320, 24, kIdInputCheck);
        SendMessageW(st.inputCheck, BM_SETCHECK, st.cfg.enableInput ? BST_CHECKED : BST_UNCHECKED, 0);

        mk(L"STATIC", L"说明：采样率与实时缓冲区由宿主/声澜 Studio 的音频设置控制；这里保存默认设备与首选缓冲区，重新打开音频设备后生效。\n模式：WASAPI 共享模式（事件驱动 + Windows 自动采样率/声道转换）。", SS_LEFT, 20, 208, 475, 52, 0);

        mk(L"BUTTON", L"确定", BS_DEFPUSHBUTTON, 315, 278, 86, 30, kIdOk);
        mk(L"BUTTON", L"取消", BS_PUSHBUTTON, 410, 278, 86, 30, kIdCancel);

        const bool disableOwner = (owner != nullptr && IsWindow(owner) && IsWindowEnabled(owner));
        if (disableOwner) EnableWindow(owner, FALSE);
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
        SetFocus(st.outCombo);
        logf("control panel opened (modal): hwnd=%p owner=%p ownerDisable=%d ownerEnabled=%d panelEnabled=%d outCount=%d inCount=%d",
             (void*)hwnd, (void*)owner, disableOwner ? 1 : 0,
             (owner && IsWindow(owner)) ? (IsWindowEnabled(owner) ? 1 : 0) : -1,
             IsWindowEnabled(hwnd) ? 1 : 0, (int)st.outs.size(), (int)st.ins.size());

        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0)
        {
            if (!IsDialogMessageW(hwnd, &msg))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        if (disableOwner && owner != nullptr && IsWindow(owner))
        {
            EnableWindow(owner, TRUE);
            SetForegroundWindow(owner);
        }
        logf("control panel loop exited: saved=%d", st.saved ? 1 : 0);
        if (st.saved)
            onControlPanelSaved(st.cfg);
    }
} // namespace slasio

// ============================================================================
// COM class factory, module exports, registration
// ============================================================================
namespace
{
    std::atomic<LONG> g_moduleRefCount{0};
    HMODULE g_module = nullptr;

    class DriverClassFactory final : public IClassFactory
    {
    public:
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
        {
            if (!ppv) return E_POINTER;
            if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory))
            {
                *ppv = static_cast<IClassFactory*>(this);
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)refCount.fetch_add(1) + 1; }
        ULONG STDMETHODCALLTYPE Release() override
        {
            const LONG c = refCount.fetch_sub(1) - 1;
            if (c == 0) { delete this; return 0; }
            return (ULONG)c;
        }
        HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override
        {
            if (ppv) *ppv = nullptr;
            if (outer != nullptr) return CLASS_E_NOAGGREGATION;
            if (!ppv) return E_POINTER;
            if (!IsEqualIID(riid, IID_IUnknown) && !IsEqualIID(riid, slasio::CLSID_ShengLanAsio))
                return E_NOINTERFACE;
            auto* drv = new (std::nothrow) slasio::AsioDriver();
            if (!drv) return E_OUTOFMEMORY;
            *ppv = static_cast<IASIO*>(drv);
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override
        {
            if (lock) g_moduleRefCount.fetch_add(1);
            else      g_moduleRefCount.fetch_sub(1);
            return S_OK;
        }
    private:
        std::atomic<LONG> refCount{1};
    };
}

extern "C" HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv)
{
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (!IsEqualCLSID(rclsid, slasio::CLSID_ShengLanAsio))
        return CLASS_E_CLASSNOTAVAILABLE;
    if (IsEqualIID(riid, slasio::CLSID_ShengLanAsio))
    {
        // Legacy ASIO hosts (and JUCE) ask COM directly for an IASIO pointer using the driver CLSID.
        auto* drv = new (std::nothrow) slasio::AsioDriver();
        if (!drv) return E_OUTOFMEMORY;
        *ppv = static_cast<IASIO*>(drv);
        return S_OK;
    }
    auto* factory = new (std::nothrow) DriverClassFactory();
    if (!factory) return E_OUTOFMEMORY;
    const HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

extern "C" HRESULT STDAPICALLTYPE DllCanUnloadNow()
{
    return (slasio::g_objectCount.load() == 0 && g_moduleRefCount.load() == 0) ? S_OK : S_FALSE;
}

static std::wstring guidToString(REFGUID g)
{
    wchar_t buf[64] = {};
    StringFromGUID2(g, buf, 64);
    return std::wstring(buf);
}

static std::wstring getModulePath()
{
    wchar_t buf[MAX_PATH * 4] = {};
    const DWORD n = GetModuleFileNameW(g_module, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    if (n == 0 || n >= sizeof(buf) / sizeof(buf[0])) return {};
    return std::wstring(buf, n);
}

static bool setRegString(HKEY root, const std::wstring& subKey, const wchar_t* valueName, const std::wstring& value)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, subKey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const LSTATUS st = RegSetValueExW(key, valueName, 0, REG_SZ, (const BYTE*)value.c_str(), (DWORD)((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return st == ERROR_SUCCESS;
}

extern "C" HRESULT STDAPICALLTYPE DllRegisterServer()
{
    const std::wstring dllPath = getModulePath();
    if (dllPath.empty()) return E_FAIL;
    const std::wstring clsid = guidToString(slasio::CLSID_ShengLanAsio);

    if (!setRegString(HKEY_LOCAL_MACHINE, std::wstring(L"SOFTWARE\\ASIO\\") + slasio::kDriverKeyName, L"CLSID", clsid))
        return E_FAIL;
    if (!setRegString(HKEY_LOCAL_MACHINE, std::wstring(L"SOFTWARE\\ASIO\\") + slasio::kDriverKeyName, L"Description", slasio::kDriverDisplayName))
        return E_FAIL;

    const std::wstring clsKey = L"SOFTWARE\\Classes\\CLSID\\" + clsid;
    if (!setRegString(HKEY_LOCAL_MACHINE, clsKey, nullptr, slasio::kDriverDisplayName))
        return E_FAIL;
    if (!setRegString(HKEY_LOCAL_MACHINE, clsKey + L"\\InprocServer32", nullptr, dllPath))
        return E_FAIL;
    if (!setRegString(HKEY_LOCAL_MACHINE, clsKey + L"\\InprocServer32", L"ThreadingModel", L"Both"))
        return E_FAIL;

    slasio::logf("DllRegisterServer: OK dll=%s", slasio::toUtf8(dllPath).c_str());
    return S_OK;
}

extern "C" HRESULT STDAPICALLTYPE DllUnregisterServer()
{
    const std::wstring clsid = guidToString(slasio::CLSID_ShengLanAsio);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, (std::wstring(L"SOFTWARE\\ASIO\\") + slasio::kDriverKeyName).c_str());
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, (L"SOFTWARE\\Classes\\CLSID\\" + clsid).c_str());
    slasio::logf("DllUnregisterServer: done");
    return S_OK;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    switch (reason)
    {
        case DLL_PROCESS_ATTACH:
            g_module = hModule;
            DisableThreadLibraryCalls(hModule);
            break;
        case DLL_PROCESS_DETACH:
            break;
    }
    return TRUE;
}