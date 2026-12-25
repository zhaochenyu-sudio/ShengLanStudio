#include "AudioEngine.h"
#include "Neural.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace sl
{
    namespace
    {
        constexpr double kTwoPi = 6.28318530717958647692;

        float midiToHz(float midi) { return 440.0f * std::pow(2.0f, (midi - 69.0f) / 12.0f); }

        float synthWave(int type, double phase)
        {
            const double p = phase - std::floor(phase);
            switch (type)
            {
                case 0: return (float)std::sin(kTwoPi * p);
                case 1: return (float)(4.0 * std::abs(p - 0.5) - 1.0);
                case 2: return (float)(2.0 * p - 1.0);
                case 3: return (float)(p < 0.5 ? 1.0 : -1.0);
                default: return (float)std::sin(kTwoPi * p);
            }
        }

        void addSynthNote(juce::AudioBuffer<float>& buf, double startSec, double durSec, double freq, float gain,
                          int waveType, double attack, double release, double pan, double sr, double vibratoHz = 0.0, double vibratoDepth = 0.0)
        {
            const int start = (int)(startSec * sr);
            const int len = juce::jmax(1, (int)((durSec + release) * sr));
            const double panL = std::cos((pan * 0.5 + 0.5) * juce::MathConstants<double>::halfPi);
            const double panR = std::sin((pan * 0.5 + 0.5) * juce::MathConstants<double>::halfPi);
            double phase = 0.0; // 相位以“周期(cycles)”计，synthWave 内部自行取小数再计算波形
            float lp = 0.0f;
            const float cutoff = (float)juce::jlimit(250.0, 12000.0, freq * 6.5);
            const float lpCoef = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * cutoff / (float)sr);
            const int numSamples = buf.getNumSamples();
            float* outL = buf.getWritePointer(0);
            float* outR = buf.getWritePointer(1);
            const float gl = (float)panL * gain;
            const float gr = (float)panR * gain;
            for (int i = 0; i < len; ++i)
            {
                const int idx = start + i;
                if (idx < 0 || idx >= numSamples) continue;
                const double t = i / sr;
                double env = 1.0;
                if (attack > 0 && t < attack) env = t / attack;
                if (t > durSec)
                {
                    if (release > 0) env *= juce::jmax(0.0, 1.0 - (t - durSec) / release);
                    else env = 0.0;
                }
                const double vib = vibratoDepth > 0 ? 1.0 + vibratoDepth * std::sin(kTwoPi * vibratoHz * t) : 1.0;
                const double f = freq * vib;
                phase += f / sr; // 每采样前进 f/sr 个周期（A4=440Hz 在 48kHz 下约 0.00917 周期/采样）
                const float raw = synthWave(waveType, phase);
                lp += lpCoef * (raw - lp);
                const float v = lp * (float)env;
                outL[idx] += v * gl;
                outR[idx] += v * gr;
            }
        }

        void addDrumKick(juce::AudioBuffer<float>& buf, double startSec, float gain, double sr)
        {
            const int start = (int)(startSec * sr);
            const int len = (int)(0.36 * sr);
            double phase = 0.0;
            for (int i = 0; i < len; ++i)
            {
                const int idx = start + i;
                if (idx < 0 || idx >= buf.getNumSamples()) continue;
                const double t = i / sr;
                const double f = 46.0 + 115.0 * std::exp(-t * 32.0);
                phase += kTwoPi * f / sr;
                double env = std::exp(-t * 11.0);
                if (t < 0.003) env *= t / 0.003;
                const float v = std::tanh((float)(std::sin(phase) * env) * 1.5f) * gain;
                buf.getWritePointer(0)[idx] += v;
                buf.getWritePointer(1)[idx] += v;
            }
        }

        void addDrumNoise(juce::AudioBuffer<float>& buf, double startSec, float gain, double decay, double sr, int seed, double snareHz = 0.0)
        {
            const int start = (int)(startSec * sr);
            const int len = (int)(juce::jmin(0.5, 6.0 / juce::jmax(5.0, decay)) * sr);
            juce::Random rng(seed);
            float lp = 0.0f;
            double phase = 0.0;
            bool noiseForHat = snareHz <= 0.0;
            for (int i = 0; i < len; ++i)
            {
                const int idx = start + i;
                if (idx < 0 || idx >= buf.getNumSamples()) continue;
                const double t = i / sr;
                const float n = rng.nextFloat() * 2.0f - 1.0f;
                lp += (noiseForHat ? 0.92f : 0.68f) * (n - lp);
                float h = n - lp;
                if (snareHz > 0)
                {
                    phase += kTwoPi * snareHz * (1.0 + 0.4 * std::exp(-t * 35.0)) / sr;
                    h += (float)(std::sin(phase) * 0.55);
                }
                const float v = h * (float)std::exp(-t * decay) * gain;
                buf.getWritePointer(0)[idx] += v * 0.97f;
                buf.getWritePointer(1)[idx] += v;
            }
        }

        // 按 Warp 标记映射（拍 → 源素材采样位置）求值，首尾按首/末线段外推。
        double warpMapSampleAt(const std::vector<std::pair<double, double>>& map, double beat)
        {
            if (map.size() < 2) return 0.0;
            const int last = (int)map.size() - 1;
            int k = 0;
            if (beat >= map[(size_t)last].first) k = last - 1;
            else if (beat > map[0].first)
            {
                int lo = 0, hi = last;
                while (lo + 1 < hi)
                {
                    const int mid = (lo + hi) / 2;
                    if (map[(size_t)mid].first <= beat) lo = mid; else hi = mid;
                }
                k = lo;
            }
            const double b0 = map[(size_t)k].first, s0 = map[(size_t)k].second;
            const double b1 = map[(size_t)k + 1].first, s1 = map[(size_t)k + 1].second;
            if (b1 <= b0 + 1.0e-12) return s0;
            return s0 + (beat - b0) * (s1 - s0) / (b1 - b0);
        }

        // WSOLA（Waveform Similarity Overlap-Add）保音高时间拉伸：
        // 75% 重叠 Hann 帧 + 归一化互相关搜索最佳拼接相位，输出与源素材同采样率，
        // 只改变时间轴长度，不改变音高。适用于逐标记变速与任意倍率拉伸。
        std::shared_ptr<juce::AudioBuffer<float>> wsolaStretchWarp(
            const juce::AudioBuffer<float>& src,
            const std::vector<std::pair<double, double>>& map,
            double warpStartBeat, double beatsPerSec, int outSamples, double sr)
        {
            auto out = std::make_shared<juce::AudioBuffer<float>>(2, juce::jmax(1, outSamples));
            out->clear();
            const int srcLen = src.getNumSamples();
            if (outSamples <= 0 || srcLen <= 1 || map.size() < 2) return out;

            const int srcCh = juce::jmax(1, src.getNumChannels());
            int frameLen = (int)std::llround(sr * 0.0426667 / 4.0) * 4;
            frameLen = juce::jlimit(512, 4096, frameLen); // 44.1/48kHz 下约 2048 点
            const int hop = frameLen / 4;
            const int corrLen = frameLen / 2;
            const int searchRadius = juce::jmax(64, (int)std::llround(sr * 0.012));

            const int pad = frameLen + searchRadius + 4;
            std::vector<float> mono((size_t)srcLen + (size_t)pad * 2, 0.0f);
            for (int i = 0; i < srcLen; ++i)
            {
                float m = 0.0f;
                for (int ch = 0; ch < srcCh; ++ch) m += src.getSample(ch, i);
                mono[(size_t)(i + pad)] = m / (float)srcCh;
            }
            auto monoAt = [&](int idx) -> float
            {
                const int j = idx + pad;
                return (j >= 0 && j < (int)mono.size()) ? mono[(size_t)j] : 0.0f;
            };

            std::vector<float> win((size_t)frameLen, 0.0f);
            for (int i = 0; i < frameLen; ++i)
                win[(size_t)i] = 0.5f - 0.5f * std::cos(kTwoPi * (double)i / (double)juce::jmax(1, frameLen - 1));
            std::vector<float> winSum((size_t)outSamples, 0.0f);
            std::vector<float> correlationRef((size_t)corrLen, 0.0f);

            const int firstFrame = -(frameLen / hop + 2);
            const int lastFrame = (int)std::ceil((double)(outSamples + frameLen) / (double)hop) + 1;
            int prevStart = 0;
            bool havePrev = false;

            for (int f = firstFrame; f <= lastFrame; ++f)
            {
                const double center = (double)f * (double)hop;
                const int outStart = (int)std::llround(center) - frameLen / 2;
                if (outStart >= outSamples || outStart + frameLen <= 0) continue;

                const double beat = warpStartBeat + (center / sr) * beatsPerSec;
                const double srcCenter = warpMapSampleAt(map, beat);
                const int idealStart = (int)std::llround(srcCenter - (double)frameLen * 0.5);
                int chosenStart = idealStart;

                if (havePrev)
                {
                    const int refStart = prevStart + hop;
                    double refEnergy = 0.0;
                    for (int i = 0; i < corrLen; ++i)
                    {
                        const float v = monoAt(refStart + i);
                        correlationRef[(size_t)i] = v;
                        refEnergy += (double)v * (double)v;
                    }
                    if (refEnergy > 1.0e-8)
                    {
                        auto scoreAt = [&](int delta) -> double
                        {
                            const int startCandidate = idealStart + delta;
                            double dot = 0.0, energy = 0.0;
                            for (int i = 0; i < corrLen; i += 2)
                            {
                                const float cv = monoAt(startCandidate + i);
                                dot += (double)cv * (double)correlationRef[(size_t)i];
                                energy += (double)cv * (double)cv;
                            }
                            if (energy < 1.0e-10) return -2.0;
                            return dot / std::sqrt(energy * refEnergy);
                        };
                        double bestScore = -2.0;
                        int bestDelta = 0;
                        for (int d = -searchRadius; d <= searchRadius; d += 2)
                        {
                            const double sc = scoreAt(d);
                            if (sc > bestScore) { bestScore = sc; bestDelta = d; }
                        }
                        for (int d = bestDelta - 1; d <= bestDelta + 1; ++d)
                        {
                            if (d == bestDelta) continue;
                            const double sc = scoreAt(d);
                            if (sc > bestScore) { bestScore = sc; bestDelta = d; }
                        }
                        if (bestScore > -1.5) chosenStart = idealStart + bestDelta;
                    }
                }
                prevStart = chosenStart;
                havePrev = true;

                for (int i = 0; i < frameLen; ++i)
                {
                    const int o = outStart + i;
                    if (o < 0 || o >= outSamples) continue;
                    const float w = win[(size_t)i];
                    winSum[(size_t)o] += w;
                    const int sidx = chosenStart + i;
                    if (sidx < 0 || sidx >= srcLen) continue;
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        const int sc = juce::jmin(ch, srcCh - 1);
                        out->addSample(ch, o, src.getSample(sc, sidx) * w);
                    }
                }
            }

            for (int i = 0; i < outSamples; ++i)
            {
                const float ws = winSum[(size_t)i];
                if (ws > 1.0e-4f)
                {
                    const float g = 1.0f / ws;
                    out->getWritePointer(0)[i] *= g;
                    out->getWritePointer(1)[i] *= g;
                }
                else
                {
                    out->setSample(0, i, 0.0f);
                    out->setSample(1, i, 0.0f);
                }
            }
            return out;
        }
    }

    AudioEngine::AudioEngine(ProjectStore& s, VstHost& v) : store(s), vst(v)
    {
        formatManager.registerBasicFormats();
        masterAuxReverb = std::make_unique<BuiltinFx>("reverb", 48000.0, 4096);
        masterAuxDelay = std::make_unique<BuiltinFx>("delay", 48000.0, 4096);
        masterAuxReverb->setParams({ { "p0", 0.78 }, { "p1", 0.45 }, { "p2", 0.35 }, { "p3", 0.9 } });
        masterAuxDelay->setParams({ { "p0", 330.0 }, { "p1", 0.32 }, { "p2", 0.4 }, { "p3", 5200.0 } });
        masterBuf.setSize(2, 4096);
        auxABuf.setSize(2, 4096);
        auxBBuf.setSize(2, 4096);
        liveBuf.setSize(2, 4096);
        for (auto& vc : voices) { vc.adsr.setSampleRate(48000.0); vc.adsr.setParameters(vc.adsrParams); }
    }

    AudioEngine::~AudioEngine()
    {
        shutdownDevice();
    }

    juce::File AudioEngine::audioStateFile() const
    {
        auto dir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("ShengLanStudio");
        dir.createDirectory();
        return dir.getChildFile("audio_device.xml");
    }

    void AudioEngine::saveDeviceState() const
    {
        // 直接按当前真正运行的设备写状态（JUCE 的 lastExplicitSettings 只在部分流程里刷新，容易写到旧后端）
        auto* dev = deviceManager.getCurrentAudioDevice();
        if (dev == nullptr) return;
        auto* typeObj = deviceManager.getCurrentDeviceTypeObject();
        const auto setup = deviceManager.getAudioDeviceSetup();
        juce::XmlElement xml("DEVICESETUP");
        xml.setAttribute("deviceType", typeObj != nullptr ? typeObj->getTypeName() : juce::String("Windows Audio"));
        xml.setAttribute("audioOutputDeviceName", setup.outputDeviceName);
        xml.setAttribute("audioInputDeviceName", setup.inputDeviceName);
        xml.setAttribute("audioDeviceRate", dev->getCurrentSampleRate());
        xml.setAttribute("audioDeviceBufferSize", dev->getCurrentBufferSizeSamples());
        xml.writeTo(audioStateFile());
    }

    juce::String AudioEngine::getCurrentDeviceTypeName() const
    {
        if (auto* t = deviceManager.getCurrentDeviceTypeObject())
            return t->getTypeName();
        return {};
    }

    juce::String AudioEngine::getCurrentDeviceName() const
    {
        if (auto* dev = deviceManager.getCurrentAudioDevice())
            return dev->getName();
        return {};
    }

    bool AudioEngine::isUsingAsio() const
    {
        return getCurrentDeviceTypeName().containsIgnoreCase("ASIO");
    }

    juce::String AudioEngine::takePluginWarning()
    {
        const juce::ScopedLock sl(warningLock);
        auto w = pendingPluginWarning;
        pendingPluginWarning.clear();
        return w;
    }

    juce::Optional<juce::AudioPlayHead::PositionInfo> AudioEngine::EnginePlayHead::getPosition() const
    {
        const double sr = juce::jmax(8000.0, (double)engine.sampleRate.load());
        const double b = juce::jmax(20.0, engine.bpm.load());
        const double samples = juce::jmax(0.0, engine.positionSamples.load());
        const double ppq = samples * b / (60.0 * sr);
        PositionInfo p;
        p.setTimeInSamples((juce::int64)samples);
        p.setTimeInSeconds(samples / sr);
        p.setBpm(b);
        TimeSignature ts;
        ts.numerator = 4;
        ts.denominator = 4;
        p.setTimeSignature(ts);
        p.setPpqPosition(ppq);
        p.setPpqPositionOfLastBarStart(std::floor(ppq / 4.0) * 4.0);
        LoopPoints lp;
        lp.ppqStart = engine.loopStartBeats.load();
        lp.ppqEnd = engine.loopEndBeats.load();
        p.setLoopPoints(lp);
        p.setIsPlaying(engine.playing.load());
        p.setIsRecording(engine.recording.load());
        p.setIsLooping(engine.loopEnabled.load());
        return p;
    }

    bool AudioEngine::initialiseDevice()
    {
        // 优先恢复上次在「音频设置」里选定的后端（如 ASIO 驱动）+ 输出设备 + 采样率/缓冲区；
        // 文件不存在、设备被拔掉或驱动打开失败时，自动回落到系统默认设备（WASAPI 共享模式）。
        std::unique_ptr<juce::XmlElement> saved;
        const auto sf = audioStateFile();
        if (sf.existsAsFile()) saved = juce::XmlDocument::parse(sf);

        if (saved != nullptr)
        {
            const auto err = deviceManager.initialise(0, 2, saved.get(), false);
            if (err.isNotEmpty() || deviceManager.getCurrentAudioDevice() == nullptr)
                deviceManager.closeAudioDevice();
        }
        if (deviceManager.getCurrentAudioDevice() == nullptr)
        {
            // 干净地切回 Windows Audio，避免上次失败留下的 ASIO 类型与 WASAPI 设备错位（错位后再切 ASIO 会重复打开驱动导致卡死）
            deviceManager.setCurrentAudioDeviceType("Windows Audio", false);
            if (deviceManager.getCurrentAudioDevice() == nullptr)
            {
                auto err = deviceManager.initialiseWithDefaultDevices(0, 2);
                if ((err.isNotEmpty() || deviceManager.getCurrentAudioDevice() == nullptr) && deviceManager.getCurrentAudioDevice() == nullptr)
                {
                    // 再尝试直接使用 WASAPI/Windows Audio
                    auto err2 = deviceManager.initialise(0, 2, nullptr, true);
                    if (err2.isNotEmpty() && deviceManager.getCurrentAudioDevice() == nullptr) return false;
                }
            }
        }
        if (auto* dev = deviceManager.getCurrentAudioDevice())
        {
            sampleRate.store((int)dev->getCurrentSampleRate());
            blockSize.store(dev->getCurrentBufferSizeSamples());
        }
        deviceManager.addAudioCallback(this);
        saveDeviceState();
        return true;
    }

    void AudioEngine::shutdownDevice()
    {
        saveDeviceState();
        deviceManager.removeAudioCallback(this);
        deviceManager.closeAudioDevice();
    }

    std::unique_ptr<AudioEngine::FxNode> AudioEngine::makeFxNode(const EffectSlot& slot, double sr, int block, bool isInstrument)
    {
        auto node = std::make_unique<FxNode>();
        node->slot = slot;
        node->bypass.store(slot.bypass);
        node->isInstrument = isInstrument;
        if (slot.placeholder) return node; // Live 占位设备仅用于展示，不参与音频处理
        const auto type = slot.type.toLowerCase();
        if (type.startsWith("vst"))
        {
            const auto key = slot.pluginId.isNotEmpty() ? slot.pluginId : slot.pluginName;
            // 预检隔离：先在子进程试跑插件，卡死/崩溃的第三方插件直接跳过，保护主程序与音频线程
            if (!vst.probePluginSafe(key))
            {
                const juce::ScopedLock sl(warningLock);
                pendingPluginWarning = "已跳过不兼容插件「" + slot.pluginName + "」（在预检中无响应，已隔离保护音频引擎；可更换官方版或其他音色插件）";
                return node;
            }
            juce::String err;
            node->plugin = vst.createInstance(key, sr, block, err);
            if (node->plugin == nullptr && slot.pluginName.isNotEmpty() && slot.pluginName != key)
                node->plugin = vst.createInstance(slot.pluginName, sr, block, err);
            if (node->plugin != nullptr)
            {
                node->plugin->setPlayHead(&playHead);
                node->plugin->prepareToPlay(sr, block);
                if (slot.state.getSize() > 0)
                    node->plugin->setStateInformation(slot.state.getData(), (int)slot.state.getSize());
            }
        }
        else
        {
            node->builtin = std::make_unique<BuiltinFx>(type, sr, block);
            node->builtin->setParams(slot.params);
        }
        return node;
    }

    void AudioEngine::buildTrackFx(TrackRender& tr, const Track& t, double sr, int block)
    {
        for (auto& s : t.inserts)
        {
            auto node = makeFxNode(s, sr, block, false);
            if (node->plugin != nullptr || node->builtin != nullptr) tr.inserts.push_back(std::move(node));
        }
        if (t.kind == "midi" && !t.instruments.empty())
        {
            auto node = makeFxNode(t.instruments[0], sr, block, true);
            if (node->plugin != nullptr)
            {
                tr.instrument = std::move(node);
                tr.hasVstInstrument = true;
            }
        }
    }

    std::shared_ptr<juce::AudioBuffer<float>> AudioEngine::loadAssetBuffer(const juce::String& assetId)
    {
        auto it = assetCache.find(assetId);
        if (it != assetCache.end()) return it->second;
        auto file = store.getAssetFile(assetId);
        if (!file.existsAsFile()) return nullptr;
        std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
        if (reader == nullptr) return nullptr;
        const int srcLen = (int)reader->lengthInSamples;
        const int srcCh = juce::jmax(1, (int)reader->numChannels);
        if (srcLen <= 0) return nullptr;
        juce::AudioBuffer<float> raw(srcCh, srcLen);
        reader->read(&raw, 0, srcLen, 0, true, true);

        // 转成立体声
        juce::AudioBuffer<float> stereo(2, srcLen);
        if (srcCh >= 2)
        {
            stereo.copyFrom(0, 0, raw, 0, 0, srcLen);
            stereo.copyFrom(1, 0, raw, 1, 0, srcLen);
        }
        else
        {
            stereo.copyFrom(0, 0, raw, 0, 0, srcLen);
            stereo.copyFrom(1, 0, raw, 0, 0, srcLen);
        }
        const int sr = (int)reader->sampleRate;
        const int engSr = juce::jmax(8000, sampleRate.load());
        auto out = std::make_shared<juce::AudioBuffer<float>>();
        if (sr != engSr) *out = NeuralProcessor::resampleBuffer(stereo, sr, engSr, 2);
        else *out = std::move(stereo);
        assetCache[assetId] = out;
        return out;
    }

    std::shared_ptr<juce::AudioBuffer<float>> AudioEngine::renderMidiClipBuffer(const Clip& clip, double projectBpm, const juce::String& role)
    {
        const int sr = juce::jmax(8000, sampleRate.load());
        const double spb = 60.0 / juce::jmax(20.0, projectBpm);
        double maxNoteEnd = clip.lengthBeats;
        for (auto& n : clip.notes) maxNoteEnd = juce::jmax(maxNoteEnd, n.startBeats + n.durationBeats);
        const double durSec = maxNoteEnd * spb;
        const int totalSamples = juce::jmax(1, (int)std::ceil((durSec + 0.35) * sr));
        auto buf = std::make_shared<juce::AudioBuffer<float>>(2, totalSamples);
        buf->clear();
        if (clip.notes.empty()) return buf;
        const auto r = role.toLowerCase();
        const bool isDrums = (r == "drums" || r == "percussion");
        const bool isBass = (r == "bass");
        const bool isLead = (r == "lead" || r == "melody" || r == "vocal" || r == "vocals");
        const bool isPad = (r == "pad" || r == "atmos");
        int seed = 1;
        for (auto& n : clip.notes)
        {
            const double startSec = n.startBeats * spb;
            const double noteDur = juce::jmax(0.03, n.durationBeats * spb);
            const float vel = juce::jlimit(0.05f, 1.0f, n.velocity / 127.0f);
            if (isDrums)
            {
                if (n.pitch == 36 || n.pitch == 35) addDrumKick(*buf, startSec, 0.9f * vel, sr);
                else if (n.pitch == 38 || n.pitch == 40 || n.pitch == 39)
                {
                    addDrumNoise(*buf, startSec, 0.55f * vel, 22.0, sr, seed++, n.pitch == 40 ? 210.0 : 185.0);
                }
                else if (n.pitch == 42 || n.pitch == 44) addDrumNoise(*buf, startSec, 0.24f * vel, 85.0, sr, seed++);
                else if (n.pitch == 46) addDrumNoise(*buf, startSec, 0.28f * vel, 28.0, sr, seed++);
                else if (n.pitch == 49 || n.pitch == 57) addDrumNoise(*buf, startSec, 0.26f * vel, 60.0, sr, seed++);
                else if (n.pitch == 41 || n.pitch == 43 || n.pitch == 45 || n.pitch == 47 || n.pitch == 48 || n.pitch == 50)
                {
                    const double tomHz = 80.0 + (n.pitch - 41) * 18.0;
                    addSynthNote(*buf, startSec, noteDur * 0.6, tomHz, 0.55f * vel, 0, 0.002, 0.1, 0.0, sr);
                }
                else addDrumKick(*buf, startSec, 0.6f * vel, sr);
            }
            else if (isBass)
            {
                const double f = midiToHz((float)n.pitch);
                addSynthNote(*buf, startSec, noteDur * 0.92, f, 0.42f * vel, 1, 0.008, 0.08, 0.0, sr);
                addSynthNote(*buf, startSec, noteDur * 0.92, f, 0.30f * vel, 0, 0.006, 0.08, 0.0, sr);
                addSynthNote(*buf, startSec, noteDur * 0.92, f * 2.0, 0.08f * vel, 1, 0.01, 0.08, 0.0, sr);
            }
            else if (isPad)
            {
                const double f = midiToHz((float)n.pitch);
                addSynthNote(*buf, startSec, noteDur, f, 0.17f * vel, 1, 0.22, 0.45, -0.35, sr);
                addSynthNote(*buf, startSec, noteDur, f * 1.004, 0.12f * vel, 0, 0.28, 0.45, 0.35, sr);
            }
            else if (isLead)
            {
                const double f = midiToHz((float)n.pitch);
                const bool vox = (r == "vocal" || r == "vocals");
                addSynthNote(*buf, startSec, noteDur * 0.95, f, 0.34f * vel, vox ? 1 : 2, vox ? 0.02 : 0.01, 0.12, 0.08, sr, 5.4, 0.006);
                addSynthNote(*buf, startSec, noteDur * 0.95, f, 0.18f * vel, 0, 0.015, 0.12, -0.12, sr);
            }
            else // chords / keys
            {
                const double f = midiToHz((float)n.pitch);
                addSynthNote(*buf, startSec, noteDur * 0.95, f, 0.19f * vel, 1, 0.015, 0.2, -0.25, sr);
                addSynthNote(*buf, startSec, noteDur * 0.95, f * 1.003, 0.11f * vel, 2, 0.02, 0.2, 0.28, sr);
            }
        }
        // 防止叠加削波
        float peak = 0.0f;
        for (int ch = 0; ch < 2; ++ch) peak = juce::jmax(peak, buf->getMagnitude(ch, 0, buf->getNumSamples()));
        if (peak > 0.92f) buf->applyGain(0.9f / peak);
        return buf;
    }

    void AudioEngine::resetTransportStateForSeek()
    {
        seekReset.store(true);
    }

    void AudioEngine::rebuild(const Project& p)
    {
        const double oldBeat = getPositionBeats();
        const juce::ScopedLock sl(structureLock);
        lastProjectCopy = p;
        const int sr = juce::jmax(8000, sampleRate.load());
        const int bs = juce::jmax(32, blockSize.load());
        maxBufferSamples = juce::jmax(2048, bs * 2);
        masterBuf.setSize(2, maxBufferSamples, false, false, true);
        auxABuf.setSize(2, maxBufferSamples, false, false, true);
        auxBBuf.setSize(2, maxBufferSamples, false, false, true);
        liveBuf.setSize(2, maxBufferSamples, false, false, true);
        masterAuxReverb->prepare(sr, maxBufferSamples);
        masterAuxDelay->prepare(sr, maxBufferSamples);

        const int oldSr = juce::jmax(8000, sampleRate.load());
        juce::ignoreUnused(oldSr);
        // 重建前释放所有插件编辑器（底部内嵌 / 独立窗口），避免插件实例销毁后遗留悬挂界面
        for (auto& tr : tracks)
        {
            for (auto& n : tr->inserts) if (n && n->plugin) vst.closeEditorsFor(n->plugin.get());
            if (tr->instrument && tr->instrument->plugin) vst.closeEditorsFor(tr->instrument->plugin.get());
        }
        for (auto& n : masterFx) if (n && n->plugin) vst.closeEditorsFor(n->plugin.get());
        tracks.clear();
        masterFx.clear();
        bpm.store(juce::jlimit(30.0, 300.0, p.bpm));
        const double spb = 60.0 / bpm.load();
        const double unit = (double)sr * spb;
        sequenceEndSamples = 16.0 * unit;
        bool soloAny = false;

        for (auto& t : p.tracks)
        {
            auto tr = std::make_unique<TrackRender>();
            tr->id = t.id; tr->name = t.name; tr->role = t.role; tr->kind = t.kind; tr->color = t.color;
            tr->volume.store((float)t.volume);
            tr->pan.store((float)t.pan);
            tr->trimDb.store((float)t.aiTrimDb);
            tr->sendA.store((float)t.sendA);
            tr->sendB.store((float)t.sendB);
            tr->muted.store(t.muted);
            tr->solo.store(t.solo);
            tr->aiLocked.store(t.aiLocked);
            tr->armed.store(t.armed);
            if (t.solo) soloAny = true;
            tr->scratch.setSize(2, maxBufferSamples, false, false, true);
            tr->scratch.clear();
            buildTrackFx(*tr, t, sr, maxBufferSamples);

            for (auto& c : t.clips)
            {
                ClipRender cr;
                cr.clipId = c.id;
                cr.startBeats = c.startBeats;
                cr.gain = c.gain;
                cr.fadeInSec = c.fadeInSec;
                cr.fadeOutSec = c.fadeOutSec;
                cr.reversed = c.reversed;
                const int64_t clipStartSample = (int64_t)std::llround(c.startBeats * unit);
                if (c.kind == "midi")
                {
                    cr.isMidi = true;
                    if (tr->hasVstInstrument)
                    {
                        for (auto& n : c.notes)
                        {
                            ClipRender::NoteEv ev;
                            ev.onSample = (int)((c.startBeats + n.startBeats) * unit);
                            ev.offSample = ev.onSample + juce::jmax((int)(0.03 * sr), (int)(n.durationBeats * unit));
                            ev.pitch = juce::jlimit(0, 127, n.pitch);
                            ev.velocity = juce::jlimit(1, 127, n.velocity);
                            cr.midiEvents.push_back(ev);
                            cr.midiEndSample = juce::jmax(cr.midiEndSample, ev.offSample);
                        }
                        cr.lengthSamples = juce::jmax((int)(c.lengthBeats * unit), cr.midiEndSample - (int)clipStartSample);
                    }
                    else
                    {
                        auto buf = renderMidiClipBuffer(c, bpm.load(), t.role);
                        cr.buffer = buf;
                        cr.lengthSamples = buf->getNumSamples();
                        cr.offsetSamples = 0;
                    }
                }
                else
                {
                    auto buf = loadAssetBuffer(c.assetId);
                    if (buf == nullptr) continue;
                    cr.buffer = buf;
                    if (c.warpEnabled && c.warpMarkers.size() >= 2)
                    {
                        // Warp 片段在重建阶段用 WSOLA 预渲染为保音高拉伸缓冲；播放/离线导出直接读取成品
                        const double warpBps = p.bpm / 60.0;
                        // 输出时长以时间线上的片段长度（lengthBeats）为准，标记映射负责决定各区间拉伸倍率
                        const double warpOutSec = c.lengthBeats > 0.01 ? c.lengthBeats / warpBps : c.durationSec;
                        int len = warpOutSec > 0.0 ? (int)std::llround(warpOutSec * sr) : 0;
                        if (len <= 0) continue;
                        auto markers = c.warpMarkers;
                        std::sort(markers.begin(), markers.end(), [](const WarpPoint& a, const WarpPoint& b) { return a.beat < b.beat; });
                        std::vector<std::pair<double, double>> sampleMap;
                        sampleMap.reserve(markers.size());
                        juce::String cacheKey = c.assetId + "|" + juce::String(sr) + "|" + juce::String(len) + "|"
                            + juce::String(c.warpContentStartBeats, 10) + "|" + juce::String(warpBps, 10);
                        for (auto& m : markers)
                        {
                            sampleMap.emplace_back(m.beat, m.sec * (double)sr);
                            cacheKey += "|" + juce::String(m.beat, 10) + ":" + juce::String(m.sec, 10);
                        }
                        std::shared_ptr<juce::AudioBuffer<float>> stretched;
                        auto cached = warpCache.find(cacheKey);
                        if (cached != warpCache.end())
                        {
                            stretched = cached->second;
                        }
                        else
                        {
                            if (warpCache.size() >= 24) warpCache.clear();
                            stretched = wsolaStretchWarp(*buf, sampleMap, c.warpContentStartBeats, warpBps, len, (double)sr);
                            warpCache[cacheKey] = stretched;
                        }
                        cr.buffer = stretched;
                        cr.offsetSamples = 0;
                        cr.lengthSamples = len;
                        cr.warp = false;
                        cr.warpMap.clear();
                    }
                    else
                    {
                        cr.offsetSamples = juce::jmax(0, (int)std::llround(c.offsetSec * sr));
                        int len = c.durationSec > 0.0 ? (int)std::llround(c.durationSec * sr) : (buf->getNumSamples() - cr.offsetSamples);
                        len = juce::jmin(len, buf->getNumSamples() - cr.offsetSamples);
                        if (len <= 0) continue;
                        cr.lengthSamples = len;
                    }
                }
                sequenceEndSamples = juce::jmax(sequenceEndSamples, (double)clipStartSample + (double)cr.lengthSamples);
                tr->clips.push_back(std::move(cr));
            }
            tracks.push_back(std::move(tr));
        }
        for (auto& slot : p.masterFx)
        {
            auto node = makeFxNode(slot, sr, maxBufferSamples, false);
            if (node->plugin != nullptr || node->builtin != nullptr) masterFx.push_back(std::move(node));
        }
        anySolo.store(soloAny);
        masterVolume.store((float)p.masterVolume);
        masterTrimDb.store((float)p.masterAiTrimDb);
        loopStartBeats.store(p.loopStartBeats);
        loopEndBeats.store(p.loopEndBeats);
        loopStartSample.store((int)(p.loopStartBeats * unit));
        loopEndSample.store((int)(p.loopEndBeats * unit));
        loopEnabled.store(p.loopEnabled);
        positionSamples.store(juce::jmax(0.0, oldBeat) * (double)sr * 60.0 / bpm.load());
        seekReset.store(true);
    }

    void AudioEngine::updateTrackParams(const Project& p)
    {
        const juce::ScopedLock sl(structureLock);
        bool soloAny = false;
        for (int i = 0; i < (int)p.tracks.size() && i < (int)tracks.size(); ++i)
        {
            auto& t = p.tracks[(size_t)i];
            auto& tr = *tracks[(size_t)i];
            if (tr.id != t.id) continue;
            tr.volume.store((float)t.volume);
            tr.pan.store((float)t.pan);
            tr.trimDb.store((float)t.aiTrimDb);
            tr.sendA.store((float)t.sendA);
            tr.sendB.store((float)t.sendB);
            tr.muted.store(t.muted);
            tr.solo.store(t.solo);
            tr.aiLocked.store(t.aiLocked);
            tr.armed.store(t.armed);
            if (t.solo) soloAny = true;
        }
        anySolo.store(soloAny);
    }

    void AudioEngine::updateMasterParams(const Project& p)
    {
        masterVolume.store((float)p.masterVolume);
        masterTrimDb.store((float)p.masterAiTrimDb);
        loopEnabled.store(p.loopEnabled);
        setLoopRange(p.loopStartBeats, p.loopEndBeats);
    }

    void AudioEngine::setPlaying(bool shouldPlay)
    {
        if (shouldPlay)
        {
            const double sr = juce::jmax(8000, sampleRate.load());
            const double spb = 60.0 / bpm.load();
            if (!loopEnabled.load() && positionSamples.load() >= sequenceEndSamples - 8.0)
                positionSamples.store(loopStartBeats.load() * sr * spb);
            seekReset.store(true);
            playing.store(true);
        }
        else playing.store(false);
    }
    void AudioEngine::togglePlay() { setPlaying(!playing.load()); }
    void AudioEngine::stopPlayback()
    {
        playing.store(false);
        positionSamples.store(0.0);
        seekReset.store(true);
    }
    void AudioEngine::seekBeats(double beat)
    {
        const double sr = juce::jmax(8000, sampleRate.load());
        const double spb = 60.0 / bpm.load();
        positionSamples.store(juce::jmax(0.0, beat) * sr * spb);
        seekReset.store(true);
    }
    double AudioEngine::getPositionBeats() const
    {
        const double sr = juce::jmax(8000, sampleRate.load());
        const double spb = 60.0 / bpm.load();
        return positionSamples.load() / (sr * spb);
    }
    void AudioEngine::setLoopRange(double startB, double endB)
    {
        loopStartBeats.store(juce::jmax(0.0, startB));
        loopEndBeats.store(juce::jmax(startB + 0.25, endB));
        const double sr = juce::jmax(8000, sampleRate.load());
        const double spb = 60.0 / bpm.load();
        loopStartSample.store((int)(loopStartBeats.load() * sr * spb));
        loopEndSample.store((int)(loopEndBeats.load() * sr * spb));
    }
    void AudioEngine::launchSessionClip(int trackIndex, int clipIndex, bool loop)
    {
        const juce::ScopedLock sl(structureLock);
        if (trackIndex < 0 || trackIndex >= (int)tracks.size()) return;
        auto& tr = *tracks[(size_t)trackIndex];
        if (clipIndex < 0 || clipIndex >= (int)tr.clips.size()) return;
        tr.sessionClip.store(clipIndex);
        tr.sessionLoop.store(loop);
        tr.sessionPos.store(0.0);
        tr.activeNotes.clear();
        tr.lastBlockStart = std::numeric_limits<int64_t>::min();
        tr.lastNumSamples = 0;
    }

    void AudioEngine::stopSessionTrack(int trackIndex)
    {
        const juce::ScopedLock sl(structureLock);
        if (trackIndex < 0 || trackIndex >= (int)tracks.size()) return;
        auto& tr = *tracks[(size_t)trackIndex];
        tr.sessionClip.store(-2);
        tr.sessionPos.store(0.0);
        tr.activeNotes.clear();
        tr.lastBlockStart = std::numeric_limits<int64_t>::min();
    }

    void AudioEngine::stopAllSessionClips()
    {
        const juce::ScopedLock sl(structureLock);
        for (auto& tr : tracks)
        {
            tr->sessionClip.store(-2);
            tr->sessionPos.store(0.0);
            tr->activeNotes.clear();
            tr->lastBlockStart = std::numeric_limits<int64_t>::min();
        }
        sessionRunning.store(false);
    }

    void AudioEngine::resetSessionToArrangement()
    {
        const juce::ScopedLock sl(structureLock);
        for (auto& tr : tracks)
        {
            tr->sessionClip.store(-1);
            tr->sessionPos.store(0.0);
            tr->activeNotes.clear();
            tr->lastBlockStart = std::numeric_limits<int64_t>::min();
        }
        sessionRunning.store(false);
    }

    int AudioEngine::getSessionClip(int trackIndex) const
    {
        if (trackIndex < 0 || trackIndex >= (int)tracks.size()) return -1;
        return tracks[(size_t)trackIndex]->sessionClip.load();
    }

    bool AudioEngine::getSessionClipLoop(int trackIndex) const
    {
        if (trackIndex < 0 || trackIndex >= (int)tracks.size()) return true;
        return tracks[(size_t)trackIndex]->sessionLoop.load();
    }

    bool AudioEngine::hasAnySessionClip() const
    {
        for (auto& tr : tracks)
            if (tr->sessionClip.load() >= 0) return true;
        return false;
    }

    void AudioEngine::setBpm(double newBpm)
    {
        const double beat = getPositionBeats();
        const double sr = juce::jmax(8000, sampleRate.load());
        newBpm = juce::jlimit(30.0, 300.0, newBpm);
        bpm.store(newBpm);
        positionSamples.store(beat * sr * 60.0 / newBpm);
        loopStartSample.store((int)(loopStartBeats.load() * sr * 60.0 / newBpm));
        loopEndSample.store((int)(loopEndBeats.load() * sr * 60.0 / newBpm));
        seekReset.store(true);
    }

    void AudioEngine::handleIncomingMidiMessage(const juce::MidiMessage& message)
    {
        midiCollector.addMessageToQueue(message);
        juce::String text;
        if (message.isNoteOn()) text = "Note On  " + juce::MidiMessage::getMidiNoteName(message.getNoteNumber(), true, true, 4) + " 力度 " + juce::String(message.getVelocity());
        else if (message.isNoteOff()) text = "Note Off " + juce::MidiMessage::getMidiNoteName(message.getNoteNumber(), true, true, 4);
        else if (message.isController()) text = "CC " + juce::String(message.getControllerNumber()) + " = " + juce::String(message.getControllerValue());
        else if (message.isPitchWheel()) text = "Pitch Wheel " + juce::String(message.getPitchWheelValue());
        else if (message.isAftertouch()) text = "Aftertouch " + juce::String(message.getAfterTouchValue());
        else return;
        const juce::ScopedLock sl(midiTextLock);
        midiLastText = text;
        midiFlashTicks.fetch_add(1);
    }

    void AudioEngine::previewNote(int pitch, int velocity)
    {
        previewVelocity.store(juce::jlimit(1, 127, velocity));
        previewPitch.store(juce::jlimit(0, 127, pitch));
    }

    juce::String AudioEngine::getLastMidiText() const
    {
        const juce::ScopedLock sl(midiTextLock);
        return midiLastText;
    }

    std::vector<MidiNote> AudioEngine::takeRecordedNotes()
    {
        const juce::ScopedLock sl(recordLock);
        std::vector<MidiNote> out = recordedNotes;
        recordedNotes.clear();
        return out;
    }
    void AudioEngine::clearRecordedNotes()
    {
        const juce::ScopedLock sl(recordLock);
        recordedNotes.clear();
        openRecordingNotes.clear();
    }

    void AudioEngine::setBuiltinParam(const juce::String& trackId, int slotIndex, int paramIndex, double value, bool isInstrument)
    {
        for (auto& tr : tracks)
        {
            if (tr->id != trackId) continue;
            FxNode* node = nullptr;
            if (isInstrument) node = tr->instrument.get();
            else if (slotIndex >= 0 && slotIndex < (int)tr->inserts.size()) node = tr->inserts[(size_t)slotIndex].get();
            if (node && node->builtin) node->builtin->setParam(paramIndex, value);
            return;
        }
    }
    void AudioEngine::setMasterBuiltinParam(int slotIndex, int paramIndex, double value)
    {
        if (slotIndex >= 0 && slotIndex < (int)masterFx.size() && masterFx[(size_t)slotIndex]->builtin)
            masterFx[(size_t)slotIndex]->builtin->setParam(paramIndex, value);
    }
    void AudioEngine::setFxBypass(const juce::String& trackId, int slotIndex, bool bypass, bool isInstrument)
    {
        for (auto& tr : tracks)
        {
            if (tr->id != trackId) continue;
            FxNode* node = nullptr;
            if (isInstrument) node = tr->instrument.get();
            else if (slotIndex >= 0 && slotIndex < (int)tr->inserts.size()) node = tr->inserts[(size_t)slotIndex].get();
            if (node) { node->bypass.store(bypass); node->slot.bypass = bypass; }
            return;
        }
    }

    juce::AudioPluginInstance* AudioEngine::getFxPlugin(const juce::String& trackId, int slotIndex, bool isInstrument)
    {
        if (trackId == "master")
        {
            if (slotIndex >= 0 && slotIndex < (int)masterFx.size() && masterFx[(size_t)slotIndex]->plugin)
                return masterFx[(size_t)slotIndex]->plugin.get();
            return nullptr;
        }
        for (auto& tr : tracks)
        {
            if (tr->id != trackId) continue;
            if (isInstrument) return tr->instrument ? tr->instrument->plugin.get() : nullptr;
            if (slotIndex >= 0 && slotIndex < (int)tr->inserts.size()) return tr->inserts[(size_t)slotIndex]->plugin.get();
        }
        return nullptr;
    }

    void AudioEngine::capturePluginStates(Project& p)
    {
        const juce::ScopedLock sl(structureLock);
        auto capture = [](std::unique_ptr<FxNode>& node, EffectSlot& slot) {
            if (node && node->plugin)
            {
                juce::MemoryBlock mb;
                node->plugin->getStateInformation(mb);
                slot.state = mb;
            }
        };
        for (int i = 0; i < (int)p.tracks.size() && i < (int)tracks.size(); ++i)
        {
            auto& pt = p.tracks[(size_t)i];
            auto& tr = *tracks[(size_t)i];
            if (tr.id != pt.id) continue;
            for (int k = 0; k < (int)pt.inserts.size() && k < (int)tr.inserts.size(); ++k)
                if (pt.inserts[(size_t)k].id == tr.inserts[(size_t)k]->slot.id) capture(tr.inserts[(size_t)k], pt.inserts[(size_t)k]);
            if (!pt.instruments.empty() && tr.instrument && pt.instruments[0].id == tr.instrument->slot.id)
                capture(tr.instrument, pt.instruments[0]);
        }
        for (int k = 0; k < (int)p.masterFx.size() && k < (int)masterFx.size(); ++k)
            if (p.masterFx[(size_t)k].id == masterFx[(size_t)k]->slot.id) capture(masterFx[(size_t)k], p.masterFx[(size_t)k]);
    }

    EngineTelemetry AudioEngine::getTelemetry() const
    {
        EngineTelemetry t;
        t.playing = playing.load();
        t.recording = recording.load();
        t.positionBeats = getPositionBeats();
        t.sampleRate = sampleRate.load();
        t.blockSize = blockSize.load();
        t.cpuPercent = cpuUsage.load();
        t.masterPeakDb = masterMeterPeak.load();
        t.masterLevelDb = masterMeterLevel.load();
        t.clipping = masterClipping.load();
        t.midiNoteText = getLastMidiText();
        for (auto& tr : tracks)
        {
            TrackTelemetry tt;
            tt.id = tr->id; tt.name = tr->name; tt.role = tr->role;
            tt.levelDb = tr->meterLevelDb.load();
            tt.peakDb = tr->meterPeakDb.load();
            tt.bands[0] = tr->meterBands[0].load();
            tt.bands[1] = tr->meterBands[1].load();
            tt.bands[2] = tr->meterBands[2].load();
            tt.centroidHz = tr->meterCentroid.load();
            tt.aiTrimDb = tr->trimDb.load();
            tt.muted = tr->muted.load();
            tt.solo = tr->solo.load();
            tt.aiLocked = tr->aiLocked.load();
            tt.active = tr->meterActive.load();
            t.tracks.push_back(tt);
        }
        return t;
    }

    void AudioEngine::processFxNode(FxNode& node, juce::AudioBuffer<float>& buf, juce::MidiBuffer* midi)
    {
        if (node.bypass.load()) return;
        if (node.builtin != nullptr)
        {
            node.builtin->process(buf);
        }
        else if (node.plugin != nullptr)
        {
            // JUCE 插件 processBlock 需要 buffer 通道数匹配插件总线布局，且变长块走子块处理时可兼容
            const int n = buf.getNumSamples();
            if (n <= 0) return;
            juce::AudioBuffer<float> view(buf.getArrayOfWritePointers(), buf.getNumChannels(), n);
            juce::MidiBuffer dummyMidi;
            node.plugin->processBlock(view, midi != nullptr ? *midi : dummyMidi);
        }
    }

    void AudioEngine::processTrackFx(TrackRender& tr, juce::AudioBuffer<float>& buf, juce::MidiBuffer* midi)
    {
        if (tr.instrument) processFxNode(*tr.instrument, buf, midi);
        for (auto& node : tr.inserts) processFxNode(*node, buf, nullptr);
    }

    void AudioEngine::computeMeters(TrackRender& tr, const juce::AudioBuffer<float>& buf, int n)
    {
        if (n <= 0) return;
        const double sr = juce::jmax(8000, sampleRate.load());
        const float aLow = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * 150.0f / (float)sr);
        const float aHigh = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * 4500.0f / (float)sr);
        double sumL = 0.0, sumR = 0.0;
        float peak = 0.0f;
        double bandL = 0.0, bandM = 0.0, bandH = 0.0;
        const float* L = buf.getReadPointer(0);
        const float* R = buf.getNumChannels() > 1 ? buf.getReadPointer(1) : L;
        for (int i = 0; i < n; ++i)
        {
            const float l = L[i], r = R[i];
            sumL += l * l; sumR += r * r;
            peak = juce::jmax(peak, juce::jmax(std::abs(l), std::abs(r)));
            for (int ch = 0; ch < 2; ++ch)
            {
                const float x = ch == 0 ? l : r;
                tr.lpLow[ch] += aLow * (x - tr.lpLow[ch]);
                tr.lpHigh[ch] += aHigh * (x - tr.lpHigh[ch]);
                const float lo = tr.lpLow[ch];
                const float hi = x - tr.lpHigh[ch];
                const float mid = x - lo - hi;
                bandL += lo * lo; bandM += mid * mid; bandH += hi * hi;
            }
        }
        const double rms = std::sqrt((sumL + sumR) / (2.0 * n));
        tr.rmsSmoothed = tr.rmsSmoothed * 0.72 + rms * 0.28;
        tr.peakSmoothed = (decltype(tr.peakSmoothed)) juce::jmax((double) peak, (double) tr.peakSmoothed * 0.94);
        const double lvlDb = gainToDb(tr.rmsSmoothed);
        const double pkDb = gainToDb(tr.peakSmoothed);
        tr.meterLevelDb.store((float)lvlDb);
        tr.meterPeakDb.store((float)pkDb);
        const double total = juce::jmax(1e-12, bandL + bandM + bandH);
        const float b0 = (float)(bandL / total), b1 = (float)(bandM / total), b2 = (float)(bandH / total);
        tr.bandSmoothed[0] = tr.bandSmoothed[0] * 0.75f + b0 * 0.25f;
        tr.bandSmoothed[1] = tr.bandSmoothed[1] * 0.75f + b1 * 0.25f;
        tr.bandSmoothed[2] = tr.bandSmoothed[2] * 0.75f + b2 * 0.25f;
        const double centroid = 120.0 * tr.bandSmoothed[0] + 1300.0 * tr.bandSmoothed[1] + 6500.0 * tr.bandSmoothed[2];
        tr.centroidSmoothed = tr.centroidSmoothed * 0.75 + centroid * 0.25;
        tr.meterBands[0].store(tr.bandSmoothed[0]);
        tr.meterBands[1].store(tr.bandSmoothed[1]);
        tr.meterBands[2].store(tr.bandSmoothed[2]);
        tr.meterCentroid.store((float)tr.centroidSmoothed);
        tr.meterActive.store(lvlDb > -55.0);
    }

    void AudioEngine::renderLiveVoices(int numSamples, juce::AudioBuffer<float>& out)
    {
        const double sr = juce::jmax(8000, sampleRate.load());
        for (auto& vc : voices)
        {
            if (!vc.active) continue;
            for (int i = 0; i < numSamples; ++i)
            {
                const float env = vc.adsr.getNextSample();
                if (!vc.adsr.isActive())
                {
                    // 继续走完当前样本后停用
                }
                const double phaseInc = kTwoPi * midiToHz((float)vc.pitch) / sr;
                vc.phase += phaseInc;
                const float saw = synthWave(2, vc.phase) * 0.35f + synthWave(0, vc.phase) * 0.65f;
                const float s = saw * env * vc.velocity * 0.35f;
                out.getWritePointer(0)[i] += s;
                out.getWritePointer(1)[i] += s;
                if (!vc.adsr.isActive()) { vc.active = false; break; }
            }
        }
    }

    void AudioEngine::renderMixBlock(int numSamples, int64_t blockStartSample, float* const* outputs, int numOutputs, bool captureMaster, const juce::MidiBuffer& incomingMidi)
    {
        const int sr = juce::jmax(8000, sampleRate.load());
        const double spb = 60.0 / bpm.load();
        const double unit = (double)sr * spb;
        const int n = juce::jmin(numSamples, maxBufferSamples);
        if (n <= 0) return;
        const bool isOffline = offlineMode.load();
        // 关键：停止/暂停时绝不能按静止的 positionSamples 反复渲染同一段片段，
        // 否则每个音频回调都会输出同一截 5ms 残片，听起来就是持续的嗡嗡噪声。
        const bool timelineActive = isOffline || playing.load();
        const int soloIdx = isOffline ? offlineSoloTrack.load() : -1;
        const bool useMaster = !isOffline || offlineApplyMaster.load();

        masterBuf.clear(0, n);
        auxABuf.clear(0, n);
        auxBBuf.clear(0, n);
        liveBuf.clear(0, n);

        if (seekReset.exchange(false))
        {
            for (auto& tr : tracks)
            {
                tr->lastBlockStart = std::numeric_limits<int64_t>::min();
                tr->lastNumSamples = 0;
                tr->activeNotes.clear();
                if (tr->instrument && tr->instrument->plugin)
                {
                    juce::MidiBuffer off;
                    off.addEvent(juce::MidiMessage::allNotesOff(1), 0);
                    juce::AudioBuffer<float> dummy(2, n); dummy.clear();
                    tr->instrument->plugin->processBlock(dummy, off);
                }
            }
            openRecordingNotes.clear();
        }

        // 钢琴卷帘/键盘试听音符：由音频线程安全地分配一个内置合成器声部
        if (const int pp = previewPitch.exchange(-1); pp >= 0)
        {
            if (previewVoiceIdx >= 0 && previewVoiceIdx < (int)voices.size() && voices[(size_t)previewVoiceIdx].active)
                voices[(size_t)previewVoiceIdx].adsr.noteOff();
            Voice* chosen = nullptr;
            for (auto& vc : voices) if (!vc.active) { chosen = &vc; break; }
            if (chosen == nullptr) chosen = &voices[0];
            chosen->active = true;
            chosen->pitch = pp;
            chosen->phase = 0.0;
            chosen->velocity = (float)previewVelocity.load() / 127.0f;
            chosen->adsr.setSampleRate((double)sr);
            chosen->adsr.setParameters(chosen->adsrParams);
            chosen->adsr.noteOn();
            previewVoiceIdx = (int)(chosen - voices.data());
            previewFramesLeft = (int)(sr * 0.22);
        }
        if (previewFramesLeft > 0)
        {
            previewFramesLeft -= n;
            if (previewFramesLeft <= 0 && previewVoiceIdx >= 0 && previewVoiceIdx < (int)voices.size())
            {
                voices[(size_t)previewVoiceIdx].adsr.noteOff();
                previewVoiceIdx = -1;
            }
        }

        // 处理输入 MIDI（Live Synth + 录制）
        if (!incomingMidi.isEmpty())
        {
            for (const auto meta : incomingMidi)
            {
                const auto msg = meta.getMessage();
                const double beat = (blockStartSample + meta.samplePosition) * bpm.load() / (60.0 * sr);
                if (msg.isNoteOn())
                {
                    const int pitch = msg.getNoteNumber();
                    const float vel = msg.getFloatVelocity();
                    Voice* chosen = nullptr;
                    for (auto& vc : voices) if (!vc.active) { chosen = &vc; break; }
                    if (chosen == nullptr) chosen = &voices[0];
                    chosen->active = true; chosen->pitch = pitch; chosen->phase = 0.0; chosen->velocity = vel;
                    chosen->adsr.setSampleRate((double)sr);
                    chosen->adsr.setParameters(chosen->adsrParams);
                    chosen->adsr.noteOn();
                    if (recording.load() && playing.load())
                        openRecordingNotes[pitch] = { beat, msg.getVelocity() };
                }
                else if (msg.isNoteOff())
                {
                    const int pitch = msg.getNoteNumber();
                    for (auto& vc : voices) if (vc.active && vc.pitch == pitch) vc.adsr.noteOff();
                    auto it = openRecordingNotes.find(pitch);
                    if (it != openRecordingNotes.end())
                    {
                        MidiNote mn;
                        mn.pitch = pitch;
                        mn.startBeats = it->second.first;
                        mn.durationBeats = juce::jmax(0.1, beat - mn.startBeats);
                        mn.velocity = it->second.second;
                        const juce::ScopedLock sl(recordLock);
                        recordedNotes.push_back(mn);
                        openRecordingNotes.erase(it);
                    }
                }
                else if (msg.isAllNotesOff())
                {
                    for (auto& vc : voices) if (vc.active) vc.adsr.noteOff();
                }
            }
        }
        renderLiveVoices(n, liveBuf);

        const bool anySoloNow = anySolo.load();
        const bool ignoreMuteForOffline = isOffline && offlineIncludeMuted.load();
        int armedLiveTrack = -1;
        for (int ti = 0; ti < (int)tracks.size(); ++ti)
        {
            auto& tr = *tracks[(size_t)ti];
            if (tr.armed.load() && tr.kind == "midi" && !tr.muted.load()) { armedLiveTrack = ti; break; }
        }

        const bool allOffline = isOffline;
        bool anySession = false;
        for (auto& tr : tracks) if (tr->sessionClip.load() >= 0) { anySession = true; break; }
        sessionRunning.store(anySession);
        for (int ti = 0; ti < (int)tracks.size(); ++ti)
        {
            auto& tr = *tracks[(size_t)ti];
            if (isOffline)
            {
                if (soloIdx >= 0 && ti != soloIdx) continue;
                if (soloIdx < 0 && offlineApplyMaster.load() == false) { /* 由调用者控制 */ }
            }
            else
            {
                if (tr.muted.load()) continue;
                if (anySoloNow && !tr.solo.load()) continue;
            }
            if (isOffline && !ignoreMuteForOffline && soloIdx < 0)
            {
                if (tr.muted.load()) continue;
                if (anySoloNow && !tr.solo.load()) continue;
            }
            tr.scratch.clear(0, n);
            const int64_t blockEnd = blockStartSample + n;

            const int sclip = tr.sessionClip.load();
            if (sclip != -1)
            {
                // 该轨处于 Session 模式：独立播放/循环所选片段，不跟随编排时间线
                if (sclip >= 0 && sclip < (int)tr.clips.size())
                {
                    auto& c = tr.clips[(size_t)sclip];
                    const int len = c.lengthSamples;
                    if (len > 0)
                    {
                        double posD = tr.sessionPos.load();
                        if (!std::isfinite(posD) || posD < 0.0 || posD >= (double)len) posD = 0.0;
                        const bool loopClip = tr.sessionLoop.load();
                        if (c.buffer != nullptr)
                        {
                            int remaining = n;
                            int dstStart = 0;
                            const int fadeInSamples = (int)(c.fadeInSec * sr);
                            const int fadeOutSamples = (int)(c.fadeOutSec * sr);
                            const float g = (float)c.gain;
                            while (remaining > 0)
                            {
                                int local = (int)std::floor(posD);
                                if (local < 0 || local >= len) { posD = 0.0; local = 0; }
                                int chunk = juce::jmin(remaining, len - local);
                                for (int ch = 0; ch < 2; ++ch)
                                {
                                    const int srcCh = juce::jmin(ch, c.buffer->getNumChannels() - 1);
                                    const float* src = c.buffer->getReadPointer(srcCh);
                                    float* dst = tr.scratch.getWritePointer(ch);
                                    for (int i = 0; i < chunk; ++i)
                                    {
                                        const int l = local + i;
                                        const int srcIdx = c.reversed ? (c.offsetSamples + (len - 1 - l)) : (c.offsetSamples + l);
                                        if (srcIdx < 0 || srcIdx >= c.buffer->getNumSamples()) continue;
                                        float gain = g;
                                        if (fadeInSamples > 0 && l < fadeInSamples) gain *= (float)l / (float)fadeInSamples;
                                        if (fadeOutSamples > 0 && (len - l) < fadeOutSamples) gain *= (float)(len - l) / (float)fadeOutSamples;
                                        dst[dstStart + i] += src[srcIdx] * gain;
                                    }
                                }
                                dstStart += chunk; remaining -= chunk;
                                posD += (double)chunk;
                                if (posD >= (double)len)
                                {
                                    if (loopClip) posD = 0.0; else break;
                                }
                            }
                        }
                        else if (tr.hasVstInstrument && tr.instrument && tr.instrument->plugin && !tr.instrument->bypass.load() && c.isMidi)
                        {
                            juce::MidiBuffer midi;
                            const int64_t clipStartSample = (int64_t)std::llround(c.startBeats * unit);
                            const int startFrame = (int)std::floor(posD);
                            auto localRange = [&](int rangeStart, int rangeLen, int dstOffset)
                            {
                                const int rangeEnd = rangeStart + rangeLen;
                                for (auto& ev : c.midiEvents)
                                {
                                    const int onL = (int)(ev.onSample - clipStartSample);
                                    const int offL = (int)(ev.offSample - clipStartSample);
                                    if (onL < rangeStart && offL > rangeStart && tr.activeNotes.find(ev.pitch) == tr.activeNotes.end())
                                    {
                                        midi.addEvent(juce::MidiMessage::noteOn(1, ev.pitch, (juce::uint8)ev.velocity), dstOffset);
                                        tr.activeNotes.insert(ev.pitch);
                                    }
                                    if (onL >= rangeStart && onL < rangeEnd)
                                    {
                                        midi.addEvent(juce::MidiMessage::noteOn(1, ev.pitch, (juce::uint8)ev.velocity), dstOffset + (onL - rangeStart));
                                        tr.activeNotes.insert(ev.pitch);
                                    }
                                    if (offL >= rangeStart && offL < rangeEnd)
                                    {
                                        midi.addEvent(juce::MidiMessage::noteOff(1, ev.pitch), dstOffset + (offL - rangeStart));
                                        tr.activeNotes.erase(ev.pitch);
                                    }
                                }
                            };
                            int firstLen = juce::jmin(n, juce::jmax(0, len - startFrame));
                            localRange(startFrame, firstLen, 0);
                            if (firstLen < n)
                            {
                                midi.addEvent(juce::MidiMessage::allNotesOff(1), firstLen);
                                tr.activeNotes.clear();
                                if (loopClip)
                                {
                                    int secondLen = n - firstLen;
                                    localRange(0, secondLen, firstLen);
                                }
                            }
                            processFxNode(*tr.instrument, tr.scratch, &midi);
                            posD += (double)n;
                            if (posD >= (double)len)
                            {
                                if (loopClip) posD = std::fmod(posD, (double)len); else posD = (double)len - 1.0;
                            }
                        }
                        tr.sessionPos.store(posD);
                    }
                }
                else
                {
                    tr.lastBlockStart = std::numeric_limits<int64_t>::min();
                    tr.lastNumSamples = 0;
                    tr.activeNotes.clear();
                }
                tr.lastBlockStart = blockStartSample;
                tr.lastNumSamples = n;
            }
            else if (timelineActive)
            {
            for (auto& c : tr.clips)
            {
                const int64_t clipStart = (int64_t)std::llround(c.startBeats * unit);
                const int64_t clipEnd = clipStart + (int64_t)c.lengthSamples;
                if (blockEnd <= clipStart || blockStartSample >= clipEnd) continue;

                if (tr.hasVstInstrument && c.isMidi)
                {
                    // 构建本块的 MIDI 事件
                }
                else if (c.buffer != nullptr)
                {
                    const int64_t from = juce::jmax(blockStartSample, clipStart);
                    const int64_t to = juce::jmin(blockEnd, clipEnd);
                    const int count = (int)(to - from);
                    if (count <= 0) continue;
                    const int dstStart = (int)(from - blockStartSample);
                    const int fadeInSamples = (int)(c.fadeInSec * sr);
                    const int fadeOutSamples = (int)(c.fadeOutSec * sr);
                    const float g = (float)c.gain;
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        const int srcCh = juce::jmin(ch, c.buffer->getNumChannels() - 1);
                        const float* src = c.buffer->getReadPointer(srcCh);
                        float* dst = tr.scratch.getWritePointer(ch);
                        for (int i = 0; i < count; ++i)
                        {
                            const int local = (int)(from - clipStart) + i;
                            int srcIdx = 0;
                            if (c.warp && c.warpMap.size() >= 2)
                            {
                                const double outLocal = c.reversed ? (double)(c.lengthSamples - 1 - local) : (double)local;
                                const double beat = c.warpStartBeat + (outLocal / sr) * c.warpBeatsPerSec;
                                const auto& wm = c.warpMap;
                                const int lastI = (int)wm.size() - 1;
                                int k = 0;
                                while (k < lastI - 1 && beat >= wm[(size_t)k + 1].first) ++k;
                                double b0 = wm[(size_t)k].first, s0 = (double)wm[(size_t)k].second;
                                double b1 = wm[(size_t)k + 1].first, s1 = (double)wm[(size_t)k + 1].second;
                                double srcPos = s0;
                                if (b1 > b0 + 1.0e-9)
                                {
                                    const double ratio = (s1 - s0) / (b1 - b0);
                                    srcPos = s0 + (beat - b0) * ratio;
                                }
                                srcIdx = (int)std::llround(srcPos);
                            }
                            else
                            {
                                // 倒放时在片段内部反向取样，偏移/时长/淡入淡出仍按正向时间轴计算
                                srcIdx = c.reversed
                                    ? c.offsetSamples + (c.lengthSamples - 1 - local)
                                    : c.offsetSamples + local;
                            }
                            if (srcIdx < 0 || srcIdx >= c.buffer->getNumSamples()) continue;
                            float gain = g;
                            if (fadeInSamples > 0 && local < fadeInSamples) gain *= (float)local / (float)fadeInSamples;
                            if (fadeOutSamples > 0 && (c.lengthSamples - local) < fadeOutSamples) gain *= (float)(c.lengthSamples - local) / (float)fadeOutSamples;
                            dst[dstStart + i] += src[srcIdx] * gain;
                        }
                    }
                }
            }

            // VSTi MIDI 片段事件 + 插件处理
            if (tr.hasVstInstrument && tr.instrument && tr.instrument->plugin && !tr.instrument->bypass.load())
            {
                const bool continuous = (tr.lastBlockStart != std::numeric_limits<int64_t>::min()) && (tr.lastBlockStart + tr.lastNumSamples == blockStartSample);
                juce::MidiBuffer midi;
                if (!continuous)
                {
                    midi.addEvent(juce::MidiMessage::allNotesOff(1), 0);
                    tr.activeNotes.clear();
                }
                for (auto& c : tr.clips)
                {
                    if (!c.isMidi || c.midiEvents.empty()) continue;
                    for (auto& ev : c.midiEvents)
                    {
                        const int64_t onRel = (int64_t)ev.onSample - blockStartSample;
                        const int64_t offRel = (int64_t)ev.offSample - blockStartSample;
                        if (!continuous && ev.onSample < blockStartSample && ev.offSample > blockStartSample)
                        {
                            midi.addEvent(juce::MidiMessage::noteOn(1, ev.pitch, (juce::uint8)ev.velocity), 0);
                            tr.activeNotes.insert(ev.pitch);
                        }
                        if (onRel >= 0 && onRel < n)
                        {
                            if (tr.activeNotes.find(ev.pitch) == tr.activeNotes.end())
                            {
                                midi.addEvent(juce::MidiMessage::noteOn(1, ev.pitch, (juce::uint8)ev.velocity), (int)onRel);
                                tr.activeNotes.insert(ev.pitch);
                            }
                        }
                        if (offRel >= 0 && offRel < n)
                        {
                            midi.addEvent(juce::MidiMessage::noteOff(1, ev.pitch), (int)offRel);
                            tr.activeNotes.erase(ev.pitch);
                        }
                    }
                }
                // 先送入 MIDI，再处理插件（音频也由插件产生）
                processFxNode(*tr.instrument, tr.scratch, &midi);
            }
            tr.lastBlockStart = blockStartSample;
            tr.lastNumSamples = n;
            }
            else
            {
                // 停止/空闲状态：时间线静音，只对之前正在发声的 VSTi 发送 allNotesOff 并复位连续性
                if (tr.lastBlockStart != std::numeric_limits<int64_t>::min())
                {
                    if (tr.hasVstInstrument && tr.instrument && tr.instrument->plugin && !tr.instrument->bypass.load())
                    {
                        juce::MidiBuffer off;
                        off.addEvent(juce::MidiMessage::allNotesOff(1), 0);
                        juce::AudioBuffer<float> dummy(2, n); dummy.clear();
                        tr.instrument->plugin->processBlock(dummy, off);
                    }
                    tr.lastBlockStart = std::numeric_limits<int64_t>::min();
                    tr.lastNumSamples = 0;
                    tr.activeNotes.clear();
                }
            }

            if (ti == armedLiveTrack)
            {
                for (int ch = 0; ch < 2; ++ch)
                    tr.scratch.addFrom(ch, 0, liveBuf, ch, 0, n);
            }
            else if (armedLiveTrack < 0)
            {
                for (int ch = 0; ch < 2; ++ch)
                    masterBuf.addFrom(ch, 0, liveBuf, ch, 0, n, 0.8f);
            }

            // 插入效果器（VSTi 已处理过 instrument，跳过它的再次处理）；时间线停止时不跑效果器，避免空闲噪声
            if (timelineActive)
                for (auto& node : tr.inserts) processFxNode(*node, tr.scratch, nullptr);

            // 推子、声像、AI 偏移
            const double gain = (double)tr.volume.load() * dbToGain((double)tr.trimDb.load());
            const double pan = (double)tr.pan.load();
            const float targetL = (float)(gain * std::cos((pan + 1.0) * 0.25 * juce::MathConstants<double>::pi));
            const float targetR = (float)(gain * std::sin((pan + 1.0) * 0.25 * juce::MathConstants<double>::pi));
            tr.smoothGainL += 0.05f * (targetL - tr.smoothGainL);
            tr.smoothGainR += 0.05f * (targetR - tr.smoothGainR);
            for (int i = 0; i < n; ++i)
            {
                tr.scratch.getWritePointer(0)[i] *= tr.smoothGainL;
                tr.scratch.getWritePointer(1)[i] *= tr.smoothGainR;
            }
            computeMeters(tr, tr.scratch, n);

            const float sendA = tr.sendA.load(), sendB = tr.sendB.load();
            const bool soloExport = isOffline && soloIdx >= 0;
            if (!soloExport)
            {
                if (sendA > 0.001f) for (int ch = 0; ch < 2; ++ch) auxABuf.addFrom(ch, 0, tr.scratch, ch, 0, n, sendA);
                if (sendB > 0.001f) for (int ch = 0; ch < 2; ++ch) auxBBuf.addFrom(ch, 0, tr.scratch, ch, 0, n, sendB);
            }
            for (int ch = 0; ch < 2; ++ch)
                masterBuf.addFrom(ch, 0, tr.scratch, ch, 0, n);
        }

        if (useMaster && !(isOffline && soloIdx >= 0))
        {
            const float target = (float)dbToGain((double)masterTrimDb.load()) * masterVolume.load();
            masterSmoothL += 0.05f * (target - masterSmoothL);
            masterSmoothR += 0.05f * (target - masterSmoothR);

            // 完全无信号时跳过总线效果器，既省 CPU，也彻底杜绝空闲时插件自噪被送进输出
            if (masterBuf.getMagnitude(0, 0, n) > 1e-6f)
            {
                // 两条辅助总线：A = Reverb Return，B = Delay Return
                if (masterAuxReverb && (auxABuf.getMagnitude(0, 0, n) + auxABuf.getMagnitude(1, 0, n)) > 1e-5f)
                {
                    juce::AudioBuffer<float> view(auxABuf.getArrayOfWritePointers(), 2, n);
                    masterAuxReverb->process(view);
                    for (int ch = 0; ch < 2; ++ch) masterBuf.addFrom(ch, 0, auxABuf, ch, 0, n, 0.9f);
                }
                if (masterAuxDelay && (auxBBuf.getMagnitude(0, 0, n) + auxBBuf.getMagnitude(1, 0, n)) > 1e-5f)
                {
                    juce::AudioBuffer<float> view(auxBBuf.getArrayOfWritePointers(), 2, n);
                    masterAuxDelay->process(view);
                    for (int ch = 0; ch < 2; ++ch) masterBuf.addFrom(ch, 0, auxBBuf, ch, 0, n, 0.9f);
                }
                for (auto& node : masterFx) processFxNode(*node, masterBuf, nullptr);

                for (int i = 0; i < n; ++i)
                {
                    masterBuf.getWritePointer(0)[i] *= masterSmoothL;
                    masterBuf.getWritePointer(1)[i] *= masterSmoothR;
                }
                // 主电平与削波保护
                float pk = 0.0f;
                double sum = 0.0;
                for (int ch = 0; ch < 2; ++ch)
                {
                    const float* d = masterBuf.getReadPointer(ch);
                    for (int i = 0; i < n; ++i) { pk = juce::jmax(pk, std::abs(d[i])); sum += d[i] * d[i]; }
                }
                masterPeakSmoothed = juce::jmax((double)pk, masterPeakSmoothed * 0.94);
                masterRmsSmoothed = masterRmsSmoothed * 0.7 + std::sqrt(sum / (2.0 * n)) * 0.3;
                masterMeterPeak.store((float)gainToDb(masterPeakSmoothed));
                masterMeterLevel.store((float)gainToDb(masterRmsSmoothed));
                masterClipping.store(pk >= 0.999f);
            }
            else
            {
                masterBuf.clear(0, n);
                masterPeakSmoothed = 0.0;
                masterRmsSmoothed = 0.0;
                masterMeterPeak.store(-120.0f);
                masterMeterLevel.store(-120.0f);
                masterClipping.store(false);
            }
        }

        // 输出
        if (outputs != nullptr)
        {
            for (int ch = 0; ch < numOutputs; ++ch)
            {
                float* out = outputs[ch];
                if (out == nullptr) continue;
                const int srcCh = juce::jmin(ch, 1);
                if (ch < 2)
                {
                    const float* src = masterBuf.getReadPointer(srcCh);
                    std::memcpy(out, src, sizeof(float) * (size_t)n);
                }
                else
                    std::fill(out, out + n, 0.0f);
            }
        }
    }

    float AudioEngine::renderStoppedProbe(int numSamples)
    {
        if (numSamples <= 0) return 0.0f;
        const juce::ScopedLock sl(structureLock);
        const bool wasPlaying = playing.load();
        playing.store(false);
        juce::AudioBuffer<float> out(2, numSamples);
        float* ptrs[2] = { out.getWritePointer(0), out.getWritePointer(1) };
        const int64_t startSample = (int64_t)std::llround(positionSamples.load());
        juce::MidiBuffer empty;
        float peak = 0.0f;
        // 连续渲染两次：第一次走 seekReset，第二次才对应平时静止时每个回调的稳态路径
        for (int pass = 0; pass < 2; ++pass)
        {
            out.clear();
            renderMixBlock(numSamples, startSample, ptrs, 2, true, empty);
            peak = juce::jmax(peak, out.getMagnitude(0, numSamples));
        }
        playing.store(wasPlaying);
        return peak;
    }

    void AudioEngine::audioDeviceIOCallbackWithContext(const float* const* inputChannelData, int numInputChannels,
                                                      float* const* outputChannelData, int numOutputChannels,
                                                      int numSamples, const juce::AudioIODeviceCallbackContext& context)
    {
        juce::ignoreUnused(inputChannelData, numInputChannels, context);
        if (outputChannelData == nullptr) return;
        for (int ch = 0; ch < numOutputChannels; ++ch)
            if (outputChannelData[ch] != nullptr) std::fill(outputChannelData[ch], outputChannelData[ch] + numSamples, 0.0f);
        if (offlineMode.load() || numSamples <= 0) return;

        const auto startTicks = juce::Time::getHighResolutionTicks();
        const juce::ScopedTryLock stl(structureLock);
        if (!stl.isLocked()) return;
        if (numSamples > maxBufferSamples)
        {
            // 防止缓冲溢出：分块渲染到主缓冲（简化：直接截断保护）
            return;
        }
        juce::MidiBuffer incomingMidi;
        midiCollector.removeNextBlockOfMessages(incomingMidi, numSamples);
        const int64_t startSample = (int64_t)std::llround(positionSamples.load());
        renderMixBlock(numSamples, startSample, outputChannelData, numOutputChannels, true, incomingMidi);

        if (playing.load())
        {
            double newPos = (double)(startSample + numSamples);
            const double loopS = (double)loopStartSample.load(), loopE = (double)loopEndSample.load();
            if (loopEnabled.load() && loopE > loopS + 1.0)
            {
                if (newPos >= loopE)
                {
                    const double len = loopE - loopS;
                    newPos = loopS + std::fmod(newPos - loopS, len);
                    seekReset.store(true);
                }
            }
            else if (!sessionRunning.load() && newPos >= sequenceEndSamples + sampleRate.load() * 2.0)
            {
                newPos = 0.0;
                playing.store(false);
                seekReset.store(true);
            }
            positionSamples.store(newPos);
        }
        const double elapsedMs = juce::Time::highResolutionTicksToSeconds(juce::Time::getHighResolutionTicks() - startTicks) * 1000.0;
        const double blockMs = 1000.0 * numSamples / juce::jmax(8000, sampleRate.load());
        cpuUsage.store(juce::jlimit(0.0, 100.0, cpuUsage.load() * 0.9 + (elapsedMs / juce::jmax(0.1, blockMs)) * 100.0 * 0.1));
    }

    void AudioEngine::audioDeviceAboutToStart(juce::AudioIODevice* device)
    {
        if (device == nullptr) return;
        sampleRate.store((int)device->getCurrentSampleRate());
        blockSize.store(device->getCurrentBufferSizeSamples());
        midiCollector.reset(device->getCurrentSampleRate());
        const int sr = sampleRate.load();
        const int bs = blockSize.load();
        maxBufferSamples = juce::jmax(2048, bs * 2);
        masterBuf.setSize(2, maxBufferSamples, false, false, true);
        auxABuf.setSize(2, maxBufferSamples, false, false, true);
        auxBBuf.setSize(2, maxBufferSamples, false, false, true);
        liveBuf.setSize(2, maxBufferSamples, false, false, true);
        if (masterAuxReverb) masterAuxReverb->prepare(sr, maxBufferSamples);
        if (masterAuxDelay) masterAuxDelay->prepare(sr, maxBufferSamples);
        for (auto& vc : voices) vc.adsr.setSampleRate((double)sr);
        seekReset.store(true);
        juce::MessageManager::callAsync([this]() {
            if (lastProjectCopy.tracks.size() > 0 || lastProjectCopy.assets.size() > 0)
                rebuild(lastProjectCopy);
        });
    }

    void AudioEngine::audioDeviceStopped()
    {
        playing.store(false);
    }

    void AudioEngine::audioDeviceError(const juce::String& errorMessage)
    {
        juce::Logger::writeToLog("Audio device error: " + errorMessage);
    }

    juce::AudioBuffer<float> AudioEngine::renderOffline(double startBeats, double endBeats, bool includeMuted,
                                                        int onlyTrackIndex, bool withMasterFx,
                                                        std::function<void(float)> progress, std::atomic<bool>* cancel)
    {
        const double oldBeat = getPositionBeats();
        const bool wasPlaying = playing.load();
        playing.store(false);
        const juce::ScopedLock sl(structureLock);
        const int sr = juce::jmax(8000, sampleRate.load());
        const double spb = 60.0 / bpm.load();
        startBeats = juce::jmax(0.0, startBeats);
        endBeats = juce::jmax(startBeats + 0.05, endBeats);
        const int64_t startSample = (int64_t)std::llround(startBeats * sr * spb);
        const int totalSamples = juce::jmax(1, (int)std::llround((endBeats - startBeats) * sr * spb));
        juce::AudioBuffer<float> out(2, totalSamples);
        out.clear();

        offlineMode.store(true);
        offlineSoloTrack.store(onlyTrackIndex);
        offlineApplyMaster.store(withMasterFx);
        offlineIncludeMuted.store(includeMuted);
        seekReset.store(true);
        // 重置效果器状态
        for (auto& tr : tracks)
        {
            for (auto& node : tr->inserts) { if (node->builtin) node->builtin->reset(); if (node->plugin) node->plugin->reset(); }
            if (tr->instrument) { if (tr->instrument->builtin) tr->instrument->builtin->reset(); if (tr->instrument->plugin) tr->instrument->plugin->reset(); }
            tr->lastBlockStart = std::numeric_limits<int64_t>::min();
            tr->lastNumSamples = 0;
            tr->activeNotes.clear();
        }
        for (auto& node : masterFx) { if (node->builtin) node->builtin->reset(); if (node->plugin) node->plugin->reset(); }
        masterAuxReverb->reset(); masterAuxDelay->reset();
        masterRmsSmoothed = 0; masterPeakSmoothed = 0;

        juce::MidiBuffer empty;
        int processed = 0;
        while (processed < totalSamples)
        {
            if (cancel && cancel->load()) break;
            const int n = juce::jmin(maxBufferSamples, totalSamples - processed);
            std::vector<float*> ptrs { out.getWritePointer(0) + processed, out.getWritePointer(1) + processed };
            renderMixBlock(n, startSample + processed, ptrs.data(), 2, false, empty);
            processed += n;
            if (progress) progress((float)processed / (float)totalSamples);
        }

        offlineMode.store(false);
        offlineSoloTrack.store(-1);
        offlineIncludeMuted.store(false);
        offlineApplyMaster.store(true);
        seekReset.store(true);
        // 收尾恢复状态
        for (auto& tr : tracks)
        {
            for (auto& node : tr->inserts) { if (node->builtin) node->builtin->reset(); if (node->plugin) node->plugin->reset(); }
            if (tr->instrument) { if (tr->instrument->builtin) tr->instrument->builtin->reset(); if (tr->instrument->plugin) tr->instrument->plugin->reset(); tr->lastBlockStart = std::numeric_limits<int64_t>::min(); }
        }
        masterAuxReverb->reset(); masterAuxDelay->reset();
        positionSamples.store(oldBeat * sr * 60.0 / bpm.load());
        playing.store(wasPlaying && !cancel);
        return out;
    }
}