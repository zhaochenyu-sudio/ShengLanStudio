#include "UI/MainComponent.h"
#include "UI/RemixUi.h"
#include "Neural.h"
#include "AiMixer.h"
#include "Exporter.h"
#include "ProjectStore.h"
#include "AlsImporter.h"
#include "AlsExporter.h"
#include "TimelineUnits.h"
#include "Dsp.h"
#include "AudioEngine.h"
#include "VstHost.h"
#include "VstHost.h"
#include "MidiControl.h"
#include "DjRemix.h"
#include "AudioAnalysis.h"
#include "LocalComposer.h"
#include <thread>
#include <cstdlib>
#ifdef _WIN32
 #include <objbase.h>
#endif

// 插件测试用 PlayHead：部分合成器（如 FabFilter Twin 3）在 processBlock 中会读取走带位置
struct SimpleTestPlayHead : public juce::AudioPlayHead
{
    double ppq = 0.0, bpm = 120.0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p;
        const double seconds = ppq * 60.0 / juce::jmax(20.0, bpm);
        p.setBpm(bpm);
        p.setPpqPosition(ppq);
        p.setPpqPositionOfLastBarStart(0.0);
        p.setTimeInSeconds(seconds);
        p.setTimeInSamples((juce::int64)(seconds * 48000.0));
        p.setBarCount((juce::int64)(ppq / 4.0));
        p.setIsPlaying(true);
        p.setIsLooping(false);
        return p;
    }
};

class ShengLanApplication : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return "声澜 Studio"; }
    const juce::String getApplicationVersion() override { return sl::kAppVersion; }
    bool moreThanOneInstanceAllowed() override { return true; }

    class MainWindow : public juce::DocumentWindow
    {
    public:
        MainWindow()
            : DocumentWindow(juce::String("声澜 Studio ") + sl::kAppVersion + " — 原生 C++/JUCE 音频工作站", sl::ui::bg(), DocumentWindow::allButtons)
        {
            setUsingNativeTitleBar(true);
            setContentOwned(new sl::ui::MainComponent(), true);
            setResizable(true, true);
            setResizeLimits(1180, 720, 3840, 2160);
            centreWithSize(1520, 940);
            setVisible(true);
        }

        void closeButtonPressed() override
        {
            if (auto* m = dynamic_cast<sl::ui::MainComponent*>(getContentComponent()))
                m->shutdown();
            juce::JUCEApplication::getInstance()->systemRequestedQuit();
        }
    };

    // 独立子进程 VST3 扫描：--scan-vst3 <插件路径> <结果 XML 路径>
    // 某些第三方插件（壳插件 / 授权异常插件）在宿主进程内扫描会崩溃，因此每个插件都放到独立子进程，
    // 由父进程读取结果并记录；单个插件崩溃或超时只会被跳过，不会拖垮工程。
    bool runScanChild(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        int flagIdx = args.indexOf("--scan-vst3");
        if (flagIdx < 0 || flagIdx + 2 >= args.size()) return false;
        const juce::String pluginPath = args[flagIdx + 1].unquoted();
        const juce::String resultPath = args[flagIdx + 2].unquoted();

        juce::AudioPluginFormatManager fm;
        juce::addDefaultFormatsToManager(fm);
        juce::AudioPluginFormat* vst3 = nullptr;
        for (int i = 0; i < fm.getNumFormats(); ++i)
            if (fm.getFormat(i)->getName().containsIgnoreCase("VST3")) vst3 = fm.getFormat(i);
        juce::OwnedArray<juce::PluginDescription> results;
        if (vst3 != nullptr)
        {
            try { vst3->findAllTypesForFile(results, pluginPath); }
            catch (...) {}
        }
        juce::KnownPluginList out;
        for (auto* d : results)
            if (d != nullptr) out.addType(*d);
        if (auto xml = out.createXml())
            xml->writeTo(juce::File(resultPath));
        quit();
        return true;
    }

    // 开发期命令行自检：--debug-transcribe <wav> <out.txt> <bpm>
    bool runDebugTranscribe(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        int idx = args.indexOf("--debug-transcribe");
        if (idx < 0 || idx + 3 >= args.size()) return false;
        const juce::File wav(args[idx + 1].unquoted());
        const juce::File out(args[idx + 2].unquoted());
        const double bpm = args[idx + 3].getDoubleValue();
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(wav));
        juce::StringArray lines;
        if (reader == nullptr) { out.replaceWithText("ERR cannot read wav"); quit(); return true; }
        juce::AudioBuffer<float> buf((int)juce::jmax(1, (int)reader->numChannels), (int)reader->lengthInSamples);
        reader->read(&buf, 0, buf.getNumSamples(), 0, true, true);
        const auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        sl::NeuralProcessor neural(exeDir.getChildFile("models"));
        std::vector<sl::MidiNote> notes;
        const bool drumsMode = args.size() > idx + 4 && args[idx + 4].containsIgnoreCase("drums");
        juce::String err;
        bool ok = true;
        if (drumsMode)
        {
            neural.transcribeDrums(buf, (int)reader->sampleRate, bpm > 20 ? bpm : 100.0, notes);
        }
        else
        {
            ok = neural.transcribeBasicPitch(buf, (int)reader->sampleRate, bpm > 20 ? bpm : 100.0, notes,
                                             36, 100, false, nullptr, err);
        }
        lines.add("ok=" + juce::String((int)ok) + " err=" + err + " count=" + juce::String((int)notes.size()));
        for (auto& n : notes)
            lines.add("pitch=" + juce::String(n.pitch) + " start=" + juce::String(n.startBeats, 4)
                      + " dur=" + juce::String(n.durationBeats, 4) + " vel=" + juce::String(n.velocity));
        out.replaceWithText(lines.joinIntoString("\n"));
        quit();
        return true;
    }

    // 开发期命令行自检：--debug-split <wav> <outDir>
    bool runDebugSplit(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        int idx = args.indexOf("--debug-split");
        if (idx < 0 || idx + 2 >= args.size()) return false;
        const juce::File wav(args[idx + 1].unquoted());
        const juce::File outDir(args[idx + 2].unquoted());
        outDir.createDirectory();
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(wav));
        juce::StringArray lines;
        if (reader == nullptr) { lines.add("ERR cannot read wav"); outDir.getChildFile("split_log.txt").replaceWithText(lines.joinIntoString("\n")); quit(); return true; }
        const int sr = (int)reader->sampleRate;
        juce::AudioBuffer<float> buf(2, (int)reader->lengthInSamples);
        buf.clear();
        reader->read(&buf, 0, buf.getNumSamples(), 0, true, true);
        if (reader->numChannels < 2) buf.copyFrom(1, 0, buf, 0, 0, buf.getNumSamples());
        const auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        sl::NeuralProcessor neural(exeDir.getChildFile("models"));
        std::map<juce::String, juce::AudioBuffer<float>> stems;
        juce::String err;
        juce::WavAudioFormat wavFmt;
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        const bool ok = neural.separateStems(buf, sr, stems,
            [&](float p, const juce::String& msg) { lines.add("progress " + juce::String(p, 2) + " " + msg); }, err);
        lines.add("ok=" + juce::String((int)ok) + " err=" + err + " ms=" + juce::String(juce::Time::getMillisecondCounterHiRes() - t0, 0));
        for (auto& kv : stems)
        {
            auto outFile = outDir.getChildFile(kv.first + ".wav");
            outFile.deleteFile();
            std::unique_ptr<juce::OutputStream> os = std::make_unique<juce::FileOutputStream>(outFile);
            if (static_cast<juce::FileOutputStream*>(os.get())->openedOk())
            {
                std::unique_ptr<juce::AudioFormatWriter> w(wavFmt.createWriterFor(os.get(), 44100, 2, 24, {}, 0));
                if (w != nullptr)
                {
                    os.release();
                    w->writeFromAudioSampleBuffer(kv.second, 0, kv.second.getNumSamples());
                    w->flush();
                    lines.add("wrote " + kv.first + " samples=" + juce::String(kv.second.getNumSamples()) + " peak=" + juce::String(kv.second.getMagnitude(0, kv.second.getNumSamples()), 4));
                }
            }
        }
        outDir.getChildFile("split_log.txt").replaceWithText(lines.joinIntoString("\n"));
        quit();
        return true;
    }

    // 开发期命令行自检：--debug-als <alsFile> <outLog> [--save]
    // 无界面验证 Ableton Live 12 .als 导入器，输出统计、轨道与片段明细
    bool runDebugAls(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        int idx = args.indexOf("--debug-als");
        if (idx < 0 || idx + 2 >= args.size()) return false;
        const juce::File alsFile(args[idx + 1].unquoted());
        const juce::File logFile(args[idx + 2].unquoted());
        const bool save = args.contains("--save");
        juce::StringArray lines;
        try
        {
            sl::ProjectStore store;
            sl::Project p;
            sl::AlsImportStats stats;
            juce::String err;
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            const bool ok = sl::importAlsFile(alsFile, store, p, stats, &err);
            const double ms = juce::Time::getMillisecondCounterHiRes() - t0;
            lines.add(juce::String("ok=") + (ok ? "1" : "0") + " ms=" + juce::String(ms, 1) + " err=" + err);
            if (ok)
            {
                lines.add("source=" + stats.sourceVersion);
                lines.add("name=" + p.name + " bpm=" + juce::String(p.bpm, 3) + " ts=" + juce::String(p.timeSigNum) + "/" + juce::String(p.timeSigDen)
                          + " key=" + p.key + " master=" + juce::String(p.masterVolume, 4)
                          + " loop=" + juce::String(p.loopEnabled ? "on" : "off") + " [" + juce::String(p.loopStartBeats, 2) + "," + juce::String(p.loopEndBeats, 2) + "]");
                lines.add("stats tracks=" + juce::String(stats.tracks) + " midiTracks=" + juce::String(stats.midiTracks)
                          + " audioTracks=" + juce::String(stats.audioTracks) + " midiClips=" + juce::String(stats.midiClips)
                          + " notes=" + juce::String(stats.notes) + " audioClips=" + juce::String(stats.audioClips)
                          + " audioAssets=" + juce::String(stats.audioAssets) + " missing=" + juce::String(stats.missingSamples)
                          + " session=" + juce::String(stats.sessionClips) + " expanded=" + juce::String(stats.loopedClipsExpanded)
                          + " skippedDisabled=" + juce::String(stats.skippedDisabled));
                for (auto& w : stats.warnings) lines.add("warning=" + w);
                for (int ti = 0; ti < (int)p.tracks.size(); ++ti)
                {
                    auto& t = p.tracks[(size_t)ti];
                    int noteCount = 0;
                    double minStart = 1e9, maxEnd = 0.0;
                    for (auto& c : t.clips)
                    {
                        noteCount += (int)c.notes.size();
                        minStart = juce::jmin(minStart, c.startBeats);
                        maxEnd = juce::jmax(maxEnd, c.endBeats(p.bpm));
                        if (c.kind == "midi")
                            for (auto& n : c.notes)
                                maxEnd = juce::jmax(maxEnd, c.startBeats + n.startBeats + n.durationBeats);
                    }
                    lines.add("track[" + juce::String(ti) + "] kind=" + t.kind + " role=" + t.role + " name=" + t.name
                              + " color=" + t.color + " vol=" + juce::String(t.volume, 4) + " pan=" + juce::String(t.pan, 3)
                              + " muted=" + (t.muted ? "1" : "0") + " solo=" + (t.solo ? "1" : "0")
                              + " clips=" + juce::String((int)t.clips.size()) + " notes=" + juce::String(noteCount)
                              + " range=[" + juce::String(minStart == 1e9 ? 0.0 : minStart, 2) + "," + juce::String(maxEnd, 2) + "]");
                    for (int ci = 0; ci < (int)t.clips.size() && ci < 6; ++ci)
                    {
                        auto& c = t.clips[(size_t)ci];
                        juce::String extra;
                        if (c.kind == "midi")
                        {
                            double mn = 1e9, mx = 0.0;
                            for (auto& n : c.notes) { mn = juce::jmin(mn, n.startBeats); mx = juce::jmax(mx, n.startBeats + n.durationBeats); }
                            extra = " notes=" + juce::String((int)c.notes.size()) + " noteRange=[" + juce::String(mn == 1e9 ? 0.0 : mn, 2) + "," + juce::String(mx, 2) + "]";
                        }
                        else
                        {
                            extra = " asset=" + c.assetId + " offsetSec=" + juce::String(c.offsetSec, 3) + " durSec=" + juce::String(c.durationSec, 3)
                                    + " fade=" + juce::String(c.fadeInSec, 2) + "/" + juce::String(c.fadeOutSec, 2) + " gain=" + juce::String(c.gain, 2);
                        }
                        lines.add("  clip[" + juce::String(ci) + "] " + c.kind + " start=" + juce::String(c.startBeats, 2)
                                  + " len=" + juce::String(c.lengthBeats, 2) + " name=" + c.name + extra);
                    }
                }
                if (save)
                {
                    p.id = sl::newId("p");
                    juce::String saveErr;
                    const bool saved = store.saveProject(p, &saveErr);
                    lines.add("saved=" + juce::String(saved ? "1" : "0") + " id=" + p.id + " file=" + store.projectFile(p.id).getFullPathName()
                              + " size=" + juce::String(store.projectFile(p.id).getSize()) + " err=" + saveErr);
                    if (saved)
                    {
                        sl::Project reloaded = store.loadProject(store.projectFile(p.id));
                        int nn = 0;
                        for (auto& t : reloaded.tracks) for (auto& c : t.clips) nn += (int)c.notes.size();
                        lines.add("reload tracks=" + juce::String((int)reloaded.tracks.size()) + " notes=" + juce::String(nn)
                                  + " assets=" + juce::String((int)reloaded.assets.size()));
                    }
                }
                if (args.contains("--engine"))
                {
                    sl::VstHost vhost;
                    sl::AudioEngine eng(store, vhost);
                    const double t1 = juce::Time::getMillisecondCounterHiRes();
                    eng.rebuild(p);
                    const double rebuildMs = juce::Time::getMillisecondCounterHiRes() - t1;
                    const double t2 = juce::Time::getMillisecondCounterHiRes();
                    const double renderStart = (p.loopEnabled && p.loopStartBeats > 0.0) ? p.loopStartBeats : 0.0;
                    auto buf = eng.renderOffline(renderStart, renderStart + 8.0, false, -1, true);
                    const double renderMs = juce::Time::getMillisecondCounterHiRes() - t2;
                    float peak = 0.0f;
                    for (int ch = 0; ch < buf.getNumChannels(); ++ch) peak = juce::jmax(peak, buf.getMagnitude(ch, 0, buf.getNumSamples()));
                    lines.add("engine rebuildMs=" + juce::String(rebuildMs, 1) + " render8beatsMs=" + juce::String(renderMs, 1)
                              + " samples=" + juce::String(buf.getNumSamples()) + " peak=" + juce::String(peak, 5));
                }
            }
        }
        catch (const std::exception& e) { lines.add(juce::String("EXCEPTION ") + juce::String::fromUTF8(e.what())); }
        catch (...) { lines.add("EXCEPTION unknown"); }
        logFile.getParentDirectory().createDirectory();
        logFile.replaceWithText(lines.joinIntoString("\n"));
        quit();
        return true;
    }

    // 开发期命令行自检：--debug-warp <dir> <log>
    // 用 440Hz 正弦验证 WSOLA 保音高：压缩 4s→3s 与拉伸 4s→6s 后主频仍为 440Hz（不变调）
    bool runDebugWarp(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        int idx = args.indexOf("--debug-warp");
        if (idx < 0 || idx + 2 >= args.size()) return false;
        const juce::File dir(args[idx + 1].unquoted());
        const juce::File logFile(args[idx + 2].unquoted());
        dir.createDirectory();
        juce::StringArray lines;
        try
        {
            sl::ProjectStore store;
            const double assetSr = 48000.0;
            const int assetLen = (int)(4.0 * assetSr);
            juce::AudioBuffer<float> buf(2, assetLen);
            for (int ch = 0; ch < 2; ++ch)
            {
                auto* d = buf.getWritePointer(ch);
                for (int i = 0; i < assetLen; ++i)
                {
                    const double t = i / assetSr;
                    const double fade = juce::jmin(1.0, juce::jmin(t / 0.02, (4.0 - t) / 0.02));
                    d[i] = (float)(0.45 * fade * std::sin(2.0 * 3.141592653589793 * 440.0 * t));
                }
            }
            sl::Asset asset;
            const auto aid = store.storeAudioBufferAsAsset(buf, (int)assetSr, "warp_pitch_test_440", "import", "lead", asset);
            lines.add("assetId=" + aid + " assetLen=" + juce::String(asset.durationSec, 2));
            bool allPass = aid.isNotEmpty();

            auto goertzel = [](const juce::AudioBuffer<float>& out, int start, int len, double freq, double sr) -> double
            {
                const float* x = out.getReadPointer(0);
                const double w = 2.0 * 3.141592653589793 * freq / sr;
                const double coeff = 2.0 * std::cos(w);
                double s1 = 0.0, s2 = 0.0;
                for (int i = 0; i < len; ++i)
                {
                    const double s = (double)x[start + i] + coeff * s1 - s2;
                    s2 = s1; s1 = s;
                }
                const double power = juce::jmax(0.0, s1 * s1 + s2 * s2 - coeff * s1 * s2);
                return std::sqrt(power) / juce::jmax(1.0, len * 0.5);
            };

            auto testCase = [&](const juce::String& name, double outDur, double endBeat, double sourceEndSec, double shiftedHz)
            {
                sl::Project p;
                p.id = "p_warp_" + name;
                p.name = "Warp Pitch Test";
                p.bpm = 60.0;
                p.schemaVersion = 3;
                p.masterVolume = 1.0;
                p.assets[aid] = asset;
                sl::Track t;
                t.id = "t_warp"; t.name = "Warp 音频"; t.kind = "audio"; t.role = "lead"; t.volume = 0.85; t.pan = 0.0;
                sl::Clip c;
                c.id = "c_warp"; c.name = "440Hz 正弦"; c.kind = "audio"; c.assetId = aid;
                c.startBeats = 0.0; c.offsetSec = 0.0; c.durationSec = 4.0; c.lengthBeats = endBeat; c.gain = 0.8;
                c.warpEnabled = true; c.warpContentStartBeats = 0.0;
                c.warpMarkers = { { 0.0, 0.0 }, { endBeat, sourceEndSec } };
                t.clips.push_back(c);
                p.tracks.push_back(t);

                sl::VstHost vst;
                sl::AudioEngine engine(store, vst);
                engine.rebuild(p);
                const int sr = engine.currentSampleRate();
                const int totalBeats = (int)std::ceil(outDur);
                auto out = engine.renderOffline(0.0, totalBeats, false, 0, true);
                const int expected = (int)std::llround(outDur * sr);
                const int skip = (int)(0.20 * sr);
                const int len = juce::jmax(1000, juce::jmin(out.getNumSamples() - skip - 1, (int)std::llround((outDur - 0.40) * sr)));
                const double mag440 = goertzel(out, skip, len, 440.0, sr);
                const double magAlias = goertzel(out, skip, len, shiftedHz, sr);
                const double ratio = mag440 / juce::jmax(1.0e-9, magAlias);
                double rms = 0.0;
                for (int i = skip; i < skip + len; ++i) { const double v = out.getSample(0, i); rms += v * v; }
                rms = std::sqrt(rms / juce::jmax(1, len));
                const bool pass = out.getNumSamples() >= expected - 2 && mag440 > 0.02 && ratio > 4.0 && rms > 0.03;
                lines.add("case=" + name + " outSamples=" + juce::String(out.getNumSamples()) + " expected=" + juce::String(expected)
                          + " mag440=" + juce::String(mag440, 4) + " magShifted(" + juce::String(shiftedHz, 1) + ")=" + juce::String(magAlias, 4)
                          + " ratio=" + juce::String(ratio, 2) + " rms=" + juce::String(rms, 4) + " pass=" + juce::String(pass ? "1" : "0"));
                allPass = allPass && pass;
            };

            // 压缩：4s 素材压进 3s（不保音高会升调约 1.333× → 586.7Hz）
            testCase("compress_4s_to_3s", 3.0, 3.0, 4.0, 440.0 * 4.0 / 3.0);
            // 拉伸：4s 素材拉长到 6s（不保音高会降调约 0.667× → 293.3Hz）
            testCase("stretch_4s_to_6s", 6.0, 6.0, 4.0, 440.0 * 4.0 / 6.0);
            // 多标记变速：0→2 拍播 2s，2→4 拍播 1s 的源素材（总 4 拍 / 3s 素材）
            lines.add(allPass ? "RESULT=PASS" : "RESULT=FAIL");
        }
        catch (const std::exception& e) { lines.add(juce::String("EXCEPTION ") + juce::String::fromUTF8(e.what())); lines.add("RESULT=FAIL"); }
        catch (...) { lines.add("EXCEPTION unknown"); lines.add("RESULT=FAIL"); }
        logFile.getParentDirectory().createDirectory();
        logFile.replaceWithText(lines.joinIntoString("\n"));
        quit();
        return true;
    }

    // 开发期命令行自检：--debug-export-als <outAlsFile> <outLog>
    // 构造含 MIDI / Warp 音频 / 内置效果 / Live 占位乐器的工程，验证 .aistudio 存取与 .als 往返导出
    bool runDebugExportAls(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        int idx = args.indexOf("--debug-export-als");
        if (idx < 0 || idx + 2 >= args.size()) return false;
        const juce::File outAls(args[idx + 1].unquoted());
        const juce::File logFile(args[idx + 2].unquoted());
        juce::StringArray lines;
        try
        {
            sl::ProjectStore store;
            sl::Project p;
            p.id = "p_export_test";
            p.name = "导出测试工程";
            p.bpm = 124.0;
            p.timeSigNum = 4;
            p.timeSigDen = 4;
            p.key = "C minor";
            p.loopEnabled = true;
            p.loopStartBeats = 0.0;
            p.loopEndBeats = 8.0;
            p.schemaVersion = 3;

            // 1 秒测试音频素材（正弦波）
            juce::AudioBuffer<float> buf(2, 44100);
            for (int ch = 0; ch < 2; ++ch)
            {
                auto* d = buf.getWritePointer(ch);
                for (int i = 0; i < buf.getNumSamples(); ++i)
                    d[i] = 0.25f * std::sin(2.0f * 3.14159265f * 220.0f * (float)i / 44100.0f);
            }
            sl::Asset asset;
            const auto aid = store.storeAudioBufferAsAsset(buf, 44100, "export_test_tone", "import", "drums", asset);
            lines.add("assetId=" + aid);
            if (aid.isNotEmpty()) p.assets[aid] = asset;

            // MIDI 轨：占位乐器 + 内置效果
            sl::Track mt;
            mt.id = "t_melody"; mt.name = "主旋律 MIDI"; mt.kind = "midi"; mt.role = "lead";
            mt.volume = 0.72; mt.pan = -0.15; mt.color = "#c47a91";
            sl::EffectSlot inst;
            inst.id = "inst_1"; inst.type = "placeholder"; inst.pluginName = "Drift"; inst.sourceDevice = "Drift"; inst.placeholder = true;
            mt.instruments.push_back(inst);
            sl::EffectSlot eq;
            eq.id = "fx_eq"; eq.type = "eq"; eq.params = sl::FxDefaults::forType("eq");
            mt.inserts.push_back(eq);
            sl::EffectSlot comp;
            comp.id = "fx_comp"; comp.type = "comp"; comp.params = sl::FxDefaults::forType("comp"); comp.bypass = true;
            mt.inserts.push_back(comp);
            sl::Clip mc;
            mc.id = "c_midi_1"; mc.name = "旋律片段"; mc.kind = "midi"; mc.startBeats = 0.0; mc.lengthBeats = 4.0;
            mc.notes = { { 60, 0.0, 1.0, 96 }, { 64, 1.0, 1.0, 88 }, { 67, 2.0, 2.0, 100 }, { 72, 2.5, 1.5, 90 } };
            mt.clips.push_back(mc);
            p.tracks.push_back(mt);

            // 音频轨：Warp 拉伸片段
            sl::Track at;
            at.id = "t_drums"; at.name = "Warp 鼓组"; at.kind = "audio"; at.role = "drums";
            at.volume = 0.85; at.pan = 0.1; at.color = "#c6a25c";
            sl::Clip ac;
            ac.id = "c_audio_1"; ac.name = "Warp 拉伸片段"; ac.kind = "audio"; ac.assetId = aid;
            ac.startBeats = 0.0; ac.offsetSec = 0.0; ac.durationSec = 1.0; ac.lengthBeats = 4.0; ac.gain = 0.9;
            ac.warpEnabled = true; ac.warpContentStartBeats = 0.0;
            ac.warpMarkers = { { 0.0, 0.0 }, { 2.0, 0.5 }, { 4.0, 1.0 } };
            at.clips.push_back(ac);
            p.tracks.push_back(at);

            // 主输出效果：混响
            sl::EffectSlot rev;
            rev.id = "mfx_rev"; rev.type = "reverb"; rev.params = sl::FxDefaults::forType("reverb");
            p.masterFx.push_back(rev);

            // 1) .aistudio 保存与重载往返
            const auto aistFile = outAls.getSiblingFile("export_roundtrip.aistudio");
            juce::String err;
            const bool savedAist = store.saveProjectFile(p, aistFile, &err);
            lines.add("aistudioSaved=" + juce::String(savedAist ? "1" : "0") + " size=" + juce::String(aistFile.getSize()) + " err=" + err);
            if (savedAist)
            {
                auto rp = store.loadProject(aistFile);
                int rn = 0; bool warpOk = false; bool placeholderOk = false; double wmBeat = -1.0, wmSec = -1.0;
                for (auto& t : rp.tracks)
                {
                    for (auto& c : t.clips)
                    {
                        for (auto& n : c.notes) { (void)n; ++rn; }
                        if (c.warpEnabled && c.warpMarkers.size() == 3) { warpOk = true; wmBeat = c.warpMarkers[1].beat; wmSec = c.warpMarkers[1].sec; }
                    }
                    for (auto& s : t.instruments) if (s.placeholder && s.sourceDevice == "Drift") placeholderOk = true;
                }
                lines.add("aistudioReload tracks=" + juce::String((int)rp.tracks.size()) + " notes=" + juce::String(rn)
                          + " assets=" + juce::String((int)rp.assets.size()) + " warp=" + juce::String(warpOk ? "1" : "0")
                          + " warpMarker1=" + juce::String(wmBeat, 2) + "/" + juce::String(wmSec, 2)
                          + " placeholder=" + juce::String(placeholderOk ? "1" : "0") + " masterFx=" + juce::String((int)rp.masterFx.size()));
            }

            // 2) 导出 .als
            const auto resourceDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("Resources");
            lines.add("resourceDir=" + resourceDir.getFullPathName() + " exists=" + juce::String(resourceDir.exists() ? "1" : "0"));
            sl::AlsExportStats st;
            juce::String expErr;
            const bool exportOk = sl::exportAlsFile(outAls, p, store, resourceDir, st, &expErr);
            lines.add("exportOk=" + juce::String(exportOk ? "1" : "0") + " err=" + expErr + " size=" + juce::String(outAls.getSize())
                      + " tracks=" + juce::String(st.tracks) + " midiClips=" + juce::String(st.midiClips)
                      + " audioClips=" + juce::String(st.audioClips) + " notes=" + juce::String(st.notes)
                      + " devicesExported=" + juce::String(st.devicesExported) + " devicesSkipped=" + juce::String(st.devicesSkipped)
                      + " warped=" + juce::String(st.warpedClips) + " samplesCopied=" + juce::String(st.samplesCopied));
            for (auto& w : st.warnings) lines.add("exportWarning=" + w);
            bool gzipHeaderOk = false;
            if (outAls.existsAsFile())
            {
                juce::FileInputStream in(outAls);
                unsigned char hdr[2] = { 0, 0 };
                if (in.read(hdr, 2) == 2) gzipHeaderOk = (hdr[0] == 0x1f && hdr[1] == 0x8b);
            }
            lines.add("gzipHeader=" + juce::String(gzipHeaderOk ? "1" : "0"));

            // 3) 用自研 Live 导入器解析导出文件做往返校验
            sl::Project back;
            sl::AlsImportStats ist;
            juce::String impErr;
            const bool importOk = sl::importAlsFile(outAls, store, back, ist, &impErr);
            int backNotes = 0, backWarp = 0, backDevices = 0;
            for (auto& t : back.tracks)
            {
                backDevices += (int)(t.inserts.size() + t.instruments.size());
                for (auto& c : t.clips)
                {
                    for (auto& n : c.notes) { (void)n; ++backNotes; }
                    if (c.warpEnabled && c.warpMarkers.size() >= 2) ++backWarp;
                }
            }
            lines.add("reimportOk=" + juce::String(importOk ? "1" : "0") + " err=" + impErr + " tracks=" + juce::String((int)back.tracks.size())
                      + " notes=" + juce::String(backNotes) + " warpClips=" + juce::String(backWarp)
                      + " devices=" + juce::String(backDevices) + " mapped=" + juce::String(ist.devicesMapped)
                      + " placeholder=" + juce::String(ist.devicesPlaceholder) + " missingSamples=" + juce::String(ist.missingSamples)
                      + " bpm=" + juce::String(back.bpm, 2) + " masterFx=" + juce::String((int)back.masterFx.size()));
            for (auto& w : ist.warnings) lines.add("importWarning=" + w);

            const bool pass = savedAist && exportOk && gzipHeaderOk && importOk && backNotes >= 4 && backWarp >= 1 && back.tracks.size() >= 2;
            lines.add(pass ? "RESULT=PASS" : "RESULT=FAIL");
        }
        catch (const std::exception& e) { lines.add(juce::String("EXCEPTION ") + juce::String::fromUTF8(e.what())); lines.add("RESULT=FAIL"); }
        catch (...) { lines.add("EXCEPTION unknown"); lines.add("RESULT=FAIL"); }
        logFile.getParentDirectory().createDirectory();
        logFile.replaceWithText(lines.joinIntoString("\n"));
        quit();
        return true;
    }

    // Live 兼容回归：--debug-live-compat <outDir> <logFile>
    // 1) 校验拍/小节换算（4/4 第 17 拍=内部 16 拍=第 5 小节第 1 拍）
    // 2) 构造音频/MIDI 片段（含第 17 拍、非小节线起点、Warp、非 Warp），导出 .als 并核对 Live 原生字段
    // 3) 再导入导出文件，验证起点/长度/音符绝对位置/Warp 标记往返不偏移
    bool runDebugLiveCompat(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        const int idx = args.indexOf("--debug-live-compat");
        if (idx < 0 || idx + 2 >= args.size()) return false;
        const juce::File outDir(args[idx + 1].unquoted());
        const juce::File logFile(args[idx + 2].unquoted());
        outDir.createDirectory();
        juce::StringArray lines;
        bool allPass = true;
        auto check = [&](const juce::String& name, bool ok, const juce::String& detail)
        {
            lines.add(juce::String(ok ? "PASS " : "FAIL ") + name + " | " + detail);
            allPass = allPass && ok;
        };
        auto isNear = [](double a, double b, double eps = 1.0e-4) { return std::abs(a - b) <= eps; };
        try
        {
            // ---------- 1) 单位与拍号换算 ----------
            const double barLen = sl::barLengthBeats(4, 4);
            const double beat17Index = sl::beatOrdinal1BasedToIndex(17);
            check("units.4_4_barLen", isNear(barLen, 4.0), "barLen=" + juce::String(barLen, 3));
            check("units.beat17_1based_to_index", isNear(beat17Index, 16.0), "第17拍(1起始)=内部拍 " + juce::String(beat17Index, 3));
            check("units.beat17_is_bar5_beat1",
                  sl::beatToBar1Based(beat17Index, barLen) == 5 && sl::beatToBeatInBar1Based(beat17Index, barLen) == 1,
                  "小节=" + juce::String(sl::beatToBar1Based(beat17Index, barLen)) + " 拍=" + juce::String(sl::beatToBeatInBar1Based(beat17Index, barLen)));
            check("units.beat17_not_bar17", sl::beatToBar1Based(beat17Index, barLen) != 17,
                  "若误把拍当小节会得到 17；当前=" + juce::String(sl::beatToBar1Based(beat17Index, barLen)));
            check("units.midi_loopOffset17", isNear(sl::liveMidiLoopOffset(17.0, barLen), 1.0),
                  "start=17拍 的小节内偏移=" + juce::String(sl::liveMidiLoopOffset(17.0, barLen), 3));

            // ---------- 2) 构造工程 ----------
            sl::ProjectStore store;
            sl::Project p;
            p.id = "p_live_compat";
            p.name = "LiveCompatibilityRegression";
            p.bpm = 120.0;
            p.timeSigNum = 4; p.timeSigDen = 4;
            p.key = "C minor";
            p.loopEnabled = true; p.loopStartBeats = 0.0; p.loopEndBeats = 24.0;
            p.schemaVersion = 3;

            // 2 秒测试音频素材；120BPM 下正好 4 拍
            juce::AudioBuffer<float> buf(2, 88200);
            for (int ch = 0; ch < 2; ++ch)
            {
                auto* d = buf.getWritePointer(ch);
                for (int i = 0; i < buf.getNumSamples(); ++i)
                    d[i] = 0.22f * std::sin(2.0f * 3.14159265f * 220.0f * (float)i / 44100.0f);
            }
            sl::Asset asset;
            const auto aid = store.storeAudioBufferAsAsset(buf, 44100, "live_compat_tone", "import", "others", asset);
            if (aid.isNotEmpty()) p.assets[aid] = asset;

            sl::Track mt;
            mt.id = "t_midi"; mt.name = "MIDI 对齐"; mt.kind = "midi"; mt.role = "lead"; mt.volume = 0.75;
            {
                sl::Clip c;
                c.id = "c_midi_beat17"; c.name = "第17拍MIDI"; c.kind = "midi";
                c.startBeats = sl::beatOrdinal1BasedToIndex(17); // 16.0 → 第5小节第1拍
                c.lengthBeats = 4.0;
                c.notes = { { 60, 0.0, 1.0, 96 }, { 64, 0.5, 0.5, 90 }, { 67, 1.5, 1.0, 100 } };
                mt.clips.push_back(c);
            }
            {
                sl::Clip c;
                c.id = "c_midi_offbar"; c.name = "非小节线MIDI"; c.kind = "midi";
                c.startBeats = 17.0; // 4/4 下第5小节第2拍（0起始拍17）
                c.lengthBeats = 4.0;
                c.notes = { { 62, 0.25, 0.75, 88 }, { 65, 1.5, 0.5, 92 } };
                mt.clips.push_back(c);
            }
            p.tracks.push_back(mt);

            sl::Track at;
            at.id = "t_audio"; at.name = "音频对齐"; at.kind = "audio"; at.role = "others"; at.volume = 0.85;
            {
                sl::Clip c;
                c.id = "c_audio_beat17"; c.name = "第17拍音频(非Warp)"; c.kind = "audio"; c.assetId = aid;
                c.startBeats = sl::beatOrdinal1BasedToIndex(17); // 16.0
                c.offsetSec = 0.0; c.durationSec = 2.0; c.lengthBeats = 4.0; c.gain = 0.9;
                c.warpEnabled = false;
                at.clips.push_back(c);
            }
            {
                sl::Clip c;
                c.id = "c_audio_warp"; c.name = "非小节线音频(Warp)"; c.kind = "audio"; c.assetId = aid;
                c.startBeats = 17.25; // 非小节线、非整拍
                c.offsetSec = 0.0; c.durationSec = 2.0; c.lengthBeats = 4.0; c.gain = 0.9;
                c.warpEnabled = true; c.warpContentStartBeats = 0.0;
                c.warpMarkers = { { 0.0, 0.0 }, { 2.0, 0.5 }, { 4.0, 1.0 } };
                at.clips.push_back(c);
            }
            p.tracks.push_back(at);

            // ---------- 3) 导出并核对 Live 原生字段 ----------
            const auto outAls = outDir.getChildFile("live_compat_roundtrip.als");
            auto resourceDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("Resources");
            if (!resourceDir.getChildFile("als_template.xml").existsAsFile())
                resourceDir = juce::File("D:\\ShengLanNative\\Resources");
            sl::AlsExportStats est;
            juce::String expErr;
            const bool exportOk = sl::exportAlsFile(outAls, p, store, resourceDir, est, &expErr);
            check("export.ok", exportOk, "err=" + expErr + " size=" + juce::String(outAls.getSize())
                  + " tracks=" + juce::String(est.tracks) + " midiClips=" + juce::String(est.midiClips)
                  + " audioClips=" + juce::String(est.audioClips) + " warped=" + juce::String(est.warpedClips));

            juce::String xmlText;
            if (outAls.existsAsFile())
            {
                juce::FileInputStream fis(outAls);
                juce::GZIPDecompressorInputStream gz(&fis, false, juce::GZIPDecompressorInputStream::gzipFormat);
                xmlText = gz.readEntireStreamAsString();
            }
            auto xml = juce::parseXML(xmlText);
            check("export.xml_parse", xml != nullptr, "chars=" + juce::String(xmlText.length()));
            if (xml != nullptr)
            {
                std::vector<juce::XmlElement*> midiClips, audioClips;
                std::function<void(juce::XmlElement*)> walk = [&](juce::XmlElement* e)
                {
                    if (e == nullptr) return;
                    if (e->hasTagName("GroovePool")) return; // 模板里的 Groove 预览片段不属于编排轨道
                    if (e->hasTagName("MidiClip")) midiClips.push_back(e);
                    else if (e->hasTagName("AudioClip")) audioClips.push_back(e);
                    for (auto* ch = e->getFirstChildElement(); ch != nullptr; ch = ch->getNextElement()) walk(ch);
                };
                walk(xml.get());

                auto val = [](juce::XmlElement* e, const char* tag) -> double
                {
                    auto* c = e != nullptr ? e->getChildByName(tag) : nullptr;
                    return c != nullptr ? c->getDoubleAttribute("Value") : -9999.0;
                };
                auto loopVal = [&](juce::XmlElement* e, const char* tag) -> double
                {
                    auto* lp = e != nullptr ? e->getChildByName("Loop") : nullptr;
                    return val(lp, tag);
                };
                auto sortByTime = [](std::vector<juce::XmlElement*>& v)
                {
                    std::sort(v.begin(), v.end(), [](juce::XmlElement* a, juce::XmlElement* b)
                    { return a->getDoubleAttribute("Time") < b->getDoubleAttribute("Time"); });
                };
                sortByTime(midiClips); sortByTime(audioClips);
                check("export.counts", midiClips.size() == 2 && audioClips.size() == 2,
                      "midi=" + juce::String((int)midiClips.size()) + " audio=" + juce::String((int)audioClips.size()));

                if (midiClips.size() >= 2)
                {
                    auto collectNoteTimes = [](juce::XmlElement* clip)
                    {
                        std::vector<double> ts;
                        std::function<void(juce::XmlElement*)> w = [&](juce::XmlElement* e)
                        {
                            if (e == nullptr) return;
                            if (e->hasTagName("MidiNoteEvent")) ts.push_back(e->getDoubleAttribute("Time"));
                            for (auto* ch = e->getFirstChildElement(); ch != nullptr; ch = ch->getNextElement()) w(ch);
                        };
                        w(clip);
                        std::sort(ts.begin(), ts.end());
                        return ts;
                    };
                    auto* m0 = midiClips[0]; auto* m1 = midiClips[1];
                    auto n0 = collectNoteTimes(m0);
                    auto n1 = collectNoteTimes(m1);
                    const bool okAxis0 = !n0.empty() && isNear(n0[0], 0.0)
                                         && isNear(m0->getDoubleAttribute("Time"), 16.0) && isNear(val(m0, "CurrentStart"), 16.0)
                                         && isNear(val(m0, "CurrentEnd"), 20.0) && isNear(loopVal(m0, "LoopStart"), 0.0) && isNear(loopVal(m0, "LoopEnd"), 4.0);
                    check("export.midi_beat17_axis", okAxis0,
                          "Time=" + juce::String(m0->getDoubleAttribute("Time"), 3) + " CS=" + juce::String(val(m0, "CurrentStart"), 3)
                          + " CE=" + juce::String(val(m0, "CurrentEnd"), 3) + " LS=" + juce::String(loopVal(m0, "LoopStart"), 3)
                          + " LE=" + juce::String(loopVal(m0, "LoopEnd"), 3)
                          + " note0.Time=" + (n0.empty() ? juce::String("none") : juce::String(n0[0], 3)));

                    const bool okAxis1 = n1.size() >= 2 && isNear(n1[0], 1.25) && isNear(n1[1], 2.5)
                                         && isNear(m1->getDoubleAttribute("Time"), 17.0) && isNear(loopVal(m1, "LoopStart"), 1.0) && isNear(loopVal(m1, "LoopEnd"), 5.0);
                    check("export.midi_offbar_barOriginCoords", okAxis1,
                          "Time=" + juce::String(m1->getDoubleAttribute("Time"), 3) + " LS=" + juce::String(loopVal(m1, "LoopStart"), 3)
                          + " LE=" + juce::String(loopVal(m1, "LoopEnd"), 3)
                          + " notes=" + (n1.size() >= 2 ? (juce::String(n1[0], 3) + "," + juce::String(n1[1], 3)) : juce::String("?")));
                }

                if (audioClips.size() >= 2)
                {
                    auto* a0 = audioClips[0]; auto* a1 = audioClips[1];
                    bool unwarpedFlag = a0->getChildByName("IsWarped") != nullptr && a0->getChildByName("IsWarped")->getBoolAttribute("Value", true) == false;
                    check("export.audio_beat17_unwarped",
                          isNear(a0->getDoubleAttribute("Time"), 16.0) && isNear(val(a0, "CurrentStart"), 16.0) && isNear(val(a0, "CurrentEnd"), 20.0)
                          && unwarpedFlag && isNear(loopVal(a0, "LoopStart"), 0.0) && isNear(loopVal(a0, "LoopEnd"), 2.0)
                          && isNear(loopVal(a0, "OutMarker"), 2.0) && isNear(loopVal(a0, "HiddenLoopEnd"), 2.0),
                          "Time=" + juce::String(a0->getDoubleAttribute("Time"), 3) + " CS=" + juce::String(val(a0, "CurrentStart"), 3)
                          + " CE=" + juce::String(val(a0, "CurrentEnd"), 3) + " Loop=[" + juce::String(loopVal(a0, "LoopStart"), 3)
                          + "," + juce::String(loopVal(a0, "LoopEnd"), 3) + "] Out=" + juce::String(loopVal(a0, "OutMarker"), 3)
                          + " HiddenEnd=" + juce::String(loopVal(a0, "HiddenLoopEnd"), 3));
                    int wmCount = 0;
                    if (auto* wms = a1->getChildByName("WarpMarkers")) wmCount = wms->getNumChildElements();
                    check("export.audio_offbar_warped",
                          isNear(a1->getDoubleAttribute("Time"), 17.25) && isNear(val(a1, "CurrentStart"), 17.25) && isNear(val(a1, "CurrentEnd"), 21.25)
                          && isNear(loopVal(a1, "LoopStart"), 0.0) && isNear(loopVal(a1, "LoopEnd"), 4.0)
                          && isNear(loopVal(a1, "OutMarker"), 4.0) && wmCount == 3,
                          "Time=" + juce::String(a1->getDoubleAttribute("Time"), 3) + " CS=" + juce::String(val(a1, "CurrentStart"), 3)
                          + " CE=" + juce::String(val(a1, "CurrentEnd"), 3) + " WarpMarkers=" + juce::String(wmCount));
                }
            }

            // ---------- 4) 再导入，核对绝对拍位置 ----------
            sl::Project back;
            sl::AlsImportStats ist;
            juce::String impErr;
            const bool importOk = sl::importAlsFile(outAls, store, back, ist, &impErr);
            check("import.ok", importOk, "err=" + impErr + " bpm=" + juce::String(back.bpm, 2)
                  + " ts=" + juce::String(back.timeSigNum) + "/" + juce::String(back.timeSigDen));

            std::vector<const sl::Clip*> midiClips, audioClips;
            for (auto& t : back.tracks)
                for (auto& c : t.clips)
                    (c.kind == "midi" ? midiClips : audioClips).push_back(&c);
            auto sortClip = [](std::vector<const sl::Clip*>& v)
            {
                std::sort(v.begin(), v.end(), [](const sl::Clip* a, const sl::Clip* b) { return a->startBeats < b->startBeats; });
            };
            sortClip(midiClips); sortClip(audioClips);
            check("import.clip_counts", back.tracks.size() == 2 && midiClips.size() == 2 && audioClips.size() == 2,
                  "tracks=" + juce::String((int)back.tracks.size()) + " midi=" + juce::String((int)midiClips.size())
                  + " audio=" + juce::String((int)audioClips.size()) + " missingSamples=" + juce::String(ist.missingSamples));

            if (audioClips.size() >= 2)
            {
                const auto* a0 = audioClips[0];
                const auto* a1 = audioClips[1];
                check("import.audio_beat17_start_end",
                      isNear(a0->startBeats, 16.0) && isNear(a0->endBeats(back.bpm), 20.0) && isNear(a0->offsetSec, 0.0)
                      && isNear(a0->durationSec, 2.0) && !a0->warpEnabled
                      && sl::beatToBar1Based(a0->startBeats, barLen) == 5 && sl::beatToBeatInBar1Based(a0->startBeats, barLen) == 1,
                      "start=" + juce::String(a0->startBeats, 3) + " end=" + juce::String(a0->endBeats(back.bpm), 3)
                      + " dur=" + juce::String(a0->durationSec, 3) + " bar=" + juce::String(sl::beatToBar1Based(a0->startBeats, barLen))
                      + " beat=" + juce::String(sl::beatToBeatInBar1Based(a0->startBeats, barLen)));
                check("import.audio_offbar_warped",
                      isNear(a1->startBeats, 17.25) && isNear(a1->endBeats(back.bpm), 21.25) && isNear(a1->lengthBeats, 4.0)
                      && a1->warpEnabled && a1->warpMarkers.size() == 3 && isNear(a1->warpMarkers[1].beat, 2.0)
                      && isNear(a1->warpMarkers[1].sec, 0.5),
                      "start=" + juce::String(a1->startBeats, 3) + " end=" + juce::String(a1->endBeats(back.bpm), 3)
                      + " warp=" + juce::String(a1->warpEnabled ? 1 : 0) + " markers=" + juce::String((int)a1->warpMarkers.size())
                      + " marker1=" + (a1->warpMarkers.size() > 1 ? (juce::String(a1->warpMarkers[1].beat, 2) + "/" + juce::String(a1->warpMarkers[1].sec, 2)) : juce::String("-")));
            }
            if (midiClips.size() >= 2)
            {
                const auto* m0 = midiClips[0];
                const auto* m1 = midiClips[1];
                std::vector<double> abs0, abs1;
                for (auto& n : m0->notes) abs0.push_back(m0->startBeats + n.startBeats);
                for (auto& n : m1->notes) abs1.push_back(m1->startBeats + n.startBeats);
                std::sort(abs0.begin(), abs0.end()); std::sort(abs1.begin(), abs1.end());
                const bool ok0 = isNear(m0->startBeats, 16.0) && isNear(m0->lengthBeats, 4.0) && abs0.size() == 3
                                 && isNear(abs0[0], 16.0) && isNear(abs0[1], 16.5) && isNear(abs0[2], 17.5);
                const bool ok1 = isNear(m1->startBeats, 17.0) && isNear(m1->lengthBeats, 4.0) && abs1.size() == 2
                                 && isNear(abs1[0], 17.25) && isNear(abs1[1], 18.5);
                check("import.midi_beat17_aligned", ok0,
                      "start=" + juce::String(m0->startBeats, 3) + " notesAbs=" + (abs0.size() >= 3 ? (juce::String(abs0[0], 2) + "," + juce::String(abs0[1], 2) + "," + juce::String(abs0[2], 2)) : juce::String("?")));
                check("import.midi_offbar_roundtrip", ok1,
                      "start=" + juce::String(m1->startBeats, 3) + " notesAbs=" + (abs1.size() >= 2 ? (juce::String(abs1[0], 2) + "," + juce::String(abs1[1], 2)) : juce::String("?")));
            }

            lines.add(allPass ? "RESULT=PASS" : "RESULT=FAIL");
        }
        catch (const std::exception& e) { lines.add(juce::String("EXCEPTION ") + juce::String::fromUTF8(e.what())); lines.add("RESULT=FAIL"); allPass = false; }
        catch (...) { lines.add("EXCEPTION unknown"); lines.add("RESULT=FAIL"); allPass = false; }
        logFile.getParentDirectory().createDirectory();
        logFile.replaceWithText(lines.joinIntoString("\n"));
        quit();
        return true;
    }

    // 音频后端诊断：--debug-audio <logFile> [设备类型名] [设备名]
    // 不带后两个参数时只枚举；带上时实际打开对应后端进行验证（建议每个后端单独进程，避免某个坏驱动拖住）
    bool runDebugAudio(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        int idx = args.indexOf("--debug-audio");
        juce::File logFile = (idx >= 0 && idx + 1 < args.size()) ? juce::File(args[idx + 1].unquoted()) : juce::File("debug_audio.log");
        const juce::String wantType = (idx + 2 < args.size()) ? args[idx + 2].unquoted() : juce::String();
        const juce::String wantDevice = (idx + 3 < args.size()) ? args[idx + 3].unquoted() : juce::String();
        juce::StringArray lines;
        try
        {
            if (wantType.isEmpty())
            {
                juce::AudioDeviceManager dm;
                auto& types = dm.getAvailableDeviceTypes();
                lines.add("deviceTypes=" + juce::String(types.size()));
                for (int i = 0; i < types.size(); ++i)
                {
                    auto* t = types[i];
                    if (t == nullptr) continue;
                    t->scanForDevices();
                    auto outs = t->getDeviceNames(false);
                    auto ins = t->getDeviceNames(true);
                    lines.add("TYPE [" + t->getTypeName() + "] outs=" + juce::String(outs.size()) + " ins=" + juce::String(ins.size()));
                    for (auto& n : outs) lines.add("  OUT " + n);
                    for (auto& n : ins) lines.add("  IN  " + n);
                }
                auto err = dm.initialiseWithDefaultDevices(0, 2);
                auto* cur = dm.getCurrentAudioDevice();
                auto* curType = dm.getCurrentDeviceTypeObject();
                lines.add("DEFAULT err=[" + err + "] type=[" + (curType ? curType->getTypeName() : juce::String()) + "] device=["
                          + (cur ? cur->getName() : juce::String()) + "] sr=" + juce::String(dm.getCurrentAudioDevice() ? dm.getCurrentAudioDevice()->getCurrentSampleRate() : 0.0, 0)
                          + " buf=" + juce::String(dm.getCurrentAudioDevice() ? dm.getCurrentAudioDevice()->getCurrentBufferSizeSamples() : 0));
                dm.closeAudioDevice();
            }
            else
            {
                juce::AudioDeviceManager dm;
                dm.getAvailableDeviceTypes();
                dm.setCurrentAudioDeviceType(wantType, true);
                auto* t = dm.getCurrentDeviceTypeObject();
                if (t == nullptr) { lines.add("OPEN_FAIL 找不到设备类型：" + wantType); }
                else
                {
                    t->scanForDevices();
                    auto outs = t->getDeviceNames(false);
                    auto ins = t->getDeviceNames(true);
                    lines.add("TYPE " + t->getTypeName() + " outs=" + outs.joinIntoString(" | ") + " ins=" + ins.joinIntoString(" | "));
                    juce::String outName = wantDevice;
                    if (outName.isEmpty() && !outs.isEmpty()) outName = outs[0];
                    if (outName.isEmpty()) lines.add("OPEN_FAIL 无可用输出设备");
                    else
                    {
                        juce::AudioDeviceManager::AudioDeviceSetup setup;
                        setup.outputDeviceName = outName;
                        setup.inputDeviceName = {};
                        setup.useDefaultInputChannels = false;
                        setup.useDefaultOutputChannels = true;
                        setup.sampleRate = 48000.0;
                        setup.bufferSize = 256;
                        const auto err = dm.setAudioDeviceSetup(setup, true);
                        auto* dev = dm.getCurrentAudioDevice();
                        if (dev == nullptr)
                            lines.add("OPEN_FAIL type=" + wantType + " device=" + outName + " err=[" + err + "]");
                        else
                        {
                            lines.add("OPEN_OK type=" + wantType + " device=" + dev->getName() + " opened=" + juce::String(dev->isOpen() ? "true" : "false")
                                      + " sr=" + juce::String(dev->getCurrentSampleRate(), 0) + " buf=" + juce::String(dev->getCurrentBufferSizeSamples())
                                      + " outs=" + juce::String(dev->getActiveOutputChannels().countNumberOfSetBits())
                                      + " err=[" + err + "]");
                            dev->stop();
                            dm.closeAudioDevice();
                        }
                    }
                }
            }
        }
        catch (const std::exception& e) { lines.add(juce::String("EXCEPTION ") + juce::String::fromUTF8(e.what())); }
        catch (...) { lines.add("EXCEPTION unknown"); }
        logFile.getParentDirectory().createDirectory();
        logFile.replaceWithText(lines.joinIntoString("\n"));
        quit();
        return true;
    }

    // 集成自检：--selftest <logFile>
    // 在独立进程内验证：工程读写、Basic Pitch 转 MIDI、MIDI/音频导出、AI 混音 V0 + 规则 + 硬规则、VST3 缓存、MIDI 硬件枚举
    bool runSelfTest(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        int idx = args.indexOf("--selftest");
        juce::File logFile = (idx >= 0 && idx + 1 < args.size()) ? juce::File(args[idx + 1].unquoted()) : juce::File("selftest.log");
        juce::StringArray lines;
        int fails = 0;
        auto log = [&](bool ok, const juce::String& msg) {
            lines.add(juce::String(ok ? "[PASS] " : "[FAIL] ") + msg);
            if (!ok) ++fails;
        };
        try
        {
            const auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
            const auto modelsDir = exeDir.getChildFile("models");
            sl::ProjectStore store;
            auto projectFiles = store.listProjectFiles();
            log(!projectFiles.empty(), "发现工程文件：" + juce::String((int)projectFiles.size()));
            if (projectFiles.empty()) throw std::runtime_error("no project");
            sl::Project p = store.loadProject(projectFiles[0]);
            log(p.tracks.size() >= 5, "载入工程成功，轨道数=" + juce::String((int)p.tracks.size()));
            log(p.assets.size() >= 5, "载入工程资产数=" + juce::String((int)p.assets.size()));

            // 0) 音频后端：确认 ASIO / WASAPI / DirectSound 设备类型与驱动枚举
            {
                juce::AudioDeviceManager dm;
                auto& types = dm.getAvailableDeviceTypes();
                juce::StringArray typeNames;
                bool hasAsio = false;
                juce::StringArray asioOuts, asioIns;
                for (int i = 0; i < types.size(); ++i)
                {
                    auto* t = types[i];
                    if (t == nullptr) continue;
                    typeNames.add(t->getTypeName());
                    if (t->getTypeName().containsIgnoreCase("ASIO"))
                    {
                        hasAsio = true;
                        t->scanForDevices();
                        for (auto& n : t->getDeviceNames(false)) asioOuts.add(n);
                        for (auto& n : t->getDeviceNames(true)) asioIns.add(n);
                    }
                }
                log(hasAsio, "音频后端类型（共 " + juce::String(types.size()) + " 种）：" + typeNames.joinIntoString(" | "));
                log(hasAsio, "ASIO 驱动枚举（输出 " + juce::String(asioOuts.size()) + " / 输入 " + juce::String(asioIns.size()) + "）：" + asioOuts.joinIntoString(" | "));
            }

            // 1) 音频转 MIDI
            sl::Track* lead = nullptr;
            for (auto& t : p.tracks) if (t.role == "lead" && t.kind == "audio") lead = &t;
            size_t midiNoteCount = 0;
            if (lead != nullptr && !lead->clips.empty())
            {
                juce::AudioFormatManager fm;
                fm.registerBasicFormats();
                auto af = store.getAssetFile(lead->clips[0].assetId);
                std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(af));
                bool okT = false;
                juce::String err;
                std::vector<sl::MidiNote> notes;
                if (reader != nullptr)
                {
                    juce::AudioBuffer<float> buf((int)juce::jmax(1u, reader->numChannels), (int)reader->lengthInSamples);
                    reader->read(&buf, 0, buf.getNumSamples(), 0, true, true);
                    sl::NeuralProcessor neural(modelsDir);
                    okT = neural.transcribeBasicPitch(buf, (int)reader->sampleRate, p.bpm, notes, 36, 100, true, nullptr, err);
                }
                log(okT && notes.size() >= 15, "Basic Pitch 转 MIDI：ok=" + juce::String((int)okT) + " 音符=" + juce::String((int)notes.size()) + " err=" + err);
                if (okT && !notes.empty())
                {
                    double maxEnd = 0.0;
                    for (auto& n : notes) maxEnd = juce::jmax(maxEnd, n.startBeats + n.durationBeats);
                    const double lenBeats = std::ceil(maxEnd / 4.0) * 4.0;
                    sl::Track mt;
                    mt.id = sl::newId("t"); mt.name = "主旋律 · MIDI"; mt.kind = "midi"; mt.role = "lead";
                    mt.color = sl::defaultColorForRole("lead"); mt.volume = 0.8;
                    sl::Clip mc;
                    mc.id = sl::newId("c"); mc.kind = "midi"; mc.name = "主旋律 MIDI";
                    mc.startBeats = 0.0; mc.lengthBeats = juce::jmax(4.0, lenBeats);
                    mc.notes = notes;
                    mt.clips.push_back(mc);
                    p.tracks.push_back(mt);
                    midiNoteCount = notes.size();
                }
            }
            else log(false, "未找到主旋律音频轨");

            // 2) 工程保存/重新载入
            sl::Project tp = p;
            tp.id = sl::newId("p_selftest"); tp.name = "自检临时工程";
            juce::String saveErr;
            const bool saved = store.saveProject(tp, &saveErr);
            log(saved && store.projectFile(tp.id).existsAsFile(), "工程保存 JSON：" + (saved ? juce::String("成功") : saveErr));
            sl::Project loaded = store.loadProject(store.projectFile(tp.id));
            bool notesOk = midiNoteCount > 0 && !loaded.tracks.empty() && !loaded.tracks.back().clips.empty()
                           && loaded.tracks.back().clips[0].notes.size() == midiNoteCount;
            log(notesOk && loaded.tracks.size() == tp.tracks.size(), "工程重新载入：轨道=" + juce::String((int)loaded.tracks.size()) + " 末轨音符=" + juce::String((int)(loaded.tracks.empty() || loaded.tracks.back().clips.empty() ? 0 : loaded.tracks.back().clips[0].notes.size())));
            store.projectFile(tp.id).deleteFile();

            // 3) 导出 MIDI 并回读
            const auto outDir = exeDir.getParentDirectory().getParentDirectory().getChildFile("selftest_out");
            outDir.createDirectory();
            const auto midFile = outDir.getChildFile("selftest.mid");
            midFile.deleteFile();
            juce::String exErr;
            const bool midOk = sl::Exporter::writeMidiFile(midFile, tp, &exErr);
            int noteOns = 0, noteOffs = 0;
            if (midOk)
            {
                juce::FileInputStream fis(midFile);
                juce::MidiFile mf;
                if (mf.readFrom(fis))
                {
                    for (int ti = 0; ti < mf.getNumTracks(); ++ti)
                    {
                        auto* tr = mf.getTrack(ti);
                        if (tr == nullptr) continue;
                        for (int j = 0; j < tr->getNumEvents(); ++j)
                        {
                            const auto& m = tr->getEventPointer(j)->message;
                            if (m.isNoteOn()) ++noteOns;
                            if (m.isNoteOff()) ++noteOffs;
                        }
                    }
                }
            }
            log(midOk && midFile.getSize() > 80 && noteOns == (int)midiNoteCount && noteOffs == (int)midiNoteCount,
                "导出工程 MIDI 并回读：noteOn=" + juce::String(noteOns) + " noteOff=" + juce::String(noteOffs) + " 期望=" + juce::String((int)midiNoteCount) + " err=" + exErr);

            // 4) 导出 WAV / FLAC
            juce::AudioBuffer<float> testBuf(2, 48000);
            for (int i = 0; i < testBuf.getNumSamples(); ++i)
            {
                const float v = 0.25f * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * i / 48000.0f);
                testBuf.setSample(0, i, v); testBuf.setSample(1, i, -v);
            }
            juce::String wErr, fErr;
            const auto wavFile = outDir.getChildFile("selftest.wav");
            const auto flacFile = outDir.getChildFile("selftest.flac");
            wavFile.deleteFile(); flacFile.deleteFile();
            const bool wOk = sl::Exporter::writeAudioFile(wavFile, testBuf, 48000, false, 24, &wErr);
            const bool fOk = sl::Exporter::writeAudioFile(flacFile, testBuf, 48000, true, 24, &fErr);
            log(wOk && wavFile.getSize() > 200000, "导出 WAV 24-bit：size=" + juce::String(wavFile.getSize()) + " err=" + wErr);
            log(fOk && flacFile.getSize() > 20000, "导出 FLAC 24-bit：size=" + juce::String(flacFile.getSize()) + " err=" + fErr);

            // 5) AI 混音 V0 / 规则 / 硬规则
            sl::AiMixer ai;
            const bool v0ok = ai.loadV0(modelsDir.getChildFile("mix_v0.json"));
            log(v0ok, "V0 混音模型加载：" + ai.modelInfoText());
            std::vector<sl::AiTrackState> states;
            for (auto& t : p.tracks)
            {
                if (t.clips.empty()) continue;
                sl::AiTrackState s;
                s.id = t.id; s.name = t.name; s.role = t.role; s.active = true; s.aiTrimDb = t.aiTrimDb;
                if (t.role == "drums") { s.levelDb = -10; s.peakDb = -3; s.bands[0] = 0.6f; s.bands[1] = 0.25f; s.bands[2] = 0.15f; s.centroidHz = 150; }
                else if (t.role == "bass") { s.levelDb = -14; s.peakDb = -6; s.bands[0] = 0.75f; s.bands[1] = 0.2f; s.bands[2] = 0.05f; s.centroidHz = 90; }
                else if (t.role == "chords") { s.levelDb = -20; s.peakDb = -10; s.bands[0] = 0.2f; s.bands[1] = 0.6f; s.bands[2] = 0.2f; s.centroidHz = 900; }
                else if (t.role == "lead") { s.levelDb = -12; s.peakDb = -5; s.bands[0] = 0.15f; s.bands[1] = 0.5f; s.bands[2] = 0.35f; s.centroidHz = 2200; }
                else if (t.role == "pad") { s.levelDb = -26; s.peakDb = -14; s.bands[0] = 0.25f; s.bands[1] = 0.5f; s.bands[2] = 0.25f; s.centroidHz = 1200; }
                else { s.levelDb = -16; s.peakDb = -7; s.centroidHz = 1000; }
                states.push_back(s);
            }
            sl::AiMasterState master; master.peakDb = -8.0; master.clipping = false;
            ai.config.engine = "v0"; ai.config.mode = "suggest"; ai.config.deadbandDb = 0.5; ai.config.stepDb = 1.5;
            auto decV0 = ai.decide(states, master);
            log(decV0.ok && decV0.engineUsed == "v0", "V0 决策：engine=" + decV0.engineUsed + " 候选动作=" + juce::String((int)decV0.actions.size()) + " 耗时=" + juce::String(decV0.modelMs, 2) + "ms");

            auto makeRulesPadTest = [&](double padLevel, double padTrim, bool padAiLock) {
                sl::AiMixer m;
                m.config.engine = "rules"; m.config.mode = "control";
                m.config.deadbandDb = 0.5; m.config.stepDb = 1.5; m.config.maxTrimDb = 6.0;
                auto st = states;
                juce::String padId;
                for (auto& s : st) if (s.role == "pad") { s.levelDb = padLevel; s.aiTrimDb = padTrim; s.aiLocked = padAiLock; padId = s.id; }
                sl::AiDecision d = m.decide(st, master);
                for (auto& a : d.actions) if (a.trackId == padId) return a;
                return sl::AiAction{};
            };
            {
                sl::AiMixer m; m.config.engine = "rules"; m.config.mode = "suggest"; m.config.deadbandDb = 0.5; m.config.stepDb = 1.5;
                auto st = states;
                juce::String padId;
                for (auto& s : st) if (s.role == "pad") { s.levelDb = -40; padId = s.id; }
                auto d = m.decide(st, master);
                bool found = false; double delta = 0;
                for (auto& a : d.actions) if (a.trackId == padId) { found = true; delta = a.deltaDb; }
                log(found && delta > 0.5, "规则引擎：铺底电平过低时建议提升 delta=" + juce::String(delta, 1) + " dB");
            }
            auto stepA = makeRulesPadTest(-40, 0.0, false);
            auto clampA = makeRulesPadTest(-40, 5.8, false);
            log(std::abs(stepA.deltaDb - 1.5) < 0.02, "规则引擎：铺底 -40 dB 建议提升 " + juce::String(stepA.deltaDb, 1) + " dB");
            log(std::abs(clampA.newTrimDb - 6.0) < 0.02 && std::abs(clampA.deltaDb - 0.2) < 0.02 && clampA.status == "clamped",
                "硬规则-累计上限：当前 +5.8 dB 只允许再升 0.2 dB 到 +6.0，status=" + clampA.status + " delta=" + juce::String(clampA.deltaDb, 2));
            {
                sl::AiMixer m; m.config.engine = "rules"; m.config.mode = "control"; m.config.deadbandDb = 0.5; m.config.stepDb = 1.5;
                auto st = states;
                juce::String padId;
                for (auto& s : st) if (s.role == "pad") { s.levelDb = -40; s.aiLocked = true; padId = s.id; }
                auto d = m.decide(st, master);
                bool anyAct = false;
                for (auto& a : d.actions) if (a.trackId == padId) anyAct = true;
                log(!anyAct, "硬规则-AI锁定：已锁定铺底轨不产生任何调整动作（完全跳过）");
            }
            {
                sl::AiMixer m; m.loadV0(modelsDir.getChildFile("mix_v0.json"));
                m.config.engine = "v0"; m.config.mode = "control"; m.config.stepDb = 0.5; m.config.deadbandDb = 0.3; m.config.confidenceMin = 0.0;
                auto d = m.decide(states, master);
                bool anyTrack = false, okStep = true, sawClamp = false; double maxAbs = 0.0, maxReq = 0.0; juce::String stt;
                for (auto& a : d.actions)
                {
                    if (a.target != "track") continue;
                    anyTrack = true;
                    maxAbs = juce::jmax(maxAbs, std::abs(a.deltaDb));
                    maxReq = juce::jmax(maxReq, std::abs(a.requestedDb));
                    if (std::abs(a.deltaDb) > 0.501) okStep = false;
                    if (a.reason.contains("单步上限")) { sawClamp = true; stt = a.status; }
                }
                log(anyTrack && okStep && sawClamp, "硬规则-单步上限：stepDb=0.5 时最大请求 " + juce::String(maxReq, 2) + " dB，实际最大 " + juce::String(maxAbs, 2) + " dB，status=" + stt);
            }
            {
                sl::AiMixer m; m.config.engine = "rules"; m.config.mode = "control";
                sl::AiMasterState clipM; clipM.peakDb = -0.1; clipM.clipping = true;
                auto d = m.decide(states, clipM);
                bool okClip = false; double md = 0, mt = 0;
                for (auto& a : d.actions) if (a.target == "master") { okClip = a.deltaDb < 0 && a.newTrimDb >= -2.01; md = a.deltaDb; mt = a.newTrimDb; }
                log(okClip, "硬规则-削波保护：master 建议 " + juce::String(md, 2) + " dB，总线累计偏移=" + juce::String(mt, 2) + " dB");
            }

            // 6) VST3 缓存与 MIDI 硬件枚举
            sl::VstHost vhost;
            auto allPlugins = vhost.getPlugins(false);
            auto instPlugins = vhost.getPlugins(true);
            juce::String instNames;
            for (auto& d : instPlugins) { if (instNames.isNotEmpty()) instNames << " / "; instNames << d.name; }
            log(allPlugins.size() >= 20, "VST3 插件缓存：共 " + juce::String((int)allPlugins.size()) + " 个，其中音色插件 " + juce::String((int)instPlugins.size()) + " 个：" + instNames);
            juce::StringArray inNames, outNames;
            for (auto& d : juce::MidiInput::getAvailableDevices()) inNames.add(d.name);
            for (auto& d : juce::MidiOutput::getAvailableDevices()) outNames.add(d.name);
            log(inNames.size() > 0, "USB/系统 MIDI 输入设备 " + juce::String(inNames.size()) + " 个：" + inNames.joinIntoString(" | "));
            log(outNames.size() > 0, "MIDI 输出设备 " + juce::String(outNames.size()) + " 个：" + outNames.joinIntoString(" | "));
            auto isLp = [](const juce::String& n) {
                const auto s = n.toLowerCase();
                return s.contains("launchpad") || s.contains("lppromk3") || s.contains("lpx") || s.contains("lp pro");
            };
            int lpIns = 0, lpOuts = 0;
            for (auto& n : inNames) if (isLp(n)) ++lpIns;
            for (auto& n : outNames) if (isLp(n)) ++lpOuts;
            log(lpIns >= 2 && lpOuts >= 2, "识别到 Launchpad 系列：输入 " + juce::String(lpIns) + " 个 / 输出 " + juce::String(lpOuts) + " 个");
            {
                sl::AudioEngine eng(store, vhost);
                eng.rebuild(p);
                eng.stopPlayback();
                const float idlePeak = eng.renderStoppedProbe(512);
                log(idlePeak <= 1e-6f, "停止/空闲状态输出静音（无重复残片噪声）：peak=" + juce::String(idlePeak, 6));
                sl::MidiControl mc(eng);
                const int openedIn = mc.openAllInputs();
                const int lpOpened = mc.getLaunchpadInputCount();
                log(openedIn == inNames.size() && openedIn >= 2 && lpOpened >= 2,
                    "实际打开 MIDI 输入：" + juce::String(openedIn) + " 个，其中 Launchpad " + juce::String(lpOpened) + " 个");
                mc.closeAll();
            }
        }
        catch (const std::exception& e)
        {
            log(false, juce::String("自检异常：") + juce::String::fromUTF8(e.what()));
        }
        catch (...)
        {
            log(false, "自检未知异常");
        }
        lines.add(juce::String("RESULT=") + (fails == 0 ? "PASS" : "FAIL") + " fails=" + juce::String(fails));
        logFile.getParentDirectory().createDirectory();
        logFile.replaceWithText(lines.joinIntoString("\n"));
        quit();
        return true;
    }

    // 独立子进程插件预检：--probe-plugin <名称或ID> <结果文件>
    bool runProbePlugin(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        const int idx = args.indexOf("--probe-plugin");
        if (idx < 0 || idx + 2 >= args.size()) return false;
        const juce::String wanted = args[idx + 1].unquoted();
        const juce::File outFile(args[idx + 2].unquoted());
        const double probeSr = args.size() > idx + 3 && args[idx + 3].getDoubleValue() > 1000.0 ? args[idx + 3].getDoubleValue() : 48000.0;
        const int probeBlock = args.size() > idx + 4 && args[idx + 4].getIntValue() > 15 ? args[idx + 4].getIntValue() : 512;
        const juce::String probeMode = args.size() > idx + 5 ? args[idx + 5] : juce::String();
        if (args.contains("async_mode"))
        {
            const auto cmd2 = commandLine.replace("async_mode", "");
            juce::MessageManager::callAsync([this, cmd2] { runProbePlugin(cmd2); });
            return true;
        }

        auto vst = std::make_shared<sl::VstHost>();
        juce::String err, result = "PROBE_FAIL not_found";
        auto all = vst->getPlugins(false);
        juce::PluginDescription chosen;
        bool found = false;
        for (auto& d : all)
            if (d.name == wanted || d.createIdentifierString() == wanted || d.fileOrIdentifier == wanted) { chosen = d; found = true; break; }
        if (!found)
        {
            outFile.replaceWithText(result);
        }
        else
        {
            auto inst = vst->createInstance(chosen, probeSr, probeBlock, err);
            if (inst == nullptr)
            {
                outFile.replaceWithText("PROBE_FAIL load " + err);
            }
            else
            {
                auto head = std::make_shared<SimpleTestPlayHead>();
                inst->setPlayHead(head.get());
                inst->prepareToPlay(probeSr, probeBlock);
                outFile.replaceWithText("STAGE prepared");
                float peakOut = 0.0f;
                auto runProcess = [&]()
                {
                    juce::AudioBuffer<float> buf(2, probeBlock);
                    juce::MidiBuffer mb;
                    float peak = 0.0f;
                    for (int block = 0; block < 8; ++block)
                    {
                        buf.clear();
                        mb.clear();
                        if (block == 1) mb.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)100), 0);
                        if (block == 6) mb.addEvent(juce::MidiMessage::noteOff(1, 60), 0);
                        head->ppq = block * 0.5;
                        inst->processBlock(buf, mb);
                        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                            peak = juce::jmax(peak, buf.getMagnitude(ch, 0, buf.getNumSamples()));
                    }
                    peakOut = peak;
                };
                if (probeMode == "sta" || probeMode == "mta")
                {
                    std::thread t([&]() {
                        CoInitializeEx(nullptr, probeMode == "sta" ? COINIT_APARTMENTTHREADED : COINIT_MULTITHREADED);
                        runProcess();
                        CoUninitialize();
                    });
                    t.join();
                }
                else if (probeMode == "thread")
                {
                    std::thread t(runProcess);
                    t.join();
                }
                else
                {
                    runProcess();
                }
                float peak = peakOut;
                inst->releaseResources();
                outFile.replaceWithText("PROBE_OK peak=" + juce::String(peak, 4) + " sr=" + juce::String(probeSr, 0) + " block=" + juce::String(probeBlock) + " mode=" + probeMode);
            }
        }
        juce::MessageManager::callAsync([] { if (auto* app = juce::JUCEApplication::getInstance()) app->quit(); });
        return true;
    }

    // VSTi 音色插件独立测试：--selftest-vsti <插件名> <logFile>
    // 流程模拟真实宿主：加载 → 设置走带信息(PlayHead) → 先处理 MIDI 块 → 再打开编辑器 → 继续处理
    bool runTestVsti(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        int idx = args.indexOf("--selftest-vsti");
        if (idx < 0 || idx + 2 >= args.size()) return false;
        const juce::String wanted = args[idx + 1].unquoted();
        juce::File logFile(args[idx + 2].unquoted());

        juce::MessageManager::callAsync([wanted, logFile]() {
            auto writeDone = [&](const juce::String& text)
            {
                logFile.getParentDirectory().createDirectory();
                logFile.replaceWithText(text);
                if (auto* app = juce::JUCEApplication::getInstance()) app->quit();
            };
            auto vst = std::make_shared<sl::VstHost>();
            auto insts = vst->getPlugins(false);
            juce::PluginDescription chosen;
            bool found = false;
            for (auto& d : insts) if (d.name == wanted) { chosen = d; found = true; break; }
            if (!found) { writeDone("[FAIL] 未找到音色插件：" + wanted + "\nRESULT=FAIL"); return; }

            juce::String err;
            auto created = vst->createInstance(chosen, 48000.0, 512, err);
            if (created == nullptr) { writeDone("[FAIL] 加载失败：" + wanted + " err=" + err + "\nRESULT=FAIL"); return; }
            auto head = std::make_shared<SimpleTestPlayHead>();
            created->setPlayHead(head.get());
            created->prepareToPlay(48000.0, 512);
            logFile.replaceWithText("STAGE prepared");

            juce::StringArray lines;
            bool pass = false;
            try
            {
                juce::AudioBuffer<float> buf(2, 512);
                juce::MidiBuffer mb;
                float peak = 0.0f;
                for (int block = 0; block < 8; ++block)
                {
                    logFile.replaceWithText("STAGE block " + juce::String(block));
                    buf.clear();
                    mb.clear();
                    if (block == 1) mb.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)100), 0);
                    if (block == 6) mb.addEvent(juce::MidiMessage::noteOff(1, 60), 0);
                    head->ppq = block * 0.5;
                    created->processBlock(buf, mb);
                    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                        peak = juce::jmax(peak, buf.getMagnitude(ch, 0, buf.getNumSamples()));
                }
                logFile.replaceWithText("STAGE block8 peak=" + juce::String(peak, 4));
                std::unique_ptr<juce::AudioProcessorEditor> editor(created->createEditorIfNeeded());
                logFile.replaceWithText("STAGE editor=" + juce::String(editor != nullptr ? "yes" : "no"));
                float peak2 = 0.0f;
                for (int block = 8; block < 14; ++block)
                {
                    buf.clear();
                    mb.clear();
                    head->ppq = block * 0.5;
                    created->processBlock(buf, mb);
                    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                        peak2 = juce::jmax(peak2, buf.getMagnitude(ch, 0, buf.getNumSamples()));
                }
                logFile.replaceWithText("STAGE block14 peak=" + juce::String(peak2, 4));
                created->releaseResources();
                pass = true;
                lines.add(juce::String("[PASS] VSTi 加载、处理 MIDI、打开编辑器：") + wanted
                          + "，前 8 块峰值=" + juce::String(peak, 4)
                          + "，开编辑器后再处理 6 块峰值=" + juce::String(peak2, 4)
                          + "，编辑器=" + (editor != nullptr ? "已创建" : "无界面"));
            }
            catch (const std::exception& e) { lines.add(juce::String("[FAIL] 异常：") + juce::String::fromUTF8(e.what())); }
            catch (...) { lines.add("[FAIL] 未知异常"); }
            lines.add(pass ? "RESULT=PASS" : "RESULT=FAIL");
            writeDone(lines.joinIntoString("\n"));
        });
        return true;
    }

    // 独立工作进程：--dj-remix-worker <job.json> <events.jsonl> <result.json>
    // DJ Remix 在独立进程中执行，主界面通过事件流驱动连续的阻断式状态弹窗；
    // 用户取消时主进程直接 TerminateProcess 本进程，ONNX 推理线程随进程立即结束。
    bool runDjRemixWorker(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        const int idx = args.indexOf("--dj-remix-worker");
        if (idx < 0 || idx + 3 >= args.size()) return false;
        const juce::File jobFile(args[idx + 1].unquoted());
        const juce::File eventFile(args[idx + 2].unquoted());
        const juce::File resultFile(args[idx + 3].unquoted());

        auto writeResult = [&](juce::DynamicObject& o)
        {
            resultFile.getParentDirectory().createDirectory();
            // 注意：var(&o) 会接管并释放引用计数对象，绝不能对栈上的 DynamicObject 使用；
            // 这里克隆到堆上再交给 var 序列化，避免退出时 delete 栈内存导致堆损坏。
            auto* clone = new juce::DynamicObject();
            clone->getProperties() = o.getProperties();
            const auto jsonText = juce::JSON::toString(juce::var(clone), true);
            juce::File tmp = resultFile.getSiblingFile(resultFile.getFileName() + ".tmp");
            tmp.replaceWithText(jsonText);
            if (resultFile.existsAsFile()) resultFile.deleteFile();
            if (!tmp.moveFileTo(resultFile))
            {
                // 某些句柄/杀软占用下重命名可能失败，兜底直接写入结果文件
                resultFile.replaceWithText(jsonText);
                tmp.deleteFile();
            }
        };

        juce::DynamicObject failObj;
        failObj.setProperty("ok", false);
        try
        {
            const auto jobVar = juce::JSON::parse(jobFile.loadFileAsString());
            auto* job = jobVar.getDynamicObject();
            if (job == nullptr) { failObj.setProperty("error", "无法解析任务文件"); writeResult(failObj); quit(); return true; }
            auto getStr = [&](const char* n) { return job->hasProperty(n) ? job->getProperty(n).toString() : juce::String(); };
            auto getBool = [&](const char* n, bool def) { return job->hasProperty(n) ? (bool)job->getProperty(n) : def; };
            const juce::File sourceFile(getStr("sourceWav"));
            const juce::String sourceName = getStr("sourceName");
            const juce::String preset = getStr("preset");
            const juce::File outputDir(getStr("outputDir"));
            const juce::File logDir(getStr("logDir"));
            const juce::File workDataDir(getStr("workDataDir"));
            if (!sourceFile.existsAsFile()) { failObj.setProperty("error", "源音频文件不存在：" + sourceFile.getFullPathName()); writeResult(failObj); quit(); return true; }
            if (workDataDir.getFullPathName().isEmpty()) { failObj.setProperty("error", "缺少工作目录"); writeResult(failObj); quit(); return true; }
            workDataDir.createDirectory();
#ifdef _WIN32
            _putenv_s("SHENGLAN_DATA", workDataDir.getFullPathName().toRawUTF8());
#else
            setenv("SHENGLAN_DATA", workDataDir.getFullPathName().toRawUTF8(), 1);
#endif
            eventFile.getParentDirectory().createDirectory();
            eventFile.deleteFile();
            auto evStream = std::make_unique<juce::FileOutputStream>(eventFile);
            if (!evStream->openedOk()) { failObj.setProperty("error", "无法创建事件流文件"); writeResult(failObj); quit(); return true; }

            juce::AudioFormatManager fm;
            fm.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(sourceFile));
            if (reader == nullptr || reader->lengthInSamples <= 0)
            {
                failObj.setProperty("error", "无法读取源音频格式：" + sourceFile.getFileName());
                writeResult(failObj); quit(); return true;
            }
            const int sr = (int)reader->sampleRate;
            const int len = (int)reader->lengthInSamples;
            juce::AudioBuffer<float> raw((int)juce::jmax(1, (int)reader->numChannels), len);
            reader->read(&raw, 0, len, 0, true, true);
            juce::AudioBuffer<float> stereo(2, len);
            stereo.clear();
            stereo.copyFrom(0, 0, raw, 0, 0, len);
            stereo.copyFrom(1, 0, raw, raw.getNumChannels() > 1 ? 1 : 0, 0, len);

            sl::ProjectStore store;
            const auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
            sl::NeuralProcessor neural(exeDir.getChildFile("models"));
            sl::RemixRequest req;
            req.source = std::move(stereo);
            req.sampleRate = sr;
            req.sourceName = sourceName.isNotEmpty() ? sourceName : sourceFile.getFileNameWithoutExtension();
            req.preset = preset.isNotEmpty() ? preset : juce::String("standard");
            req.keepReference = getBool("keepReference", true);
            req.addDrumLayer = getBool("addDrumLayer", true);
            req.refineWhisper = getBool("refineWhisper", false);
            req.useGpu = getBool("useGpu", false);
            req.useSpecialistModel = getBool("useSpecialistModel", true);
            req.useStemCache = getBool("useStemCache", true);
            req.cacheDir = juce::File(getStr("cacheDir"));
            req.outputDir = outputDir; req.logDir = logDir;

            auto evOut = evStream.get();
            auto res = sl::runDjRemix(req, store, neural, [evOut](const sl::RemixEvent& e)
            {
                auto* o = new juce::DynamicObject();
                o->setProperty("step", e.step);
                o->setProperty("stepCount", e.stepCount);
                o->setProperty("stepProgress", (double)e.stepProgress);
                o->setProperty("overallProgress", (double)e.overallProgress);
                o->setProperty("title", e.title);
                o->setProperty("detail", e.detail);
                o->setProperty("logLine", e.logLine);
                o->setProperty("level", e.level);
                o->setProperty("elapsedSec", e.elapsedSec);
                // 事件流必须是「一行一个 JSON 对象」：主进程逐行增量解析，实时驱动阻断式阶段弹窗。
                // 注意：JSON::toString 第二参数为 allOnOneLine，必须传 true；且 writeText 的 lineEndings
                // 参数只替换文本内换行、不会追加换行，因此必须手动拼上 "\n"。
                evOut->writeText(juce::JSON::toString(juce::var(o), true) + "\n", false, false, "\n");
                evOut->flush();
            });

            juce::DynamicObject o;
            o.setProperty("ok", res.ok);
            o.setProperty("cancelled", res.cancelled);
            o.setProperty("error", res.error);
            o.setProperty("title", res.title);
            o.setProperty("summary", res.summary);
            o.setProperty("diagnostics", res.diagnostics);
            o.setProperty("bpm", res.bpm);
            o.setProperty("bpmConfidence", (double)res.bpmConfidence);
            o.setProperty("durationSec", res.durationSec);
            o.setProperty("trackCount", res.trackCount);
            o.setProperty("clipCount", res.clipCount);
            o.setProperty("projectFile", res.projectFile.getFullPathName());
            o.setProperty("logFile", res.logFile.getFullPathName());
            o.setProperty("planFile", res.planFile.getFullPathName());
            o.setProperty("preset", res.preset);
            o.setProperty("specialistUsed", res.specialistUsed);
            o.setProperty("specialistSummary", res.specialistSummary);
            writeResult(o);
        }
        catch (const std::exception& e)
        {
            failObj.setProperty("error", juce::String("工作进程异常：") + juce::String::fromUTF8(e.what()));
            writeResult(failObj);
        }
        catch (...)
        {
            failObj.setProperty("error", "工作进程未知异常");
            writeResult(failObj);
        }
        quit();
        return true;
    }

    // 内置音色生成库试听/指标：--debug-soundbank <outDir> <tag> [budgetMs] [--stems]
    bool runDebugSoundbank(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        const int idx = args.indexOf("--debug-soundbank");
        if (idx < 0 || idx + 2 >= args.size()) return false;
        const juce::File outDir(args[idx + 1].unquoted());
        outDir.createDirectory();
        const juce::String tag = args[idx + 2].unquoted();
        int budgetMs = 1200;
        bool exportStems = false;
        juce::String onlyId;
        for (int i = idx + 3; i < args.size(); ++i)
        {
            if (args[i] == "--stems") exportStems = true;
            else if (args[i] == "--only" && i + 1 < args.size()) onlyId = args[++i];
            else if (args[i].containsOnly("0123456789")) budgetMs = args[i].getIntValue();
        }
        struct CaseDef { const char* id; const char* style; const char* key; double bpm; int bars; int seed; };
        const CaseDef cases[] = {
            { "lofi_c_minor", "lofi", "C minor", 92.0, 8, 101 },
            { "synthwave_a_minor", "synthwave", "A minor", 108.0, 8, 202 },
            { "house_g_minor", "house", "G minor", 122.0, 8, 303 },
            { "pop_f_major", "pop", "F major", 104.0, 8, 404 },
            { "cinematic_d_minor", "cinematic", "D minor", 86.0, 8, 505 },
            { "ambient_e_major", "ambient", "E major", 72.0, 8, 606 }
        };
        auto writeWav = [](const juce::File& f, const juce::AudioBuffer<float>& b, double sr) -> bool
        {
            f.deleteFile();
            std::unique_ptr<juce::OutputStream> stream(new juce::FileOutputStream(f));
            if (!static_cast<juce::FileOutputStream*>(stream.get())->openedOk()) return false;
            juce::WavAudioFormat wav;
            auto opts = juce::AudioFormatWriterOptions().withSampleRate(sr).withNumChannels(juce::jmax(1, b.getNumChannels())).withBitsPerSample(24);
            auto writer = wav.createWriterFor(stream, opts);
            if (writer == nullptr) return false;
            writer->writeFromAudioSampleBuffer(b, 0, b.getNumSamples());
            writer.reset();
            return true;
        };
        auto keyScale = [](const juce::String& key, int& root, bool& minor)
        {
            const auto low = key.trim().toLowerCase();
            root = 0; minor = true;
            static const char* names[] = { "c", "c#", "d", "d#", "e", "f", "f#", "g", "g#", "a", "a#", "b" };
            for (int i = 0; i < 12; ++i)
            {
                juce::String n(names[i]);
                if (low.startsWith(n + " ") || low == n) { root = i; break; }
            }
            if (low.startsWith("db")) root = 1;
            if (low.startsWith("eb")) root = 3;
            if (low.startsWith("gb")) root = 6;
            if (low.startsWith("ab")) root = 8;
            if (low.startsWith("bb")) root = 10;
            minor = low.contains("min") || low.contains("小调") || low.contains("m ") || low.endsWith("m");
            if (low.contains("major") || low.contains("大调")) minor = false;
        };
        auto analyze = [&](const sl::ComposeResult& res, double bpm, double elapsedMs, int selectedCand, double engineScore)
        {
            const int n = res.stems.empty() ? 0 : res.stems[0].buffer.getNumSamples();
            if (n <= 0) return juce::String();
            float peak = 0.0, sumSq = 0.0; int clip = 0;
            juce::AudioBuffer<float> mix(2, n); mix.clear();
            const float gains[] = { 0.85f, 0.80f, 0.70f, 0.62f, 0.55f, 0.6f };
            for (int s = 0; s < (int)res.stems.size(); ++s)
            {
                const auto& src = res.stems[(size_t)s].buffer;
                const float g = gains[juce::jmin(s, 5)];
                for (int ch = 0; ch < 2; ++ch)
                {
                    const auto* in = src.getReadPointer(juce::jmin(ch, src.getNumChannels() - 1));
                    auto* out = mix.getWritePointer(ch);
                    for (int i = 0; i < n; ++i) out[i] += in[i] * g;
                }
            }
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < n; ++i)
                {
                    const float v = mix.getReadPointer(ch)[i];
                    peak = juce::jmax(peak, std::abs(v));
                    sumSq += v * v;
                    if (std::abs(v) >= 0.999f) ++clip;
                }
            if (peak > 1e-6f) mix.applyGain(0.891f / peak);
            const auto file = outDir.getChildFile(tag + "_" + juce::String(res.key).replaceCharacters(" #", "__") + "_" + res.style + ".wav");
            writeWav(file, mix, res.sampleRate);
            peak = 0.0f; sumSq = 0.0; clip = 0; float sideSq = 0.0f, midSq = 0.0f;
            const auto* ml = mix.getReadPointer(0); const auto* mr = mix.getReadPointer(1);
            for (int i = 0; i < n; ++i)
            {
                const float l = ml[i], r = mr[i];
                const float m = 0.5f * (l + r), sd = 0.5f * (l - r);
                peak = juce::jmax(peak, juce::jmax(std::abs(l), std::abs(r)));
                sumSq += (double)(l * l + r * r) * 0.5;
                midSq += m * m; sideSq += sd * sd;
                if (std::abs(l) >= 0.999f || std::abs(r) >= 0.999f) ++clip;
                if (std::abs(l) + std::abs(r) < 1e-4f) ++clip; // silence counter reused below
            }
            const float rms = (float)std::sqrt(sumSq / (double)n);
            const float peakDb = 20.0f * std::log10(juce::jmax(1e-6f, peak));
            const float rmsDb = 20.0f * std::log10(juce::jmax(1e-6f, rms));
            // 和声/调内能量占比：只分析有音高的分轨（lead+chords+pad），用 Goertzel 计算 chroma
            std::vector<float> tonal((size_t)n, 0.0f);
            for (int s = 0; s < (int)res.stems.size(); ++s)
            {
                const auto& role = res.stems[(size_t)s].role;
                const float g = role == "lead" ? 1.0f : role == "chords" ? 0.8f : role == "pad" ? 0.45f : role == "bass" ? 0.35f : 0.0f;
                if (g <= 0.0f) continue;
                const auto& src = res.stems[(size_t)s].buffer;
                const auto* a = src.getReadPointer(0); const auto* b = src.getReadPointer(src.getNumChannels() > 1 ? 1 : 0);
                for (int i = 0; i < n; ++i) tonal[(size_t)i] += g * 0.5f * (a[i] + b[i]);
            }
            const int win = 8192;
            const int frames = juce::jlimit(4, 24, n / 40960 + 4);
            double chroma[12] = { 0 }; double totalTone = 0.0; double outOfKey = 0.0;
            int kroot = 0; bool kminor = true; keyScale(res.key, kroot, kminor);
            int scaleMask = 0;
            static const int majorScale[7] = { 0, 2, 4, 5, 7, 9, 11 };
            static const int minorScale[7] = { 0, 2, 3, 5, 7, 8, 10 };
            for (int d = 0; d < 7; ++d) scaleMask |= 1 << ((kroot + (kminor ? minorScale[d] : majorScale[d])) % 12);
            for (int f = 0; f < frames; ++f)
            {
                const int start = (int)((double)f * (double)(n - win) / (double)juce::jmax(1, frames - 1));
                for (int m = 48; m <= 83; ++m)
                {
                    const double freq = 440.0 * std::pow(2.0, (m - 69) / 12.0);
                    const double w = 2.0 * juce::MathConstants<double>::pi * freq / res.sampleRate;
                    const double coeff = 2.0 * std::cos(w);
                    double s1 = 0.0, s2 = 0.0;
                    for (int i = 0; i < win; ++i)
                    {
                        const double hann = 0.5 - 0.5 * std::cos(2.0 * juce::MathConstants<double>::pi * i / (win - 1));
                        const double s = tonal[(size_t)(start + i)] * hann + coeff * s1 - s2;
                        s2 = s1; s1 = s;
                    }
                    const double p = s1 * s1 + s2 * s2 - coeff * s1 * s2;
                    chroma[m % 12] += p;
                    totalTone += p;
                    if (scaleMask & (1 << (m % 12))) outOfKey += p;
                }
            }
            double entropy = 0.0;
            for (int p = 0; p < 12; ++p)
            {
                const double prob = chroma[p] / juce::jmax(1e-12, totalTone);
                if (prob > 1e-9) entropy -= prob * std::log(prob);
            }
            entropy /= std::log(12.0);
            // 小节 RMS 波动
            const double barSamples = (60.0 / juce::jmax(20.0, bpm)) * 4.0 * res.sampleRate;
            double barMin = 1e9, barMax = -1e9, barMean = 0.0; int bars = 0;
            for (int i = 0; i < n; i += (int)juce::jmax(1.0, barSamples))
            {
                const int len = juce::jmin((int)barSamples, n - i);
                if (len <= 0) break;
                const double r = mix.getRMSLevel(0, i, len);
                barMin = juce::jmin(barMin, r); barMax = juce::jmax(barMax, r); barMean += r; ++bars;
            }
            barMean /= juce::jmax(1, bars);
            const double barSpreadDb = 20.0 * std::log10(juce::jmax(1e-5, barMax) / juce::jmax(1e-5, barMin));
            const double inKey = outOfKey / juce::jmax(1e-12, totalTone); // 上面累加的是调内音高能量
            const double sideRatio = std::sqrt(sideSq / juce::jmax(1e-9f, midSq));
            juce::String row;
            row << res.style << "\t" << res.key << "\t" << juce::String(res.bpm, 1) << "\t" << res.bars << "\t"
                << (int)(n / res.sampleRate) << "\t" << juce::String(elapsedMs, 0) << "\t"
                << juce::String(selectedCand) << "\t" << juce::String(engineScore, 3) << "\t"
                << juce::String(peakDb, 2) << "\t" << juce::String(rmsDb, 2) << "\t"
                << juce::String(peakDb - rmsDb, 2) << "\t" << juce::String(inKey * 100.0, 2) << "\t"
                << juce::String(entropy, 3) << "\t" << juce::String(barSpreadDb, 2) << "\t"
                << juce::String(sideRatio, 3) << "\t" << file.getFileName();
            juce::Logger::writeToLog(juce::String("SOUNDBANK_ROW\t") + row);
            return row;
        };
        const auto logFile = outDir.getChildFile("metrics_" + tag + ".tsv");
        const auto selectFile = outDir.getChildFile("selection_" + tag + ".tsv");
        juce::String out;
        out << "tag\tfile\tstyle\tkey\tbpm\tbars\tdurationSec\telapsedMs\tselectedCandidate\tengineScore\tpeakDb\trmsDb\tcrestDb\tinKeyPct\tchromaEntropy\tbarSpreadDb\tsideRatio\twav\n";
        juce::String selOut = "file\tstyle\tkey\tcandidatesEvaluated\tcandidatesRendered\tselectedCandidate\tqualityScore\telapsedMs\n";
        for (const auto& c : cases)
        {
            if (onlyId.isNotEmpty() && onlyId != c.id) continue;
            sl::ComposeRequest req;
            req.prompt = juce::String("audition ") + c.id;
            req.style = c.style; req.key = c.key; req.bpm = c.bpm; req.bars = c.bars; req.seed = c.seed;
            req.budgetMs = budgetMs;
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            auto res = sl::composeLocalMusic(req, 48000, {});
            const auto t1 = juce::Time::getMillisecondCounterHiRes();
            const double elapsed = t1 - t0;
            const auto row = analyze(res, c.bpm, elapsed, res.selectedCandidate, res.qualityScore);
            out << tag << "\t" << c.id << "\t" << row << "\n";
            selOut << c.id << "\t" << res.style << "\t" << res.key << "\t" << res.candidatesEvaluated << "\t"
                   << res.candidatesRendered << "\t" << res.selectedCandidate << "\t" << juce::String(res.qualityScore, 2)
                   << "\t" << juce::String(elapsed, 1) << "\n";
            if (exportStems && res.ok)
            {
                const auto stemDir = outDir.getChildFile("stems_" + tag);
                stemDir.createDirectory();
                for (const auto& st : res.stems)
                    writeWav(stemDir.getChildFile(juce::String(c.id) + "_" + st.role + ".wav"), st.buffer, res.sampleRate);
            }
        }
        logFile.replaceWithText(out);
        selectFile.replaceWithText(selOut);
        quit();
        return true;
    }

    // 开发期命令行自检：--debug-remix-analysis <wav> <out.txt> [maxSec]
    //                  --debug-remix <wav> <outDir> [preset] [maxSec]
    bool runDebugRemix(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        const bool analysisOnly = commandLine.contains("--debug-remix-analysis");
        const int idx = args.indexOf(analysisOnly ? "--debug-remix-analysis" : "--debug-remix");
        if (idx < 0 || idx + 2 >= args.size()) return false;
        const juce::File wav(args[idx + 1].unquoted());
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(wav));
        if (reader == nullptr) { quit(); return true; }
        const int sr = (int)reader->sampleRate;
        juce::AudioBuffer<float> buf(2, (int)reader->lengthInSamples);
        buf.clear();
        reader->read(&buf, 0, buf.getNumSamples(), 0, true, true);
        if (reader->numChannels < 2) buf.copyFrom(1, 0, buf, 0, 0, buf.getNumSamples());
        const auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();

        if (analysisOnly)
        {
            const juce::File out(args[idx + 2].unquoted());
            const double maxSec = args.size() > idx + 3 ? args[idx + 3].getDoubleValue() : 0.0;
            const auto a = sl::analyzeRemixBeats(buf, sr, maxSec);
            juce::String t;
            t << "ok=" << (int)a.ok << "\n";
            t << "bpm=" << juce::String(a.bpm, 2) << "\n";
            t << "confidence=" << juce::String(a.confidence, 3) << "\n";
            t << "beatOffsetSec=" << juce::String(a.beatOffsetSec, 4) << "\n";
            t << "bars=" << a.bars << "\n";
            t << "peakWindowStartBar=" << a.peakWindowStartBar << "\n";
            t << "peakBarEnergy=" << juce::String(a.peakBarEnergy, 3) << "\n";
            t << "durationSec=" << juce::String(a.durationSec, 2) << "\n";
            out.getParentDirectory().createDirectory();
            out.replaceWithText(t);
            quit();
            return true;
        }

        const juce::File outDir(args[idx + 2].unquoted());
        outDir.createDirectory();
        const juce::String preset = args.size() > idx + 3 ? args[idx + 3] : juce::String("standard");
        const double maxSec = args.size() > idx + 4 ? args[idx + 4].getDoubleValue() : 0.0;
        sl::ProjectStore store;
        sl::NeuralProcessor neural(exeDir.getChildFile("models"));
        sl::RemixRequest req;
        req.source = buf; req.sampleRate = sr; req.sourceName = wav.getFileNameWithoutExtension();
        req.preset = preset; req.outputDir = outDir; req.logDir = outDir.getChildFile("logs");
        req.maxSeconds = maxSec;
        juce::StringArray lines;
        auto t0 = juce::Time::getMillisecondCounterHiRes();
        auto res = sl::runDjRemix(req, store, neural, [&](const sl::RemixEvent& e)
        {
            if (e.logLine.isNotEmpty()) lines.add(e.logLine);
        });
        lines.add("----- RESULT -----");
        lines.add(juce::String("ok=") + juce::String((int)res.ok) + " cancelled=" + juce::String((int)res.cancelled) + " err=" + res.error);
        lines.add("bpm=" + juce::String(res.bpm, 2) + " conf=" + juce::String(res.bpmConfidence, 3));
        lines.add("title=" + res.title);
        lines.add("summary=" + res.summary);
        lines.add("specialistUsed=" + juce::String((int)res.specialistUsed));
        lines.add("specialistSummary=" + res.specialistSummary);
        lines.add("sections=" + juce::String((int)res.sections.size()) + " tracks=" + juce::String(res.trackCount) + " clips=" + juce::String(res.clipCount));
        lines.add("project=" + res.projectFile.getFullPathName());
        lines.add("log=" + res.logFile.getFullPathName());
        lines.add("plan=" + res.planFile.getFullPathName());
        lines.add("diagnostics=" + res.diagnostics);
        lines.add("elapsedMs=" + juce::String(juce::Time::getMillisecondCounterHiRes() - t0, 0));
        outDir.getChildFile("debug_remix_result.txt").replaceWithText(lines.joinIntoString("\n"));
        quit();
        return true;
    }

    // 开发期命令行自检：--debug-stage-analysis <wav> <out.txt>
    bool runDebugStageAnalysis(const juce::String& commandLine)
    {
        auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
        args.removeEmptyStrings();
        const int idx = args.indexOf("--debug-stage-analysis");
        if (idx < 0 || idx + 2 >= args.size()) return false;
        sl::TrackClipRef ref;
        ref.file = juce::File(args[idx + 1].unquoted());
        ref.gain = 1.0;
        const auto res = sl::analyzeTrackAudio({ ref }, 120.0, true);
        juce::String t;
        t << "ok=" << (int)res.ok << "\n";
        t << "summary=" << res.summary << "\n";
        t << "durationSec=" << juce::String(res.durationSec, 2) << "\n";
        t << "bpm=" << juce::String(res.bpm, 2) << " conf=" << juce::String(res.bpmConfidence, 3) << "\n";
        t << "rmsDb=" << juce::String(res.rmsDb, 2) << " peakDb=" << juce::String(res.peakDb, 2) << "\n";
        t << "energy=" << juce::String(res.energy, 3) << " vocal=" << juce::String(res.vocalActivity, 3)
          << " brightness=" << juce::String(res.brightness, 3) << "\n";
        t << "error=" << res.error << "\n";
        juce::File out(args[idx + 2].unquoted());
        out.getParentDirectory().createDirectory();
        out.replaceWithText(t);
        quit();
        return true;
    }

    void initialise(const juce::String& commandLine) override
    {
        if (commandLine.contains("--debug-stage-analysis")
            && runDebugStageAnalysis(commandLine))
            return;
        if (commandLine.contains("--debug-shot"))
        {
            auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
            args.removeEmptyStrings();
            int idx = args.indexOf("--debug-shot");
            if (idx < 0 || idx + 1 >= args.size()) { quit(); return; }
            const juce::File outFile(args[idx + 1].unquoted());
            int delayMs = 1400;
            if (args.contains("--delay"))
            {
                const int di = args.indexOf("--delay");
                if (di >= 0 && di + 1 < args.size()) delayMs = juce::jlimit(0, 20000, args[di + 1].getIntValue());
            }
            mainWindow = std::make_unique<MainWindow>();
            juce::Timer::callAfterDelay(delayMs, [this, outFile]()
            {
                if (mainWindow != nullptr)
                {
                    if (auto* c = mainWindow->getContentComponent())
                    {
                        auto img = c->createComponentSnapshot(c->getLocalBounds(), true, 1.0f);
                        outFile.getParentDirectory().createDirectory();
                        outFile.deleteFile();
                        if (auto os = std::make_unique<juce::FileOutputStream>(outFile); os->openedOk())
                        {
                            juce::PNGImageFormat png;
                            png.writeImageToStream(img, *os);
                            os->flush();
                        }
                    }
                }
                quit();
            });
            return;
        }
        if (commandLine.contains("--debug-project-flow"))
        {
            auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
            args.removeEmptyStrings();
            int idx = args.indexOf("--debug-project-flow");
            if (idx < 0 || idx + 2 >= args.size()) { quit(); return; }
            const juce::File dir(args[idx + 1].unquoted());
            const juce::File logFile(args[idx + 2].unquoted());
            mainWindow = std::make_unique<MainWindow>();
            juce::Timer::callAfterDelay(900, [this, dir, logFile]()
            {
                juce::String out;
                try
                {
                    auto* m = mainWindow != nullptr ? dynamic_cast<sl::ui::MainComponent*>(mainWindow->getContentComponent()) : nullptr;
                    if (m != nullptr)
                    {
                        juce::String report;
                        const bool ok = m->runProjectFlowSmoke(dir, report);
                        out = juce::String(ok ? "RESULT=PASS\n" : "RESULT=FAIL\n") + report;
                    }
                    else out = "RESULT=FAIL\nno MainComponent";
                }
                catch (const std::exception& e) { out = juce::String("RESULT=FAIL\nEXCEPTION ") + juce::String::fromUTF8(e.what()); }
                catch (...) { out = "RESULT=FAIL\nEXCEPTION unknown"; }
                logFile.getParentDirectory().createDirectory();
                logFile.replaceWithText(out);
                quit();
            });
            return;
        }
        if (commandLine.contains("--debug-devicechain"))
        {
            auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
            args.removeEmptyStrings();
            int idx = args.indexOf("--debug-devicechain");
            if (idx < 0 || idx + 3 >= args.size()) { quit(); return; }
            const juce::String smallName = args[idx + 1].unquoted();
            const juce::String largeName = args[idx + 2].unquoted();
            const juce::File logFile(args[idx + 3].unquoted());
            mainWindow = std::make_unique<MainWindow>();
            juce::Timer::callAfterDelay(900, [this, smallName, largeName, logFile]()
            {
                juce::String out;
                try
                {
                    auto* m = mainWindow != nullptr ? dynamic_cast<sl::ui::MainComponent*>(mainWindow->getContentComponent()) : nullptr;
                    if (m != nullptr)
                    {
                        juce::String report;
                        const bool ok = m->runDeviceChainSmoke(smallName, largeName, report);
                        out = juce::String(ok ? "RESULT=PASS\n" : "RESULT=FAIL\n") + report;
                    }
                    else out = "RESULT=FAIL\nno MainComponent";
                }
                catch (const std::exception& e) { out = juce::String("RESULT=FAIL\nEXCEPTION ") + juce::String::fromUTF8(e.what()); }
                catch (...) { out = "RESULT=FAIL\nEXCEPTION unknown"; }
                logFile.getParentDirectory().createDirectory();
                logFile.replaceWithText(out);
                quit();
            });
            return;
        }
        if (commandLine.contains("--debug-live-shot"))
        {
            auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
            args.removeEmptyStrings();
            int idx = args.indexOf("--debug-live-shot");
            if (idx < 0 || idx + 1 >= args.size()) { quit(); return; }
            const juce::File outFile(args[idx + 1].unquoted());
            mainWindow = std::make_unique<MainWindow>();
            juce::Timer::callAfterDelay(1000, [this, outFile]()
            {
                if (mainWindow != nullptr)
                    if (auto* m = dynamic_cast<sl::ui::MainComponent*>(mainWindow->getContentComponent()))
                        m->showLiveViewForSmoke();
                juce::Timer::callAfterDelay(350, [this, outFile]()
                {
                    if (mainWindow != nullptr)
                        if (auto* c = mainWindow->getContentComponent())
                        {
                            auto img = c->createComponentSnapshot(c->getLocalBounds(), true, 1.0f);
                            outFile.getParentDirectory().createDirectory();
                            outFile.deleteFile();
                            if (auto os = std::make_unique<juce::FileOutputStream>(outFile); os->openedOk())
                            {
                                juce::PNGImageFormat png;
                                png.writeImageToStream(img, *os);
                                os->flush();
                            }
                        }
                    quit();
                });
            });
            return;
        }
        if (commandLine.contains("--debug-als-shot"))
        {
            auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
            args.removeEmptyStrings();
            int idx = args.indexOf("--debug-als-shot");
            if (idx < 0 || idx + 2 >= args.size()) { quit(); return; }
            const juce::File alsFile(args[idx + 1].unquoted());
            const juce::File outFile(args[idx + 2].unquoted());
            mainWindow = std::make_unique<MainWindow>();
            juce::Timer::callAfterDelay(900, [this, alsFile, outFile]()
            {
                if (mainWindow != nullptr)
                    if (auto* m = dynamic_cast<sl::ui::MainComponent*>(mainWindow->getContentComponent()))
                    {
                        juce::String report;
                        m->runAlsImportSmoke(alsFile, report);
                    }
                juce::Timer::callAfterDelay(700, [this, outFile]()
                {
                    if (mainWindow != nullptr)
                        if (auto* c = mainWindow->getContentComponent())
                        {
                            auto img = c->createComponentSnapshot(c->getLocalBounds(), true, 1.0f);
                            outFile.getParentDirectory().createDirectory();
                            outFile.deleteFile();
                            if (auto os = std::make_unique<juce::FileOutputStream>(outFile); os->openedOk())
                            {
                                juce::PNGImageFormat png;
                                png.writeImageToStream(img, *os);
                                os->flush();
                            }
                        }
                    quit();
                });
            });
            return;
        }
        if (commandLine.contains("--debug-warp-ui"))
        {
            auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
            args.removeEmptyStrings();
            int idx = args.indexOf("--debug-warp-ui");
            if (idx < 0 || idx + 4 >= args.size()) { quit(); return; }
            const juce::File alsFile(args[idx + 1].unquoted());
            const juce::File saveDir(args[idx + 2].unquoted());
            const juce::File outFile(args[idx + 3].unquoted());
            const juce::File logFile(args[idx + 4].unquoted());
            mainWindow = std::make_unique<MainWindow>();
            juce::Timer::callAfterDelay(900, [this, alsFile, saveDir, outFile, logFile]()
            {
                juce::String out;
                try
                {
                    auto* m = mainWindow != nullptr ? dynamic_cast<sl::ui::MainComponent*>(mainWindow->getContentComponent()) : nullptr;
                    if (m != nullptr)
                    {
                        juce::String report;
                        const bool ok = m->runWarpUiSmoke(alsFile, saveDir, report);
                        out = juce::String(ok ? "RESULT=PASS\n" : "RESULT=FAIL\n") + report;
                        m->selectFirstWarpClipForSmoke();
                    }
                    else out = "RESULT=FAIL\nno MainComponent";
                }
                catch (const std::exception& e) { out = juce::String("RESULT=FAIL\nEXCEPTION ") + juce::String::fromUTF8(e.what()); }
                catch (...) { out = "RESULT=FAIL\nEXCEPTION unknown"; }
                logFile.getParentDirectory().createDirectory();
                logFile.replaceWithText(out);
                juce::Timer::callAfterDelay(900, [this, outFile]()
                {
                    if (mainWindow != nullptr)
                        if (auto* c = mainWindow->getContentComponent())
                        {
                            auto img = c->createComponentSnapshot(c->getLocalBounds(), true, 1.0f);
                            outFile.getParentDirectory().createDirectory();
                            outFile.deleteFile();
                            if (auto os = std::make_unique<juce::FileOutputStream>(outFile); os->openedOk())
                            {
                                juce::PNGImageFormat png;
                                png.writeImageToStream(img, *os);
                                os->flush();
                            }
                        }
                    quit();
                });
            });
            return;
        }
        if (commandLine.contains("--debug-ui-als"))
        {
            auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
            args.removeEmptyStrings();
            int idx = args.indexOf("--debug-ui-als");
            if (idx < 0 || idx + 2 >= args.size()) { quit(); return; }
            const juce::File alsFile(args[idx + 1].unquoted());
            const juce::File logFile(args[idx + 2].unquoted());
            mainWindow = std::make_unique<MainWindow>();
            juce::Timer::callAfterDelay(900, [this, alsFile, logFile]()
            {
                juce::String out;
                try
                {
                    auto* m = mainWindow != nullptr ? dynamic_cast<sl::ui::MainComponent*>(mainWindow->getContentComponent()) : nullptr;
                    if (m != nullptr)
                    {
                        juce::String report;
                        const bool ok = m->runAlsImportSmoke(alsFile, report);
                        out = juce::String(ok ? "RESULT=PASS\n" : "RESULT=FAIL\n") + report;
                    }
                    else out = "RESULT=FAIL\nno MainComponent";
                }
                catch (const std::exception& e) { out = juce::String("RESULT=FAIL\nEXCEPTION ") + juce::String::fromUTF8(e.what()); }
                catch (...) { out = "RESULT=FAIL\nEXCEPTION unknown"; }
                logFile.getParentDirectory().createDirectory();
                logFile.replaceWithText(out);
                quit();
            });
            return;
        }
        if (commandLine.contains("--debug-warp"))
        {
            runDebugWarp(commandLine);
            return;
        }
        if (commandLine.contains("--debug-live-compat"))
        {
            runDebugLiveCompat(commandLine);
            return;
        }
        if (commandLine.contains("--debug-export-als"))
        {
            runDebugExportAls(commandLine);
            return;
        }
        if (commandLine.contains("--debug-als"))
        {
            runDebugAls(commandLine);
            return;
        }
        if (commandLine.contains("--debug-audio"))
        {
            runDebugAudio(commandLine);
            return;
        }
        if (commandLine.contains("--probe-plugin"))
        {
            runProbePlugin(commandLine);
            return;
        }
        if (commandLine.contains("--selftest-vsti"))
        {
            runTestVsti(commandLine);
            return;
        }
        if (commandLine.contains("--selftest"))
        {
            runSelfTest(commandLine);
            return;
        }
        if (commandLine.contains("--debug-split"))
        {
            runDebugSplit(commandLine);
            return;
        }
        if (commandLine.contains("--scan-vst3"))
        {
            runScanChild(commandLine);
            return;
        }
        if (commandLine.contains("--dj-remix-worker"))
        {
            runDjRemixWorker(commandLine);
            return;
        }
        if (commandLine.contains("--debug-format-log"))
        {
            auto args = juce::StringArray::fromTokens(commandLine, " ", "\"");
            args.removeEmptyStrings();
            const int di = args.indexOf("--debug-format-log");
            if (di >= 0 && di + 2 < args.size())
            {
                const juce::File inFile(args[di + 1].unquoted());
                const juce::File outFile(args[di + 2].unquoted());
                outFile.replaceWithText(sl::ui::formatRemixLogForDisplay(inFile));
            }
            quit();
            return;
        }
        if (commandLine.contains("--debug-soundbank"))
        {
            runDebugSoundbank(commandLine);
            return;
        }
        if (commandLine.contains("--debug-remix"))
        {
            runDebugRemix(commandLine);
            return;
        }
        if (commandLine.contains("--debug-transcribe"))
        {
            runDebugTranscribe(commandLine);
            return;
        }
        mainWindow = std::make_unique<MainWindow>();
    }

    void shutdown() override
    {
        mainWindow = nullptr;
    }

    void systemRequestedQuit() override
    {
        quit();
    }

private:
    std::unique_ptr<MainWindow> mainWindow;
};

START_JUCE_APPLICATION(ShengLanApplication)
