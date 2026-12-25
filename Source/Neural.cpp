#include "Neural.h"
#include <onnxruntime_cxx_api.h>
#include <dml_provider_factory.h>
#include <mutex>
#include <cmath>
#include <fstream>
#include <stdexcept>

namespace sl
{
    static std::wstring widePath(const juce::File& f)
    {
        return std::wstring(f.getFullPathName().toWideCharPointer());
    }

    struct NeuralProcessor::Impl
    {
        Ort::Env env { ORT_LOGGING_LEVEL_WARNING, "ShengLanStudio" };
        std::unique_ptr<Ort::Session> demucs;
        std::unique_ptr<Ort::Session> pitch;
        bool demucsTried = false, pitchTried = false;
        bool demucsGpu = false;
        bool gpuFailed = false;
        bool gpuTried = false;
        juce::String sepBackendInfo = "CPU";
        std::mutex mtx;

        // 构建 ONNX Runtime 会话：preferGpu 时尝试 DirectML（失败/无显卡自动回退 CPU）
        std::unique_ptr<Ort::Session> makeSession(const juce::File& file, juce::String& err,
                                                  bool preferGpu = false, bool* gpuActive = nullptr,
                                                  bool* gpuFailedOut = nullptr, juce::String* backendNote = nullptr)
        {
            const auto w = widePath(file);
            const unsigned hw = std::thread::hardware_concurrency();
            const int threads = juce::jlimit(2, 5, (int) (hw > 1 ? hw - 1 : 4));
            bool gpuOn = false;
            juce::String note = "CPU";

            if (preferGpu && !gpuFailed)
            {
                try
                {
                    Ort::SessionOptions gpuOpts;
                    gpuOpts.SetIntraOpNumThreads(threads);
                    gpuOpts.SetInterOpNumThreads(1);
                    gpuOpts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
                    gpuOpts.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
                    OrtStatus* st = OrtSessionOptionsAppendExecutionProvider_DML(gpuOpts, 0);
                    if (st != nullptr)
                    {
                        const char* msg = Ort::GetApi().GetErrorMessage(st);
                        juce::String detail = msg != nullptr ? juce::String::fromUTF8(msg) : juce::String("未知错误");
                        Ort::GetApi().ReleaseStatus(st);
                        throw std::runtime_error(("DirectML 初始化失败: " + detail).toStdString());
                    }
                    auto session = std::make_unique<Ort::Session>(env, w.c_str(), gpuOpts);
                    gpuOn = true;
                    note = "DirectML GPU";
                    if (gpuActive) *gpuActive = true;
                    if (backendNote) *backendNote = note;
                    return session;
                }
                catch (const std::exception&)
                {
                    gpuFailed = true;
                    if (gpuFailedOut) *gpuFailedOut = true;
                    note = "GPU 不可用，已回退 CPU";
                    if (backendNote) *backendNote = note;
                    // 继续走 CPU 兜底；不把 GPU 失败当作致命错误
                }
                catch (...)
                {
                    gpuFailed = true;
                    if (gpuFailedOut) *gpuFailedOut = true;
                    note = "GPU 不可用，已回退 CPU";
                    if (backendNote) *backendNote = note;
                }
            }

            try
            {
                Ort::SessionOptions opts;
                // 限制线程数并关闭 ORT CPU 内存池/内存模式预分配：
                // HT-Demucs 在默认配置下峰值常驻内存可达 5GB 以上，低内存机器或同时开着 DAW 时
                // 容易在 Session 初始化阶段抛出 bad allocation；关闭 arena 后峰值显著下降。
                opts.SetIntraOpNumThreads(threads);
                opts.SetInterOpNumThreads(1);
                opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
                opts.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
                opts.DisableCpuMemArena();
                opts.DisableMemPattern();
                auto session = std::make_unique<Ort::Session>(env, w.c_str(), opts);
                if (gpuActive) *gpuActive = false;
                if (backendNote) *backendNote = note;
                return session;
            }
            catch (const std::exception& e)
            {
                err = juce::String("加载模型失败: ") + juce::String::fromUTF8(e.what());
                return nullptr;
            }
        }
    };

    NeuralProcessor::NeuralProcessor(const juce::File& modelsDirectory) : impl(new Impl()), modelsDir(modelsDirectory) {}
    NeuralProcessor::~NeuralProcessor() = default;

    bool NeuralProcessor::hasDemucsModel() const { return modelsDir.getChildFile("htdemucs_fp16weights.onnx").existsAsFile(); }
    bool NeuralProcessor::hasBasicPitchModel() const { return modelsDir.getChildFile("nmp.onnx").existsAsFile(); }

    juce::AudioBuffer<float> NeuralProcessor::toMono(const juce::AudioBuffer<float>& in)
    {
        juce::AudioBuffer<float> out(1, in.getNumSamples());
        out.clear();
        const int chs = in.getNumChannels();
        if (chs <= 0) return out;
        for (int ch = 0; ch < chs; ++ch) out.addFrom(0, 0, in, ch, 0, in.getNumSamples(), 1.0f / (float)chs);
        return out;
    }

    juce::AudioBuffer<float> NeuralProcessor::resampleBuffer(const juce::AudioBuffer<float>& in, int srcRate, int dstRate, int outChannels)
    {
        if (srcRate == dstRate && in.getNumChannels() >= outChannels)
        {
            juce::AudioBuffer<float> out(outChannels, in.getNumSamples());
            for (int ch = 0; ch < outChannels; ++ch)
                out.copyFrom(ch, 0, in, juce::jmin(ch, in.getNumChannels() - 1), 0, in.getNumSamples());
            return out;
        }
        const double ratio = (double)srcRate / (double)juce::jmax(1, dstRate);
        const int outN = juce::jmax(1, (int)std::ceil(in.getNumSamples() / ratio));
        juce::AudioBuffer<float> out(outChannels, outN);
        out.clear();
        const int inChs = juce::jmax(1, in.getNumChannels());
        for (int ch = 0; ch < outChannels; ++ch)
        {
            const int srcCh = juce::jmin(ch, inChs - 1);
            juce::LagrangeInterpolator interp;
            interp.reset();
            const int produced = interp.process(ratio, in.getReadPointer(srcCh), out.getWritePointer(ch), outN);
            if (produced < outN) out.clear(ch, produced, outN - produced);
        }
        return out;
    }

juce::String NeuralProcessor::separationBackendInfo() const
    {
        return impl->sepBackendInfo;
    }

    bool NeuralProcessor::separateStems(const juce::AudioBuffer<float>& input, int inputSampleRate,
                                        std::map<juce::String, juce::AudioBuffer<float>>& outStems,
                                        std::function<void(float, const juce::String&)> progress, juce::String& error,
                                        bool preferGpu)
    {
        std::lock_guard<std::mutex> lock(impl->mtx);
        const auto modelFile = modelsDir.getChildFile("htdemucs_fp16weights.onnx");
        if (!modelFile.existsAsFile()) { error = "找不到分轨模型 htdemucs_fp16weights.onnx"; return false; }
        // 没有会话，或本次要求 GPU 而上一次是 CPU（且 GPU 之前没失败过）时重建会话
        if (impl->demucs == nullptr || (preferGpu && !impl->demucsGpu && !impl->gpuFailed))
        {
            impl->demucs.reset();
            bool gpuActive = false;
            juce::String note;
            impl->demucs = impl->makeSession(modelFile, error, preferGpu, &gpuActive, &impl->gpuFailed, &note);
            impl->demucsGpu = gpuActive;
            impl->sepBackendInfo = note;
            if (impl->demucs == nullptr) return false;
        }
        try
        {
            if (progress) progress(0.01f, "正在重采样为 44.1kHz 立体声…（分轨设备：" + impl->sepBackendInfo + "）");
            auto stereo = resampleBuffer(input, inputSampleRate, 44100, 2);
            const int total = stereo.getNumSamples();
            constexpr int N = 343980;
            constexpr int overlap = N / 4;
            constexpr int stride = N - overlap;
            const int nChunks = juce::jmax(1, (total + stride - 1) / stride);
            std::vector<float> win(N, 1.0f);
            for (int i = 0; i < overlap; ++i)
            {
                const float f = (float)i / (float)(overlap - 1);
                win[(size_t)i] = f;
                win[(size_t)(N - 1 - i)] = f;
            }
            static const char* stems[4] = { "drums", "bass", "other", "vocals" };
            std::array<juce::AudioBuffer<float>, 4> outs = {
                juce::AudioBuffer<float>(2, total), juce::AudioBuffer<float>(2, total),
                juce::AudioBuffer<float>(2, total), juce::AudioBuffer<float>(2, total)
            };
            std::vector<float> weight((size_t)total, 0.0f);
            std::vector<float> inData((size_t)(2 * N), 0.0f);
            std::vector<int64_t> inShape { 1, 2, N };
            auto memInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            std::vector<const char*> inNames { "mix" };
            std::vector<const char*> outNames { "stems" };

            // 可重复执行的推理过程：GPU 失败时清空缓冲、改用 CPU 会话从头重跑
            auto runOn = [&](Ort::Session& session)
            {
                for (auto& b : outs) b.clear();
                std::fill(weight.begin(), weight.end(), 0.0f);
                for (int c = 0; c < nChunks; ++c)
                {
                    const int start = c * stride;
                    const int end = juce::jmin(start + N, total);
                    const int chunkLen = end - start;
                    std::fill(inData.begin(), inData.end(), 0.0f);
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        const float* src = stereo.getReadPointer(ch);
                        float* dst = inData.data() + (size_t)ch * N;
                        for (int i = 0; i < chunkLen; ++i) dst[i] = src[start + i];
                    }
                    auto inputTensor = Ort::Value::CreateTensor<float>(memInfo, inData.data(), inData.size(), inShape.data(), inShape.size());
                    auto outputs = session.Run(Ort::RunOptions{ nullptr }, inNames.data(), &inputTensor, 1, outNames.data(), 1);
                    const float* y = outputs[0].GetTensorData<float>();
                    for (int s = 0; s < 4; ++s)
                    {
                        for (int ch = 0; ch < 2; ++ch)
                        {
                            const float* src = y + ((size_t)s * 2 + ch) * N;
                            float* dst = outs[(size_t)s].getWritePointer(ch);
                            for (int i = 0; i < chunkLen; ++i) dst[start + i] += src[i] * win[(size_t)i];
                        }
                    }
                    for (int i = 0; i < chunkLen; ++i) weight[(size_t)(start + i)] += win[(size_t)i];
                    if (progress) progress(0.03f + 0.95f * (float)(c + 1) / (float)nChunks,
                        "HT-Demucs 分轨中… " + juce::String(c + 1) + "/" + juce::String(nChunks)
                            + " 块 · " + impl->sepBackendInfo);
                }
            };

            try
            {
                runOn(*impl->demucs);
            }
            catch (const std::exception& gpuErr)
            {
                if (!impl->demucsGpu) throw;
                // GPU 推理失败（显存不足 / 驱动错误等）：自动改用 CPU 会话从头重跑
                const juce::String gpuMsg = juce::String::fromUTF8(gpuErr.what());
                impl->gpuFailed = true;
                impl->demucs.reset();
                juce::String cpuErr;
                impl->demucs = impl->makeSession(modelFile, cpuErr, false, nullptr, nullptr, nullptr);
                if (impl->demucs == nullptr)
                {
                    error = "GPU 分轨失败（" + gpuMsg + "），CPU 回退失败：" + cpuErr;
                    return false;
                }
                impl->demucsGpu = false;
                const bool gpuOutOfMem = gpuMsg.contains("8007000E") || gpuMsg.containsIgnoreCase("out of memory") || gpuMsg.containsIgnoreCase("memory");
                const juce::String gpuShort = gpuOutOfMem ? juce::String("显存不足（显卡容量不足，错误码 8007000E）") : gpuMsg.substring(0, 80);
                impl->sepBackendInfo = "GPU 失败，已回退 CPU（" + gpuShort + "）";
                if (progress) progress(0.03f, "GPU 分轨失败（" + gpuShort + "），自动回退 CPU 重新分轨…");
                runOn(*impl->demucs);
            }

            for (int s = 0; s < 4; ++s)
            {
                for (int ch = 0; ch < 2; ++ch)
                {
                    float* d = outs[(size_t)s].getWritePointer(ch);
                    for (int i = 0; i < total; ++i) d[i] /= juce::jmax(1.0e-8f, weight[(size_t)i]);
                }
            }
            outStems.clear();
            for (int s = 0; s < 4; ++s) outStems[stems[s]] = std::move(outs[(size_t)s]);
            if (progress) progress(1.0f, "分轨完成（HT-Demucs · " + impl->sepBackendInfo + "）");
            return true;
        }
        catch (const std::exception& e)
        {
            error = juce::String("分轨推理失败: ") + juce::String::fromUTF8(e.what());
            return false;
        }
    }

    // ---------- Basic Pitch 后处理（移植自 Spotify basic-pitch Apache-2.0） ----------
    namespace
    {
        constexpr double BP_SR = 22050.0;
        constexpr int BP_FFT_HOP = 256;
        constexpr int BP_AUDIO_N = 43844; // 2 * 22050 - 256
        constexpr int BP_FRAMES_WIN = 172;
        constexpr int BP_OVERLAP_FRAMES = 30;
        constexpr int BP_N_FREQ = 88;
        constexpr int BP_MIDI_OFFSET = 21;

        struct BpMat
        {
            int rows = 0, cols = 0;
            std::vector<float> d;
            BpMat() = default;
            BpMat(int r, int c) : rows(r), cols(c), d((size_t)r * (size_t)c, 0.0f) {}
            float& at(int r, int c) { return d[(size_t)r * (size_t)cols + (size_t)c]; }
            float at(int r, int c) const { return d[(size_t)r * (size_t)cols + (size_t)c]; }
        };

        double bpFrameTime(int idx)
        {
            const double hopTime = BP_FFT_HOP / BP_SR;
            const double windowOffset = (BP_FFT_HOP / BP_SR) * (BP_FRAMES_WIN - (BP_AUDIO_N / (double)BP_FFT_HOP)) + 0.0018;
            return idx * hopTime - windowOffset * std::floor(idx / (double)BP_FRAMES_WIN);
        }

        struct NoteEv { int startFrame, endFrame, pitch; float amp; };

        std::vector<NoteEv> bpDecode(BpMat frames, BpMat onsets, float onsetThresh, float frameThresh,
                                     int minNoteLen, bool inferOnsets, bool melodiaTrick)
        {
            const int T = frames.rows;
            const int F = frames.cols;
            // 帧能量差分推断 onset
            if (inferOnsets)
            {
                BpMat frameDiff(T, F);
                float maxOnset = 0.0f, maxDiff = 0.0f;
                for (int t = 0; t < T; ++t)
                    for (int f = 0; f < F; ++f) maxOnset = juce::jmax(maxOnset, onsets.at(t, f));
                for (int t = 0; t < T; ++t)
                {
                    for (int f = 0; f < F; ++f)
                    {
                        const float d1 = frames.at(t, f) - (t >= 1 ? frames.at(t - 1, f) : 0.0f);
                        const float d2 = frames.at(t, f) - (t >= 2 ? frames.at(t - 2, f) : 0.0f);
                        float d = juce::jmin(d1, d2);
                        if (d < 0.0f) d = 0.0f;
                        if (t < 2) d = 0.0f;
                        frameDiff.at(t, f) = d;
                        maxDiff = juce::jmax(maxDiff, d);
                    }
                }
                if (maxDiff > 0.0f)
                {
                    const float scale = maxOnset / maxDiff;
                    for (int i = 0; i < T * F; ++i) onsets.d[(size_t)i] = juce::jmax(onsets.d[(size_t)i], frameDiff.d[(size_t)i] * scale);
                }
            }
            // 局部峰值
            BpMat peak(T, F);
            for (int t = 0; t < T; ++t)
            {
                for (int f = 0; f < F; ++f)
                {
                    const float v = onsets.at(t, f);
                    const bool left = (t == 0) || v > onsets.at(t - 1, f);
                    const bool right = (t == T - 1) || v > onsets.at(t + 1, f);
                    if (left && right && v >= onsetThresh) peak.at(t, f) = v;
                }
            }
            std::vector<std::pair<int, int>> onsetIdx;
            for (int t = 0; t < T; ++t)
                for (int f = 0; f < F; ++f)
                    if (peak.at(t, f) >= onsetThresh) onsetIdx.push_back({ t, f });
            std::sort(onsetIdx.begin(), onsetIdx.end(), [](const auto& a, const auto& b) {
                if (a.first != b.first) return a.first > b.first;
                return a.second > b.second;
            });

            BpMat remaining = frames;
            std::vector<NoteEv> events;
            const int energyTol = 11;
            for (auto [startT, f] : onsetIdx)
            {
                if (startT >= T - 1) continue;
                int i = startT + 1;
                int k = 0;
                while (i < T - 1 && k < energyTol)
                {
                    if (remaining.at(i, f) < frameThresh) ++k; else k = 0;
                    ++i;
                }
                i -= k;
                if (i - startT <= minNoteLen) continue;
                for (int t = startT; t < i; ++t)
                {
                    remaining.at(t, f) = 0.0f;
                    if (f + 1 < F) remaining.at(t, f + 1) = 0.0f;
                    if (f - 1 >= 0) remaining.at(t, f - 1) = 0.0f;
                }
                double sum = 0.0;
                for (int t = startT; t < i; ++t) sum += frames.at(t, f);
                const float amp = (float)(sum / juce::jmax(1, i - startT));
                events.push_back({ startT, i, f + BP_MIDI_OFFSET, amp });
            }
            if (melodiaTrick)
            {
                int guard = 0;
                while (guard++ < 20000)
                {
                    int bestT = -1, bestF = -1;
                    float best = frameThresh;
                    for (int t = 0; t < T; ++t)
                        for (int f = 0; f < F; ++f)
                            if (remaining.at(t, f) > best) { best = remaining.at(t, f); bestT = t; bestF = f; }
                    if (bestT < 0) break;
                    const int midT = bestT, f = bestF;
                    remaining.at(midT, f) = 0.0f;
                    int i = midT + 1, k = 0;
                    while (i < T - 1 && k < energyTol)
                    {
                        if (remaining.at(i, f) < frameThresh) ++k; else k = 0;
                        remaining.at(i, f) = 0.0f;
                        if (f + 1 < F) remaining.at(i, f + 1) = 0.0f;
                        if (f - 1 >= 0) remaining.at(i, f - 1) = 0.0f;
                        ++i;
                    }
                    const int iEnd = i - 1 - k;
                    i = midT - 1; k = 0;
                    while (i > 0 && k < energyTol)
                    {
                        if (remaining.at(i, f) < frameThresh) ++k; else k = 0;
                        remaining.at(i, f) = 0.0f;
                        if (f + 1 < F) remaining.at(i, f + 1) = 0.0f;
                        if (f - 1 >= 0) remaining.at(i, f - 1) = 0.0f;
                        --i;
                    }
                    const int iStart = juce::jmax(0, i + 1 + k);
                    const int endC = juce::jmin(T, iEnd);
                    if (endC - iStart <= minNoteLen) continue;
                    double sum = 0.0;
                    for (int t = iStart; t < endC; ++t) sum += frames.at(t, f);
                    const float amp = (float)(sum / juce::jmax(1, endC - iStart));
                    events.push_back({ iStart, endC, f + BP_MIDI_OFFSET, amp });
                }
            }
            return events;
        }
    }

    bool NeuralProcessor::transcribeBasicPitch(const juce::AudioBuffer<float>& input, int inputSampleRate,
                                               double bpm, std::vector<MidiNote>& outNotes,
                                               int minMidi, int maxMidi, bool quantize,
                                               std::function<void(float, const juce::String&)> progress, juce::String& error)
    {
        std::lock_guard<std::mutex> lock(impl->mtx);
        const auto modelFile = modelsDir.getChildFile("nmp.onnx");
        if (!modelFile.existsAsFile()) { error = "找不到 MIDI 转写模型 nmp.onnx"; return false; }
        if (impl->pitch == nullptr)
        {
            impl->pitch = impl->makeSession(modelFile, error);
            if (impl->pitch == nullptr) return false;
        }
        try
        {
            if (progress) progress(0.02f, "正在重采样为 22.05kHz 单声道…");
            auto mono = toMono(input);
            auto mono22 = resampleBuffer(mono, inputSampleRate, 22050, 1);
            const int origLen = mono22.getNumSamples();
            const int overlapLen = BP_OVERLAP_FRAMES * BP_FFT_HOP; // 7680
            const int hopSize = BP_AUDIO_N - overlapLen;           // 36164
            const int padHalf = overlapLen / 2;
            std::vector<float> padded((size_t)(padHalf + origLen + BP_AUDIO_N + 1), 0.0f);
            std::copy(mono22.getReadPointer(0), mono22.getReadPointer(0) + origLen, padded.begin() + padHalf);

            auto memInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            std::vector<int64_t> inShape { 1, BP_AUDIO_N, 1 };
            std::vector<int64_t> outShape { 1, BP_FRAMES_WIN, BP_N_FREQ };
            std::vector<const char*> inNames { "serving_default_input_2:0" };
            std::vector<const char*> outNames { "StatefulPartitionedCall:1", "StatefulPartitionedCall:2" };
            std::vector<float> inData((size_t)BP_AUDIO_N, 0.0f);
            std::vector<float> noteAll, onsetAll;
            const int totalPadded = padHalf + origLen;
            int nWin = 0;
            for (int s = 0; s < totalPadded; s += hopSize) ++nWin;
            if (nWin < 1) nWin = 1;
            const int nOlap = BP_OVERLAP_FRAMES / 2; // 15
            int winIdx = 0;
            for (int s = 0; s < totalPadded; s += hopSize, ++winIdx)
            {
                std::fill(inData.begin(), inData.end(), 0.0f);
                for (int i = 0; i < BP_AUDIO_N; ++i)
                {
                    const int src = s + i;
                    if (src < totalPadded) inData[(size_t)i] = padded[(size_t)src];
                }
                auto tensor = Ort::Value::CreateTensor<float>(memInfo, inData.data(), inData.size(), inShape.data(), inShape.size());
                auto outs = impl->pitch->Run(Ort::RunOptions{ nullptr }, inNames.data(), &tensor, 1, outNames.data(), 2);
                for (int o = 0; o < 2; ++o)
                {
                    const float* y = outs[(size_t)o].GetTensorData<float>();
                    auto& dst = o == 0 ? noteAll : onsetAll;
                    for (int t = nOlap; t < BP_FRAMES_WIN - nOlap; ++t)
                        dst.insert(dst.end(), y + (size_t)t * BP_N_FREQ, y + (size_t)(t + 1) * BP_N_FREQ);
                }
                if (progress) progress(0.05f + 0.8f * (float)(winIdx + 1) / (float)nWin,
                    "Basic Pitch 转写中… " + juce::String(winIdx + 1) + "/" + juce::String(nWin) + " 窗");
            }
            const int framesPerWindow = BP_FRAMES_WIN - BP_OVERLAP_FRAMES; // 142
            const int expectedFrames = (int)((origLen / (double)hopSize) * framesPerWindow);
            const int availFrames = (int)(noteAll.size() / BP_N_FREQ);
            const int T = juce::jlimit(1, availFrames, expectedFrames);
            BpMat frames(T, BP_N_FREQ), onsets(T, BP_N_FREQ);
            for (int i = 0; i < T * BP_N_FREQ; ++i)
            {
                frames.d[(size_t)i] = noteAll[(size_t)i];
                onsets.d[(size_t)i] = onsetAll[(size_t)i];
            }
            if (progress) progress(0.9f, "正在解码音符事件…");
            const float onsetThresh = 0.5f, frameThresh = 0.3f;
            const int minNoteLen = 11; // 127.7ms 最小音符
            auto events = bpDecode(frames, onsets, onsetThresh, frameThresh, minNoteLen, true, true);
            outNotes.clear();
            const double secPerBeat = 60.0 / juce::jmax(20.0, bpm);
            for (auto& e : events)
            {
                if (e.pitch < minMidi || e.pitch > maxMidi) continue;
                double t0 = bpFrameTime(e.startFrame);
                double t1 = bpFrameTime(juce::jmin(e.endFrame, T - 1));
                if (t1 <= t0) continue;
                double b0 = t0 / secPerBeat;
                double b1 = t1 / secPerBeat;
                if (b0 < 0) { b0 = 0; b1 = juce::jmax(0.05, b1); }
                MidiNote n;
                n.pitch = e.pitch;
                n.velocity = juce::jlimit(1, 127, (int)std::lround(127.0f * e.amp));
                if (quantize)
                {
                    const double grid = 0.25;
                    n.startBeats = std::round(b0 / grid) * grid;
                    double dur = juce::jmax(grid, std::round((b1 - b0) / grid) * grid);
                    n.durationBeats = dur;
                }
                else
                {
                    n.startBeats = juce::jmax(0.0, b0);
                    n.durationBeats = juce::jmax(0.06, b1 - b0);
                }
                outNotes.push_back(n);
            }
            std::sort(outNotes.begin(), outNotes.end(), [](const MidiNote& a, const MidiNote& b) {
                if (std::abs(a.startBeats - b.startBeats) > 1e-6) return a.startBeats < b.startBeats;
                return a.pitch < b.pitch;
            });
            if (outNotes.size() > 4000)
            {
                std::vector<MidiNote> trimmed(outNotes.begin(), outNotes.begin() + 4000);
                outNotes = std::move(trimmed);
            }
            if (progress) progress(1.0f, "MIDI 转写完成，共 " + juce::String((int)outNotes.size()) + " 个音符");
            return true;
        }
        catch (const std::exception& e)
        {
            error = juce::String("MIDI 转写失败: ") + juce::String::fromUTF8(e.what());
            return false;
        }
    }

    void NeuralProcessor::transcribeDrums(const juce::AudioBuffer<float>& input, int sampleRate,
                                          double bpm, std::vector<MidiNote>& outNotes)
    {
        outNotes.clear();
        auto mono = toMono(input);
        const int n = mono.getNumSamples();
        if (n <= 0) return;
        const int hop = 128;
        const int frames = n / hop;
        const double sr = sampleRate;
        // 一阶分频
        const float aLow = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * 150.0f / (float)sr);
        const float aMidHi = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * 2500.0f / (float)sr);
        const float aHigh = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * 5000.0f / (float)sr);
        float lpLow = 0.0f, lpMid = 0.0f, lpHigh = 0.0f;
        std::vector<float> eLow(frames, 0.0f), eMid(frames, 0.0f), eHigh(frames, 0.0f);
        const float* d = mono.getReadPointer(0);
        for (int f = 0; f < frames; ++f)
        {
            float sumL = 0, sumM = 0, sumH = 0;
            for (int i = 0; i < hop; ++i)
            {
                const float x = d[f * hop + i];
                lpLow += aLow * (x - lpLow);
                lpMid += aMidHi * (x - lpMid);
                lpHigh += aHigh * (x - lpHigh);
                const float lo = lpLow;
                const float mid = lpMid - lpLow;
                const float hi = x - lpHigh;
                sumL += lo * lo; sumM += mid * mid; sumH += hi * hi;
            }
            eLow[(size_t)f] = std::sqrt(sumL / hop);
            eMid[(size_t)f] = std::sqrt(sumM / hop);
            eHigh[(size_t)f] = std::sqrt(sumH / hop);
        }
        auto preprocess = [&](std::vector<float>& e) {
            std::vector<float> out = e;
            for (size_t i = 1; i < out.size(); ++i) out[i] = juce::jmax(0.0f, out[i] - out[i - 1] * 0.92f);
            for (size_t i = 1; i < out.size(); ++i) out[i] = juce::jmax(out[i], out[i - 1] * 0.80f);
            return out;
        };
        auto fluxL = preprocess(eLow), fluxM = preprocess(eMid), fluxH = preprocess(eHigh);
        auto median = [](std::vector<float> v) { if (v.empty()) return 0.0f; std::sort(v.begin(), v.end()); return v[v.size() / 2]; };
        float maxL = 0, maxM = 0, maxH = 0;
        for (float v : fluxL) maxL = juce::jmax(maxL, v);
        for (float v : fluxM) maxM = juce::jmax(maxM, v);
        for (float v : fluxH) maxH = juce::jmax(maxH, v);
        const double frameSec = hop / sr;
        const double secPerBeat = 60.0 / juce::jmax(20.0, bpm);
        struct Hit { double beat; int pitch; int vel; };
        std::vector<Hit> hits;
        auto detect = [&](const std::vector<float>& flux, float maxV, int pitch, double threshold, int refractoryFrames) {
            if (maxV < 1e-5f) return;
            int last = -10000;
            for (int f = 2; f < frames - 1; ++f)
            {
                const float v = flux[(size_t)f];
                const float local = juce::jmax(flux[(size_t)(f - 1)], 0.0f);
                if (v > local && v >= flux[(size_t)(f + 1)] && v > maxV * (float)threshold)
                {
                    if (f - last < refractoryFrames) continue;
                    last = f;
                    const double t = f * frameSec;
                    double beat = t / secPerBeat;
                    const double grid = 0.25;
                    double q = std::round(beat / grid) * grid;
                    if (std::abs((q - beat) * secPerBeat) < 0.055) beat = q;
                    if (beat < 0.0) beat = 0.0;
                    int vel = juce::jlimit(30, 127, (int)(40 + 87 * (v / maxV)));
                    hits.push_back({ beat, pitch, vel });
                }
            }
        };
        detect(fluxL, maxL, 36, 0.16, (int)(0.21 / frameSec)); // 底鼓包络衰减慢，0.21s 不应期避免尾音二次触发
        // 军鼓/踩镲相对底鼓能量弱得多，阈值按各自频段峰值归一化
        // 军鼓候选：若该帧低频能量远高于中频（说明是底鼓/底鼓泛音而非军鼓），直接排除
        auto detectSnare = [&](const std::vector<float>& flux, float maxV, int pitch, double threshold, int refractoryFrames) {
            if (maxV < 1e-5f) return;
            int last = -10000;
            for (int f = 2; f < frames - 1; ++f)
            {
                const float v = flux[(size_t)f];
                // 军鼓特征：起音后 2~3 帧内高频（>5kHz）噪声能量相对低频不能太弱；底鼓的 5ms 敲击泛音衰减极快，达不到该比例
                float peakHi = 0.0f, peakLow = 0.0f;
                for (int k = f; k < juce::jmin(frames, f + 3); ++k)
                {
                    peakHi = juce::jmax(peakHi, eHigh[(size_t)k]);
                    peakLow = juce::jmax(peakLow, eLow[(size_t)k]);
                }
                if (peakHi < peakLow * 0.20f) continue;
                const float local = juce::jmax(flux[(size_t)(f - 1)], 0.0f);
                if (v > local && v >= flux[(size_t)(f + 1)] && v > maxV * (float)threshold)
                {
                    if (f - last < refractoryFrames) continue;
                    last = f;
                    const double t = f * frameSec;
                    double beat = t / secPerBeat;
                    const double grid = 0.25;
                    double q = std::round(beat / grid) * grid;
                    if (std::abs((q - beat) * secPerBeat) < 0.055) beat = q;
                    if (beat < 0.0) beat = 0.0;
                    int vel = juce::jlimit(30, 127, (int)(40 + 87 * (v / maxV)));
                    hits.push_back({ beat, pitch, vel });
                }
            }
        };
        detectSnare(fluxM, maxM, 38, 0.20, (int)(0.10 / frameSec));
        detect(fluxH, maxH, 42, 0.05, (int)(0.045 / frameSec));
        // 同拍可能真实叠加底鼓+军鼓：仅当军鼓频段明显强于低频（说明低频只是军鼓鼓体串音）时剔除该“底鼓”
        std::vector<Hit> clean;
        for (size_t i = 0; i < hits.size(); ++i)
        {
            const auto& h = hits[i];
            bool drop = false;
            if (h.pitch == 36)
            {
                for (size_t j = 0; j < hits.size() && !drop; ++j)
                {
                    const auto& s = hits[j];
                    if (s.pitch != 38) continue;
                    // 同时刻：军鼓的归一化起音强度明显高于低频起音 -> 低频是军鼓鼓体串入
                    if (std::abs(s.beat - h.beat) < 0.06 && s.vel > h.vel + 12) drop = true;
                    // 军鼓后 0.04~0.12 拍且更弱：军鼓尾音误触发
                    if (s.vel > h.vel && h.beat - s.beat > 0.04 && h.beat - s.beat < 0.12) drop = true;
                }
            }
            if (!drop) clean.push_back(h);
        }
        std::sort(clean.begin(), clean.end(), [](const Hit& a, const Hit& b) {
            if (std::abs(a.beat - b.beat) > 1e-6) return a.beat < b.beat;
            return a.pitch < b.pitch;
        });
        // 去重（同音高、同量化位置）
        std::vector<Hit> uniq;
        for (auto& h : clean)
        {
            bool dup = false;
            for (auto it = uniq.rbegin(); it != uniq.rend() && it->beat >= h.beat - 0.01; ++it)
                if (it->pitch == h.pitch && std::abs(it->beat - h.beat) < 0.02) { dup = true; break; }
            if (!dup) uniq.push_back(h);
        }
        for (auto& h : uniq)
        {
            MidiNote n;
            n.pitch = h.pitch;
            n.startBeats = h.beat;
            n.durationBeats = h.pitch == 42 ? 0.125 : 0.25;
            n.velocity = h.vel;
            outNotes.push_back(n);
        }
        if (outNotes.size() > 3000) outNotes.resize(3000);
    }
}