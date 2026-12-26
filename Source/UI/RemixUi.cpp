#include "RemixUi.h"
#include "Panels.h"
#include "../Neural.h"
#include <array>
#include <cmath>
#include <algorithm>

namespace sl::ui
{
    namespace
    {
        constexpr int kStageCount = 7;
        constexpr double kMinStageMs = 720.0;

        const char* const kStageTitles[kStageCount] = {
            "解析音频与节拍",
            "提取人声与分轨",
            "识别段落与情绪曲线",
            "编排 DJ 手法库",
            "渲染多轨音频",
            "生成 .aistudio 工程",
            "写入 AI 操作日志"
        };

        const char* const kStageShort[kStageCount] = {
            "解析", "人声", "段落", "手法", "渲染", "工程", "日志"
        };

        juce::String stageTitle(int s)
        {
            return juce::String::fromUTF8(kStageTitles[juce::jlimit(0, kStageCount - 1, s)]);
        }

        juce::String stageShort(int s)
        {
            return juce::String::fromUTF8(kStageShort[juce::jlimit(0, kStageCount - 1, s)]);
        }

        bool writeStereoWav24(const juce::File& outFile, const juce::AudioBuffer<float>& buffer, int sampleRate)
        {
            juce::WavAudioFormat wav;
            outFile.deleteFile();
            auto os = std::make_unique<juce::FileOutputStream>(outFile);
            if (!os->openedOk())
                return false;
            std::unique_ptr<juce::AudioFormatWriter> writer(
                wav.createWriterFor(os.get(), (double) sampleRate, 2, 24, juce::StringPairArray(), 0));
            if (writer == nullptr)
                return false;
            os.release();
            if (!writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples()))
                return false;
            writer->flush();
            return true;
        }

        bool renderTrackSource(const ProjectStore& store, const Project& project, int trackIndex,
                               const juce::File& outWav, juce::String& outName)
        {
            if (trackIndex < 0 || trackIndex >= (int) project.tracks.size())
                return false;
            const Track& track = project.tracks[(size_t) trackIndex];
            const double secPerBeat = 60.0 / juce::jmax(20.0, project.bpm);
            struct Piece
            {
                juce::String assetId;
                double startBeat = 0.0, lengthBeats = 0.0, offsetSec = 0.0, durationSec = 0.0;
                float gain = 1.0f, fadeInSec = 0.0f, fadeOutSec = 0.0f;
            };
            std::vector<Piece> pieces;
            double maxEndBeat = 0.0;
            for (const auto& clip : track.clips)
            {
                if (clip.kind != "audio" || clip.assetId.isEmpty())
                    continue;
                if (!store.getAssetFile(clip.assetId).existsAsFile())
                    continue;
                Piece p;
                p.assetId = clip.assetId;
                p.startBeat = clip.startBeats;
                p.lengthBeats = clip.lengthBeats;
                p.offsetSec = clip.offsetSec;
                p.durationSec = clip.durationSec;
                p.gain = clip.gain;
                p.fadeInSec = clip.fadeInSec;
                p.fadeOutSec = clip.fadeOutSec;
                maxEndBeat = juce::jmax(maxEndBeat, clip.startBeats + clip.lengthBeats);
                pieces.push_back(p);
            }
            if (pieces.empty())
                return false;

            const int sr = 44100;
            const int totalSamples = juce::jmax(1, (int) std::ceil(maxEndBeat * secPerBeat * sr));
            if (totalSamples > sr * 60 * 30)
                return false;
            juce::AudioBuffer<float> mix(2, totalSamples);
            mix.clear();
            for (const auto& p : pieces)
            {
                juce::AudioBuffer<float> asset;
                int assetSr = 0;
                if (!loadAssetAudio(store, p.assetId, asset, assetSr))
                    continue;
                if (assetSr != sr)
                    asset = NeuralProcessor::resampleBuffer(asset, assetSr, sr, 2);
                const int offset = juce::jlimit(0, juce::jmax(0, asset.getNumSamples() - 1),
                                                (int) std::llround(p.offsetSec * sr));
                int len = asset.getNumSamples() - offset;
                if (p.durationSec > 0.0)
                    len = juce::jmin(len, (int) std::llround(p.durationSec * sr));
                len = juce::jmin(len, asset.getNumSamples() - offset);
                if (len <= 0)
                    continue;
                const int dst = (int) std::llround(p.startBeat * secPerBeat * sr);
                if (dst >= totalSamples)
                    continue;
                len = juce::jmin(len, totalSamples - dst);
                const float baseGain = juce::jmax(0.0f, p.gain);
                const int fadeInN = juce::jlimit(0, len, (int) std::llround(p.fadeInSec * sr));
                const int fadeOutN = juce::jlimit(0, len, (int) std::llround(p.fadeOutSec * sr));
                for (int ch = 0; ch < 2; ++ch)
                {
                    const int srcCh = juce::jmin(ch, asset.getNumChannels() - 1);
                    const float* src = asset.getReadPointer(srcCh, offset);
                    float* d = mix.getWritePointer(ch, dst);
                    for (int i = 0; i < len; ++i)
                    {
                        float g = baseGain;
                        if (fadeInN > 0 && i < fadeInN)
                            g *= (float) i / (float) fadeInN;
                        if (fadeOutN > 0 && i >= len - fadeOutN)
                            g *= (float) (len - 1 - i) / (float) fadeOutN;
                        d[i] += src[i] * g;
                    }
                }
            }
            // 降低源电平，给后续 AI 层与 FX 留出余量
            const float peak = mix.getMagnitude(0, mix.getNumSamples());
            if (peak > 0.6f)
                mix.applyGain(0.6f / peak);
            outName = track.name;
            return writeStereoWav24(outWav, mix, sr);
        }

        void styleSubButton(juce::TextButton& b)
        {
            b.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff272a2f));
            b.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xff343840));
            b.setColour(juce::TextButton::textColourOffId, juce::Colour(0xffe2e4e8));
            b.setColour(juce::TextButton::textColourOnId, juce::Colour(0xffffffff));
        }
    }

    // =========================================================================
    // RemixConfigDialog
    // =========================================================================
    RemixConfigDialog::RemixConfigDialog(const ProjectStore& s, const Project& p, int selectedTrack)
        : store(s), project(p)
    {
        setOpaque(true);
        setSize(640, 596);

        bool selectedHasAudio = false;
        for (int i = 0; i < (int) project.tracks.size(); ++i)
        {
            const auto& t = project.tracks[(size_t) i];
            bool hasAudio = false;
            for (const auto& c : t.clips)
            {
                if (c.kind == "audio" && c.assetId.isNotEmpty()
                    && store.getAssetFile(c.assetId).existsAsFile())
                {
                    hasAudio = true;
                    break;
                }
            }
            if (!hasAudio)
                continue;
            trackIndices.push_back(i);
            juce::String name = t.name.isNotEmpty() ? t.name : juce::String("轨道 ") + juce::String(i + 1);
            sourceCombo.addItem(juce::String("轨道 · ") + name + "  [" + roleLabel(t.role) + "]", i + 1);
            if (i == selectedTrack)
                selectedHasAudio = true;
        }
        sourceCombo.addItem(juce::String::fromUTF8("外部音频文件…"), 9999);

        int defaultId = 0;
        if (selectedHasAudio)
            defaultId = selectedTrack + 1;
        else if (!trackIndices.empty())
            defaultId = trackIndices.front() + 1;
        else
            defaultId = 9999;
        sourceCombo.setSelectedId(defaultId, juce::dontSendNotification);
        if (defaultId != 9999)
            lastInternalId = defaultId;
        sourceCombo.onChange = [this]
        {
            if (sourceCombo.getSelectedId() == 9999)
            {
                if (!externalChosen)
                    chooseExternalFile();
            }
            else
            {
                lastInternalId = sourceCombo.getSelectedId();
            }
        };
        addAndMakeVisible(sourceCombo);

        styleSubButton(browseBtn);
        browseBtn.onClick = [this] { chooseExternalFile(); };
        addAndMakeVisible(browseBtn);

        externalLabel.setFont(font(11.5f));
        externalLabel.setColour(juce::Label::textColourId, juce::Colour(0xff9298a2));
        externalLabel.setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
        externalLabel.setJustificationType(juce::Justification::centredLeft);
        addAndMakeVisible(externalLabel);
        refreshExternalLabel();

        presetCombo.addItem(juce::String::fromUTF8("标准 Remix · 淡入 → Groove → Build → Drop → Drop2 → 空灵 Breakdown → Drop 回归 → Outro"), 1);
        presetCombo.addItem(juce::String::fromUTF8("空灵向 · 双段 Ethereal Breakdown，更注重人声留白与氛围铺底"), 2);
        presetCombo.addItem(juce::String::fromUTF8("Club 向 · 更强烈的 Drop 冲击与鼓组力度（重写鼓组 ×1.12）"), 3);
        presetCombo.setSelectedId(1, juce::dontSendNotification);
        addAndMakeVisible(presetCombo);

        keepRefBtn.setToggleState(true, juce::dontSendNotification);
        keepRefBtn.setColour(juce::ToggleButton::textColourId, juce::Colour(0xffe2e4e8));
        addAndMakeVisible(keepRefBtn);

        drumLayerBtn.setToggleState(true, juce::dontSendNotification);
        drumLayerBtn.setColour(juce::ToggleButton::textColourId, juce::Colour(0xffe2e4e8));
        addAndMakeVisible(drumLayerBtn);

        whisperBtn.setToggleState(false, juce::dontSendNotification);
        whisperBtn.setColour(juce::ToggleButton::textColourId, juce::Colour(0xffe2e4e8));
        addAndMakeVisible(whisperBtn);

        gpuBtn.setToggleState(false, juce::dontSendNotification);
        gpuBtn.setColour(juce::ToggleButton::textColourId, juce::Colour(0xffe2e4e8));
        addAndMakeVisible(gpuBtn);

        specialistBtn.setToggleState(true, juce::dontSendNotification);
        specialistBtn.setColour(juce::ToggleButton::textColourId, juce::Colour(0xffe2e4e8));
        addAndMakeVisible(specialistBtn);

        statusLabel.setFont(font(11.5f));
        statusLabel.setColour(juce::Label::textColourId, juce::Colour(0xffc96865));
        statusLabel.setJustificationType(juce::Justification::centredLeft);
        addAndMakeVisible(statusLabel);

        styleSubButton(startBtn);
        startBtn.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff445d86));
        startBtn.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xff5890d8));
        startBtn.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
        startBtn.onClick = [this] { startClicked(); };
        addAndMakeVisible(startBtn);

        styleSubButton(cancelBtn);
        cancelBtn.onClick = [this] { closeDialogFor(this); };
        addAndMakeVisible(cancelBtn);
    }

    void RemixConfigDialog::refreshExternalLabel()
    {
        if (externalChosen && externalFile.existsAsFile())
            externalLabel.setText(juce::String::fromUTF8("已选：") + externalFile.getFileName(), juce::dontSendNotification);
        else
            externalLabel.setText(juce::String::fromUTF8("未选择外部文件（默认使用上方工程轨道）"), juce::dontSendNotification);
    }

    void RemixConfigDialog::chooseExternalFile()
    {
        auto chooser = std::make_shared<juce::FileChooser>(
            juce::String::fromUTF8("选择要 Remix 的音频文件"),
            juce::File::getSpecialLocation(juce::File::userMusicDirectory),
            "*.wav;*.mp3;*.flac;*.aiff;*.aif;*.ogg;*.m4a");
        juce::Component::SafePointer<RemixConfigDialog> safe(this);
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [safe, chooser](const juce::FileChooser& fc)
            {
                if (safe == nullptr)
                    return;
                auto f = fc.getResult();
                if (f.existsAsFile())
                {
                    safe->externalFile = f;
                    safe->externalChosen = true;
                    if (safe->sourceCombo.getSelectedId() != 9999)
                        safe->sourceCombo.setSelectedId(9999, juce::dontSendNotification);
                    safe->refreshExternalLabel();
                    safe->statusLabel.setText(juce::String::fromUTF8("已选择外部音频：") + f.getFileName(), juce::dontSendNotification);
                }
                else if (!safe->externalChosen && safe->sourceCombo.getSelectedId() == 9999)
                {
                    if (safe->lastInternalId > 0)
                        safe->sourceCombo.setSelectedId(safe->lastInternalId, juce::dontSendNotification);
                    safe->refreshExternalLabel();
                }
            });
    }

    void RemixConfigDialog::startClicked()
    {
        RemixConfig cfg;
        const int id = sourceCombo.getSelectedId();
        if (id == 9999)
        {
            if (!externalChosen || !externalFile.existsAsFile())
            {
                statusLabel.setText(juce::String::fromUTF8("请先选择外部音频文件，或改选工程内音频轨道。"), juce::dontSendNotification);
                return;
            }
            cfg.trackIndex = -1;
            cfg.externalFile = externalFile;
        }
        else
        {
            bool found = false;
            for (int idx : trackIndices)
                if (idx + 1 == id)
                    found = true;
            if (!found)
            {
                statusLabel.setText(juce::String::fromUTF8("所选轨道没有可用的音频片段，请重新选择。"), juce::dontSendNotification);
                return;
            }
            cfg.trackIndex = id - 1;
        }
        cfg.preset = presetCombo.getSelectedId() == 2 ? "ethereal"
                     : (presetCombo.getSelectedId() == 3 ? "club" : "standard");
        cfg.keepReference = keepRefBtn.getToggleState();
        cfg.addDrumLayer = drumLayerBtn.getToggleState();
        cfg.refineWhisper = whisperBtn.getToggleState();
        cfg.useGpu = gpuBtn.getToggleState();
        cfg.useSpecialistModel = specialistBtn.getToggleState();

        if (!store.modelsDir().getChildFile("htdemucs_fp16weights.onnx").existsAsFile())
        {
            statusLabel.setText(juce::String::fromUTF8("未找到 HT-Demucs 分轨模型（models/htdemucs_fp16weights.onnx），无法提取人声与分轨。"), juce::dontSendNotification);
            return;
        }
        if (onStart)
            onStart(cfg);
        closeDialogFor(this);
    }

    void RemixConfigDialog::paint(juce::Graphics& g)
    {
        g.fillAll(juce::Colour(0xff17181b));
        g.setColour(juce::Colour(0xff9184c8).withAlpha(0.85f));
        g.fillRect(0, 0, getWidth(), 2);

        g.setColour(juce::Colour(0xffe2e4e8));
        g.setFont(font(20.0f, true));
        g.drawText(juce::String::fromUTF8("DJ Remix · AI 自动混音"), 16, 12, getWidth() - 32, 26, juce::Justification::centredLeft, true);

        g.setColour(juce::Colour(0xff9298a2));
        g.setFont(font(11.5f));
        g.drawFittedText(juce::String::fromUTF8(
            "把人工 DJ 手法做成可组合 Recipe：淡入扫频 → 律动 → Build-up → Drop → 空灵 Breakdown → Drop 回归 → 淡出。\n"
            "生成独立 .aistudio 工程并自动载入编曲视图；分析、分轨与渲染全部在本机离线完成，可随时取消。"),
            16, 40, getWidth() - 32, 38, juce::Justification::topLeft, 2);

        g.setColour(juce::Colour(0xffb8bdc6));
        g.setFont(font(11.5f, true));
        g.drawText(juce::String::fromUTF8("音频源"), 16, 82, 200, 18, juce::Justification::centredLeft, true);
        g.drawText(juce::String::fromUTF8("风格预设"), 16, 174, 200, 18, juce::Justification::centredLeft, true);
        g.drawText(juce::String::fromUTF8("手法选项"), 16, 234, 200, 18, juce::Justification::centredLeft, true);

        auto info = juce::Rectangle<int>(16, 432, getWidth() - 32, 70);
        g.setColour(juce::Colour(0xff1e2024));
        g.fillRoundedRectangle(info.toFloat(), 5.0f);
        g.setColour(juce::Colour(0xff343840));
        g.drawRoundedRectangle(info.toFloat().reduced(0.5f), 5.0f, 1.0f);
        g.setColour(juce::Colour(0xff9298a2));
        g.setFont(font(11.0f));
        g.drawFittedText(juce::String::fromUTF8(
            "工作流程：7 个阻断式状态窗依次自动弹出（仅保留「取消」键），取消会立即终止独立工作进程并清理临时文件，不改动当前工程。\n"
            "内置专项小模型先在后台理解段落、情绪与转场，再进入 DJ 手法库渲染；模型不可用时自动回退 DSP 规则。\n"
            "日志与编排计划自动保存到 数据目录/remix_logs，可在工具栏「AI 日志」回看。"),
            info.reduced(12, 6), juce::Justification::centredLeft, 3);
    }

    void RemixConfigDialog::resized()
    {
        const int w = getWidth();
        sourceCombo.setBounds(16, 104, w - 32, 28);
        browseBtn.setBounds(16, 138, 150, 28);
        externalLabel.setBounds(176, 138, w - 192, 28);
        presetCombo.setBounds(16, 196, w - 32, 28);
        keepRefBtn.setBounds(16, 256, w - 32, 24);
        drumLayerBtn.setBounds(16, 284, w - 32, 24);
        whisperBtn.setBounds(16, 312, w - 32, 24);
        gpuBtn.setBounds(16, 340, w - 32, 24);
        specialistBtn.setBounds(16, 368, w - 32, 24);
        statusLabel.setBounds(16, 400, w - 32, 24);
        startBtn.setBounds(16, 540, 210, 38);
        cancelBtn.setBounds(w - 16 - 110, 540, 110, 38);
    }

    // =========================================================================
    // RemixLogDialog
    // =========================================================================
    namespace
    {
        int logCharWidth(juce::juce_wchar c)
        {
            return c < 0x2E80 ? 1 : 2;
        }

        void appendLogWrapped(juce::String& out, const juce::String& line, int maxCols = 108,
                              const juce::String& contPrefix = juce::String::fromUTF8("      "))
        {
            juce::String cur;
            int w = 0;
            bool first = true;
            for (int i = 0; i < line.length(); ++i)
            {
                const auto c = line[i];
                const int cw = logCharWidth(c);
                if (w + cw > maxCols && cur.isNotEmpty())
                {
                    out << (first ? juce::String() : contPrefix) << cur.trimEnd() << "\n";
                    first = false;
                    cur.clear();
                    w = 0;
                    if (c == ' ')
                        continue;
                }
                cur << c;
                w += cw;
            }
            if (cur.isNotEmpty() || first)
                out << (first ? juce::String() : contPrefix) << cur.trimEnd() << "\n";
        }

        juce::String formatRemixLogPlainText(const juce::String& text)
        {
            const auto lines = juce::StringArray::fromLines(text);
            juce::StringArray header, events, footer;
            for (const auto& raw : lines)
            {
                const auto l = raw.trim();
                if (l.isEmpty())
                    continue;
                if (l.startsWith("----") || l.startsWith("===="))
                    continue;
                if (l.startsWith("["))
                    events.add(l);
                else if (l.startsWith(juce::String::fromUTF8("完成。")))
                    footer.add(l);
                else
                    header.add(l);
            }
            juce::String out;
            out << juce::String::fromUTF8("── 基本信息 ────────────────────────────────────────\n");
            for (const auto& h : header)
                appendLogWrapped(out, h);
            if (!events.isEmpty())
            {
                out << "\n" << juce::String::fromUTF8("── 逐条操作日志（") << juce::String(events.size())
                    << juce::String::fromUTF8(" 条）────────────────────\n");
                for (int i = 0; i < events.size(); ++i)
                {
                    const auto line = juce::String(i + 1).paddedLeft('0', 2) + "  " + events[i];
                    appendLogWrapped(out, line, 108, "    ");
                }
            }
            if (!footer.isEmpty())
            {
                out << "\n" << juce::String::fromUTF8("── 结果 ────────────────────────────────────────\n");
                for (const auto& f : footer)
                    appendLogWrapped(out, f);
            }
            return out;
        }

        juce::String formatRemixLogJson(const juce::String& text)
        {
            juce::var root;
            const auto parsed = juce::JSON::parse(text, root);
            if (parsed.failed() || !root.isObject())
                return formatRemixLogPlainText(text);
            auto* o = root.getDynamicObject();
            if (o == nullptr)
                return formatRemixLogPlainText(text);
            auto prop = [&](const char* k) { return o->getProperty(k); };
            auto str = [&](const char* k) { return prop(k).toString(); };
            auto has = [&](const char* k) { return o->hasProperty(k); };
            auto fixed = [&](const juce::var& v, int decimals) { return juce::String((double)v, decimals); };

            juce::String out;
            out << juce::String::fromUTF8("── 工程概览 ────────────────────────────────────────\n");
            appendLogWrapped(out, juce::String::fromUTF8("工程：") + str("title"), 108, "      ");
            juce::String line2 = juce::String::fromUTF8("源音频：") + str("source");
            if (has("presetName"))
                line2 << juce::String::fromUTF8("  ·  预设：") << str("presetName");
            else if (has("preset"))
                line2 << juce::String::fromUTF8("  ·  预设：") << str("preset");
            appendLogWrapped(out, line2);

            juce::String line3 = juce::String::fromUTF8("BPM：") + fixed(prop("bpm"), 1);
            if (has("bpmConfidence"))
                line3 << juce::String::fromUTF8("（置信度 ") << juce::String((int)std::llround((double)prop("bpmConfidence") * 100.0))
                      << "%）";
            if (has("bars"))
                line3 << juce::String::fromUTF8("  ·  时长：") << fixed(prop("durationSec"), 1) << " s / "
                      << juce::String((int)prop("bars")) << juce::String::fromUTF8(" 小节");
            if (has("hasVocals"))
                line3 << juce::String::fromUTF8("  ·  人声：") << ((bool)prop("hasVocals") ? juce::String::fromUTF8("已检出")
                                                                                              : juce::String::fromUTF8("未检出"));
            appendLogWrapped(out, line3);

            const auto rhythmVar = prop("rhythm");
            if (rhythmVar.isObject())
            {
                auto* ro = rhythmVar.getDynamicObject();
                const auto score = (double)ro->getProperty("score") * 100.0;
                juce::String rl = juce::String::fromUTF8("节奏感：") + juce::String((int)std::llround(score)) + juce::String::fromUTF8("/100（拍点覆盖 ")
                    + juce::String((int)std::llround((double)ro->getProperty("beatCoverage") * 100.0))
                    + juce::String::fromUTF8("% / 网格对齐 ") + juce::String((int)std::llround((double)ro->getProperty("gridAlignment") * 100.0))
                    + juce::String::fromUTF8("% / 脉冲清晰度 ") + juce::String((int)std::llround((double)ro->getProperty("pulseClarity") * 100.0))
                    + juce::String::fromUTF8("%）");
                appendLogWrapped(out, rl);
                const auto mode = ro->getProperty("drumMode").toString();
                const bool strong = (bool)ro->getProperty("strong");
                juce::String dl = juce::String::fromUTF8("鼓组策略：");
                if (mode == "rewrite")
                    dl << juce::String::fromUTF8("原曲节奏感不强 → AI 重写整套架子鼓鼓组");
                else if (mode == "preserve")
                    dl << juce::String::fromUTF8("原曲节奏感强 → 保留原曲鼓组，不叠固定电子鼓层");
                else if (mode == "preserve_disabled")
                    dl << juce::String::fromUTF8("节奏感不强，但界面已关闭鼓组重写 → 保留原曲鼓组");
                else
                    dl << (strong ? juce::String::fromUTF8("保留原曲鼓组") : juce::String::fromUTF8("AI 重写架子鼓鼓组"));
                appendLogWrapped(out, dl);
            }
            else if (has("rhythmScore") || has("drumsRewritten"))
            {
                juce::String rl = juce::String::fromUTF8("节奏感：") + juce::String((double)prop("rhythmScore") * 100.0, 0)
                    + juce::String::fromUTF8("/100  ·  鼓组策略：")
                    + ((bool)prop("drumsRewritten") ? juce::String::fromUTF8("AI 重写整套架子鼓鼓组")
                                                    : juce::String::fromUTF8("保留原曲鼓组"));
                appendLogWrapped(out, rl);
            }

            const auto masterVar = prop("master");
            if (masterVar.isObject())
            {
                auto* mo = masterVar.getDynamicObject();
                juce::String ml = juce::String::fromUTF8("母带：整体 ") + fixed(mo->getProperty("finalLufs"), 1)
                    + juce::String::fromUTF8(" LUFS  ·  峰值 ") + fixed(mo->getProperty("finalPeakDb"), 2)
                    + juce::String::fromUTF8(" dBFS  ·  RMS ") + fixed(mo->getProperty("finalRmsDb"), 1)
                    + juce::String::fromUTF8(" dBFS");
                appendLogWrapped(out, ml);
                juce::String ml2 = juce::String::fromUTF8("      总线压缩最大 GR ") + fixed(mo->getProperty("compMaxGrDb"), 1)
                    + juce::String::fromUTF8(" dB  ·  前视限幅最大 GR ") + fixed(mo->getProperty("limMaxGrDb"), 1)
                    + juce::String::fromUTF8(" dB  ·  鼓组侧链 ") + fixed(mo->getProperty("sidechainDepthDb"), 1)
                    + " dB";
                appendLogWrapped(out, ml2, 108, "      ");
            }

            const auto structureVar = prop("structure");
            if (structureVar.isObject())
            {
                auto* so = structureVar.getDynamicObject();
                if (so != nullptr)
                {
                    out << "\n" << juce::String::fromUTF8("── 小节级结构识别 ──────────────────────────────────\n");
                    juce::String sl = juce::String::fromUTF8("乐句网格：") + juce::String((int)so->getProperty("phraseBars"))
                        + juce::String::fromUTF8(" 小节  ·  相位偏移 ") + juce::String((int)so->getProperty("phraseOffset"))
                        + juce::String::fromUTF8(" 小节  ·  首拍/小节相位置信度 ")
                        + juce::String((int)std::llround((double)so->getProperty("barPhaseConfidence") * 100.0))
                        + juce::String::fromUTF8("%（节拍网格 ")
                        + juce::String((int)std::llround((double)so->getProperty("beatGridConfidence") * 100.0))
                        + juce::String::fromUTF8("% / 首拍重音 ")
                        + juce::String((int)std::llround((double)so->getProperty("downbeatStrength") * 100.0)) + "%）";
                    appendLogWrapped(out, sl, 108, "      ");
                    appendLogWrapped(out, juce::String::fromUTF8("副歌 Chorus1：第 ") + juce::String((int)so->getProperty("chorus1Start"))
                        + " 小节起，共 " + juce::String((int)so->getProperty("chorus1LengthBars")) + juce::String::fromUTF8(" 小节；Chorus2：")
                        + ((bool)so->getProperty("chorus2Reused")
                               ? juce::String::fromUTF8("复用 Chorus1")
                               : (juce::String::fromUTF8("第 ") + juce::String((int)so->getProperty("chorus2Start"))
                                  + juce::String::fromUTF8(" 小节起（相似度 ")
                                  + juce::String((int)std::llround((double)so->getProperty("chorusSimilarity") * 100.0)) + "%）")),
                        108, "      ");
                    appendLogWrapped(out, juce::String::fromUTF8("主歌 Verse：第 ") + juce::String((int)so->getProperty("verseStart"))
                        + juce::String::fromUTF8(" 小节起  ·  桥段 Breakdown：第 ") + juce::String((int)so->getProperty("bridgeStart"))
                        + juce::String::fromUTF8(" 小节起  ·  Build1：第 ") + juce::String((int)so->getProperty("build1Start"))
                        + juce::String::fromUTF8(" 小节起  ·  Build2：第 ") + juce::String((int)so->getProperty("build2Start"))
                        + juce::String::fromUTF8(" 小节起"),
                        108, "      ");
                    const auto* phr = so->getProperty("phrases").isArray() ? so->getProperty("phrases").getArray() : nullptr;
                    if (phr != nullptr)
                    {
                        juce::String labels;
                        for (int i = 0; i < phr->size(); ++i)
                        {
                            const auto& pv = phr->getReference(i);
                            if (!pv.isObject()) continue;
                            auto* po = pv.getDynamicObject();
                            const auto label = po->getProperty("label").toString();
                            juce::String zh = label;
                            if (label == "intro") zh = juce::String::fromUTF8("前奏");
                            else if (label == "verse") zh = juce::String::fromUTF8("主歌");
                            else if (label == "chorus") zh = juce::String::fromUTF8("副歌");
                            else if (label == "build") zh = juce::String::fromUTF8("蓄力");
                            else if (label == "breakdown") zh = juce::String::fromUTF8("桥段");
                            else if (label == "outro") zh = juce::String::fromUTF8("尾奏");
                            const int sb = (int)po->getProperty("startBar");
                            const int lb = (int)po->getProperty("lengthBars");
                            if (labels.isNotEmpty()) labels << "  ·  ";
                            labels << juce::String(sb) << "-" << juce::String(sb + lb - 1) << " " << zh;
                        }
                        appendLogWrapped(out, juce::String::fromUTF8("乐句标签：") + labels, 108, "      ");
                    }
                    if (so->hasProperty("selectionBasis"))
                        appendLogWrapped(out, juce::String::fromUTF8("选源依据：") + so->getProperty("selectionBasis").toString(), 108, "      ");
                }
            }

            const auto* secArr = prop("sections").isArray() ? prop("sections").getArray() : nullptr;
            const auto* metArr = prop("sectionMetrics").isArray() ? prop("sectionMetrics").getArray() : nullptr;
            if (secArr != nullptr && !secArr->isEmpty())
            {
                out << "\n" << juce::String::fromUTF8("── 段落结构（") << juce::String(secArr->size())
                    << juce::String::fromUTF8(" 段）──────────────────────────\n");
                for (int i = 0; i < secArr->size(); ++i)
                {
                    const auto& sv = secArr->getReference(i);
                    if (!sv.isObject()) continue;
                    auto* so = sv.getDynamicObject();
                    if (so == nullptr) continue;
                    const int startBar = (int)so->getProperty("startBar");
                    const int lenBars = (int)so->getProperty("lengthBars");
                    const int srcBar = (int)so->getProperty("sourceStartBar");
                    juce::String sl = juce::String(i + 1).paddedLeft('0', 2) + "  " + so->getProperty("name").toString();
                    sl << juce::String::fromUTF8("  |  时间线 ") << juce::String(startBar) << "-" << juce::String(startBar + lenBars)
                       << juce::String::fromUTF8(" 小节  |  源曲 ") << juce::String(srcBar + 1) << "-" << juce::String(srcBar + lenBars)
                       << juce::String::fromUTF8(" 小节");
                    if (metArr != nullptr && i < metArr->size() && metArr->getReference(i).isObject())
                    {
                        auto* mm = metArr->getReference(i).getDynamicObject();
                        if (mm != nullptr)
                        {
                            sl << "  |  " << fixed(mm->getProperty("lufsAfter"), 1) << juce::String::fromUTF8(" LUFS / ")
                               << fixed(mm->getProperty("peakDb"), 1) << " dB";
                        }
                    }
                    appendLogWrapped(out, sl, 112, "          ");
                }
            }

            const auto qualityVar = prop("quality");
            if (qualityVar.isObject())
            {
                auto* qo = qualityVar.getDynamicObject();
                if (qo != nullptr)
                {
                    out << "\n" << juce::String::fromUTF8("── 本地评估报告 ────────────────────────────────────\n");
                    appendLogWrapped(out, juce::String::fromUTF8("综合评分：") + fixed(qo->getProperty("score"), 1)
                        + juce::String::fromUTF8(" / 100  ·  评级：") + qo->getProperty("verdict").toString());
                    appendLogWrapped(out, juce::String::fromUTF8("评分构成：分段响度 ") + fixed(qo->getProperty("loudnessScore"), 1)
                        + juce::String::fromUTF8(" / 动态对比 ") + fixed(qo->getProperty("dynamicsScore"), 1)
                        + juce::String::fromUTF8(" / 峰值干净度 ") + fixed(qo->getProperty("peakScore"), 1)
                        + juce::String::fromUTF8(" / 转场衔接 ") + fixed(qo->getProperty("transitionScore"), 1)
                        + juce::String::fromUTF8(" / 结构置信 ") + fixed(qo->getProperty("structureScore"), 1)
                        + juce::String::fromUTF8(" / Hook 潜力 ") + fixed(qo->getProperty("hookScore"), 1), 108, "      ");
                    appendLogWrapped(out, juce::String::fromUTF8("客观摘要：Drop-Groove +") + fixed(qo->getProperty("dropGrooveLu"), 1)
                        + juce::String::fromUTF8(" LU  ·  Drop-Ethereal +") + fixed(qo->getProperty("dropEtherealLu"), 1)
                        + juce::String::fromUTF8(" LU  ·  削波采样 ") + juce::String((int)qo->getProperty("totalClipSamples"))
                        + juce::String::fromUTF8("  ·  边界突变最大 ") + fixed(qo->getProperty("maxBoundaryStepRatio"), 1)
                        + juce::String::fromUTF8("×（点击阈值 8×，边界点击 ") + juce::String((int)qo->getProperty("boundaryClickCount"))
                        + juce::String::fromUTF8(" 处）"), 108, "      ");
                    const auto* qs = qo->getProperty("sections").isArray() ? qo->getProperty("sections").getArray() : nullptr;
                    if (qs != nullptr)
                    {
                        for (int i = 0; i < qs->size(); ++i)
                        {
                            const auto& sv = qs->getReference(i);
                            if (!sv.isObject()) continue;
                            auto* so = sv.getDynamicObject();
                            juce::String sl = juce::String(i + 1).paddedLeft('0', 2) + "  " + so->getProperty("name").toString()
                                + "  |  " + fixed(so->getProperty("lufs"), 1) + juce::String::fromUTF8(" LUFS（目标 ")
                                + fixed(so->getProperty("targetLufs"), 1) + juce::String::fromUTF8("，偏差 ")
                                + fixed(so->getProperty("loudnessDeviation"), 1) + juce::String::fromUTF8("，得分 ")
                                + fixed(so->getProperty("loudnessScore"), 1) + juce::String::fromUTF8("）  |  峰值 ")
                                + fixed(so->getProperty("peakDb"), 2) + juce::String::fromUTF8(" dB / Crest ")
                                + fixed(so->getProperty("crestDb"), 1) + juce::String::fromUTF8(" dB / 质心 ")
                                + juce::String((double)so->getProperty("centroidHz") / 1000.0, 1) + juce::String::fromUTF8(" kHz / 低频 ")
                                + fixed((double)so->getProperty("lowRatio") * 100.0, 1) + juce::String::fromUTF8("% / 宽度 ")
                                + fixed(so->getProperty("stereoWidth"), 2) + juce::String::fromUTF8(" / 尾音 ")
                                + fixed(so->getProperty("tailRmsDb"), 1) + juce::String::fromUTF8(" dB  |  边界 ")
                                + fixed(so->getProperty("boundaryJumpDb"), 1) + juce::String::fromUTF8(" dB / ")
                                + fixed(so->getProperty("boundaryStepRatio"), 1) + juce::String::fromUTF8("×  |  削波 ")
                                + juce::String((int)so->getProperty("clipSamples"));
                            appendLogWrapped(out, sl, 112, "      ");
                        }
                    }
                    appendLogWrapped(out, juce::String::fromUTF8("说明：本地轻量规则/统计打分器（纯 C++/JUCE、离线、无外部依赖）；结构与 Hook 为规则统计分，并非训练模型；真实训练需 100–300 组人工标注对照数据。"), 108, "      ");
                }
            }

            const auto* recArr = prop("recipes").isArray() ? prop("recipes").getArray() : nullptr;
            if (recArr != nullptr && !recArr->isEmpty())
            {
                out << "\n" << juce::String::fromUTF8("── 手法与 Recipe ──────────────────────────────────\n");
                for (int i = 0; i < recArr->size(); ++i)
                {
                    const auto r = recArr->getReference(i).toString();
                    if (r.isNotEmpty())
                        appendLogWrapped(out, juce::String::fromUTF8("• ") + r, 108, "  ");
                }
            }

            const auto* logArr = prop("logs").isArray() ? prop("logs").getArray() : nullptr;
            if (logArr != nullptr && !logArr->isEmpty())
            {
                out << "\n" << juce::String::fromUTF8("── 逐条操作日志（") << juce::String(logArr->size())
                    << juce::String::fromUTF8(" 条）────────────────────\n");
                for (int i = 0; i < logArr->size(); ++i)
                {
                    const auto l = logArr->getReference(i).toString();
                    if (l.isEmpty()) continue;
                    appendLogWrapped(out, juce::String(i + 1).paddedLeft('0', 2) + "  " + l, 108, "    ");
                }
            }
            return out;
        }

        juce::String formatRemixLogFile(const juce::File& f)
        {
            const auto text = f.loadFileAsString();
            if (f.hasFileExtension("json"))
                return formatRemixLogJson(text);
            return formatRemixLogPlainText(text);
        }
    }

    juce::String formatRemixLogForDisplay(const juce::File& f)
    {
        return formatRemixLogFile(f);
    }

    RemixLogDialog::RemixLogDialog(const ProjectStore& store)
        : logDir(store.dataDir().getChildFile("remix_logs")),
          listBox("remix_logs_list", nullptr)
    {
        setOpaque(true);
        setSize(840, 560);

        listBox.setModel(this);
        listBox.setRowHeight(40);
        listBox.setColour(juce::ListBox::backgroundColourId, juce::Colour(0xff1e2024));
        listBox.setColour(juce::ListBox::outlineColourId, juce::Colour(0xff343840));
        listBox.setOutlineThickness(1);
        addAndMakeVisible(listBox);

        viewer.setMultiLine(true);
        viewer.setReadOnly(true);
        viewer.setScrollbarsShown(true);
        viewer.setFont(monoFont(11.5f));
        viewer.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xff101216));
        viewer.setColour(juce::TextEditor::textColourId, juce::Colour(0xffd6dae0));
        viewer.setColour(juce::TextEditor::outlineColourId, juce::Colour(0xff343840));
        viewer.setColour(juce::TextEditor::focusedOutlineColourId, juce::Colour(0xff6b9bd2));
        addAndMakeVisible(viewer);

        styleSubButton(openDirBtn);
        openDirBtn.onClick = [this]
        {
            if (logDir.isDirectory())
                logDir.startAsProcess();
        };
        addAndMakeVisible(openDirBtn);

        styleSubButton(closeBtn);
        closeBtn.onClick = [this] { closeDialogFor(this); };
        addAndMakeVisible(closeBtn);

        reload();
    }

    void RemixLogDialog::reload()
    {
        files.clear();
        if (logDir.isDirectory())
        {
            juce::Array<juce::File> found;
            logDir.findChildFiles(found, juce::File::findFiles, false, "*.log;*.json");
            files.assign(found.begin(), found.end());
            std::sort(files.begin(), files.end(), [](const juce::File& a, const juce::File& b)
            {
                return a.getLastModificationTime() > b.getLastModificationTime();
            });
        }
        listBox.updateContent();
        if (!files.empty())
        {
            listBox.selectRow(0, true, true);
            selectedRowsChanged(0);
        }
        else
        {
            viewer.setText(juce::String::fromUTF8(
                "暂无 DJ Remix 操作日志。\n\n"
                "执行一次 DJ Remix 后，这里会保存逐条中文日志（.log）和 Recipe 编排计划（.json），方便复盘与人工微调。"), false);
        }
    }

    int RemixLogDialog::getNumRows()
    {
        return (int) files.size();
    }

    void RemixLogDialog::paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected)
    {
        if (row < 0 || row >= (int) files.size())
            return;
        const auto& f = files[(size_t) row];
        const bool isJson = f.hasFileExtension("json");
        if (selected)
        {
            g.setColour(juce::Colour(0xff6b9bd2).withAlpha(0.18f));
            g.fillRect(0, 0, width, height);
        }
        g.setColour(juce::Colour(0xff343840).withAlpha(0.65f));
        g.fillRect(0, height - 1, width, 1);

        auto tagRect = juce::Rectangle<int>(10, (height - 18) / 2, 40, 18);
        g.setColour(isJson ? juce::Colour(0xff5ca8a8).withAlpha(0.20f) : juce::Colour(0xff9184c8).withAlpha(0.22f));
        g.fillRoundedRectangle(tagRect.toFloat(), 3.0f);
        g.setColour(isJson ? juce::Colour(0xff5ca8a8) : juce::Colour(0xffb7a9ff));
        g.setFont(monoFont(9.0f));
        g.drawText(isJson ? "JSON" : "LOG", tagRect, juce::Justification::centred, false);

        g.setColour(juce::Colour(0xffe2e4e8));
        g.setFont(font(12.0f, selected));
        g.drawText(f.getFileName(), 58, 4, width - 66, 18, juce::Justification::centredLeft, true);

        g.setColour(juce::Colour(0xff7f8691));
        g.setFont(font(10.0f));
        g.drawText(f.getLastModificationTime().formatted("%Y-%m-%d %H:%M:%S") + "   "
                       + juce::File::descriptionOfSizeInBytes(f.getSize()),
                   58, 21, width - 66, 15, juce::Justification::centredLeft, true);
    }

    void RemixLogDialog::selectedRowsChanged(int lastRowSelected)
    {
        if (lastRowSelected < 0 || lastRowSelected >= (int) files.size())
            return;
        const auto& f = files[(size_t) lastRowSelected];
        const auto formatted = formatRemixLogForDisplay(f);
        viewer.setText(formatted, false);
        viewer.setCaretPosition(0);
    }

    void RemixLogDialog::paint(juce::Graphics& g)
    {
        g.fillAll(juce::Colour(0xff17181b));
        g.setColour(juce::Colour(0xff6b9bd2).withAlpha(0.85f));
        g.fillRect(0, 0, getWidth(), 2);
        g.setColour(juce::Colour(0xffe2e4e8));
        g.setFont(font(19.0f, true));
        g.drawText(juce::String::fromUTF8("AI 操作日志 · DJ Remix"), 14, 12, getWidth() - 28, 26, juce::Justification::centredLeft, true);
        g.setColour(juce::Colour(0xff9298a2));
        g.setFont(font(11.5f));
        g.drawText(juce::String::fromUTF8("已解析为逐行结构视图：概览 / 节奏感与鼓组策略 / 母带 / 结构识别 / 段落结构 / 评估报告 / Recipe / 逐条日志，自动换行，不再直出原始文件。"),
                   14, 38, getWidth() - 28, 20, juce::Justification::centredLeft, true);
    }

    void RemixLogDialog::resized()
    {
        const int w = getWidth(), h = getHeight();
        listBox.setBounds(14, 64, 286, h - 64 - 54);
        viewer.setBounds(312, 64, w - 326, h - 64 - 54);
        openDirBtn.setBounds(14, h - 44, 156, 32);
        closeBtn.setBounds(w - 14 - 96, h - 44, 96, 32);
    }

    // =========================================================================
    // RemixStageContent / RemixStageWindow (cpp 内部)
    // =========================================================================
    class RemixStageContent : public juce::Component, private juce::Timer
    {
    public:
        RemixStageContent(int stepIndexIn, const RemixEvent& initial, const juce::StringArray& initialLogs,
                          std::function<void()> cancelCallback)
            : stepIndex(stepIndexIn), ev(initial), logs(initialLogs), onCancel(std::move(cancelCallback))
        {
            setOpaque(true);
            setSize(740, 470);
            animSec = juce::Time::getMillisecondCounterHiRes() * 0.001;

            cancelBtn.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff3a2224));
            cancelBtn.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xff5a2c30));
            cancelBtn.setColour(juce::TextButton::textColourOffId, juce::Colour(0xffffb1ac));
            cancelBtn.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
            cancelBtn.onClick = [this]
            {
                cancelBtn.setEnabled(false);
                cancelBtn.setButtonText(juce::String::fromUTF8("正在终止所有进程…"));
                if (onCancel)
                    onCancel();
            };
            addAndMakeVisible(cancelBtn);
            startTimerHz(30);
        }

        ~RemixStageContent() override
        {
            stopTimer();
        }

        void setEvent(const RemixEvent& e, const juce::StringArray& l)
        {
            ev = e;
            logs = l;
            repaint();
        }

        void setProcessLabel(const juce::String& text)
        {
            processLabel = text;
            repaint();
        }

        void setErrorMessage(const juce::String& message)
        {
            errorMode = true;
            ev.title = juce::String::fromUTF8("DJ Remix 中止");
            ev.detail = message;
            cancelBtn.setEnabled(true);
            cancelBtn.setButtonText(juce::String::fromUTF8("关闭"));
            cancelBtn.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff272a2f));
            cancelBtn.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xff343840));
            cancelBtn.setColour(juce::TextButton::textColourOffId, juce::Colour(0xffe2e4e8));
            repaint();
        }

    private:
        int stepIndex = 0;
        RemixEvent ev;
        juce::StringArray logs;
        std::function<void()> onCancel;
        juce::TextButton cancelBtn { "取消" };
        bool errorMode = false;
        double animSec = 0.0;
        juce::String processLabel = "独立工作进程";

        void timerCallback() override
        {
            animSec = juce::Time::getMillisecondCounterHiRes() * 0.001;
            repaint();
        }

        void paint(juce::Graphics& g) override
        {
            const int w = getWidth(), h = getHeight();
            const float p = juce::jlimit(0.0f, 1.0f, ev.stepProgress);
            const float overall = juce::jlimit(0.0f, 1.0f, ev.overallProgress);
            const juce::Colour accentCol = errorMode ? juce::Colour(0xffc96865) : juce::Colour(0xff6b9bd2);
            const juce::Colour accent2Col = errorMode ? juce::Colour(0xffc96865) : juce::Colour(0xff9184c8);

            g.fillAll(juce::Colour(0xff13151a));

            // 细微网格背景，增加“工作台”质感
            g.setColour(juce::Colour(0xff1c1f25));
            for (int x = 0; x < w; x += 28)
                g.fillRect(x, 0, 1, h);
            for (int y = 0; y < h; y += 28)
                g.fillRect(0, y, w, 1);

            // 顶部发光边与边框
            juce::ColourGradient topGrad(accentCol.withAlpha(0.0f), 0.0f, 0.0f,
                                         accent2Col.withAlpha(0.95f), (float) w * 0.5f, 0.0f, false);
            topGrad.addColour(1.0, accentCol.withAlpha(0.0f));
            g.setGradientFill(topGrad);
            g.fillRect(0, 0, w, 2);
            g.setColour((errorMode ? juce::Colour(0xffc96865) : juce::Colour(0xff343840)).withAlpha(errorMode ? 0.8f : 1.0f));
            g.drawRect(0, 0, w, h, 1);

            // 品牌行
            auto logo = juce::Rectangle<float>(32.0f, 20.0f, 18.0f, 18.0f);
            g.setColour(accentCol.withAlpha(0.18f));
            g.fillRoundedRectangle(logo, 4.0f);
            g.setColour(accentCol);
            g.drawRoundedRectangle(logo.reduced(0.5f), 4.0f, 1.2f);
            for (int i = 0; i < 4; ++i)
            {
                float bh = 4.0f + 8.0f * (0.5f + 0.5f * std::sin((float) (animSec * 4.0 + i * 1.3)));
                g.fillRoundedRectangle(logo.getX() + 3.5f + i * 3.2f, logo.getCentreY() - bh * 0.5f, 1.8f, bh, 0.8f);
            }
            g.setColour(juce::Colour(0xff8b929d));
            g.setFont(monoFont(10.3f));
            g.drawText("SHENGLAN AI  /  DJ REMIX ENGINE", 58, 20, 340, 18, juce::Justification::centredLeft, true);

            g.setColour(accentCol);
            g.setFont(monoFont(11.0f));
            g.drawText("STAGE " + juce::String(stepIndex + 1).paddedLeft('0', 2) + " / 07",
                       w - 32 - 150, 20, 150, 18, juce::Justification::centredRight, true);

            // 背景大号步骤数字
            g.setColour(accent2Col.withAlpha(0.10f));
            g.setFont(font(78.0f, true));
            g.drawText(juce::String(stepIndex + 1).paddedLeft('0', 2),
                       w - 32 - 130, 34, 130, 96, juce::Justification::centredRight, false);

            // 标题与细节
            g.setColour(errorMode ? juce::Colour(0xffffb1ac) : juce::Colour(0xffeef0f4));
            g.setFont(font(24.0f, true));
            g.drawText(ev.title.isNotEmpty() ? ev.title : stageTitle(stepIndex),
                       32, 52, w - 64 - 128, 34, juce::Justification::centredLeft, true);

            g.setColour(errorMode ? juce::Colour(0xffe0a09d) : juce::Colour(0xffa4abb6));
            g.setFont(font(12.5f));
            g.drawFittedText(ev.detail, 32, 89, w - 64 - 128, 38, juce::Justification::topLeft, 2);

            // 进度条
            auto bar = juce::Rectangle<float>(32.0f, 138.0f, (float) w - 64.0f - 54.0f, 7.0f);
            g.setColour(juce::Colour(0xff23262c));
            g.fillRoundedRectangle(bar, 3.5f);
            const float fillW = juce::jmax(0.0f, bar.getWidth() * (errorMode ? 1.0f : p));
            if (fillW > 1.0f)
            {
                juce::ColourGradient barGrad(accentCol, bar.getX(), bar.getY(),
                                             accent2Col, bar.getRight(), bar.getY(), false);
                g.setGradientFill(barGrad);
                g.fillRoundedRectangle(bar.getX(), bar.getY(), fillW, bar.getHeight(), 3.5f);
                // 移动高光
                if (!errorMode)
                {
                    const float shine = bar.getX() + std::fmod((float) animSec * 90.0f, juce::jmax(1.0f, fillW));
                    g.setColour(juce::Colours::white.withAlpha(0.35f));
                    g.fillRoundedRectangle(shine, bar.getY(), juce::jmin(26.0f, fillW), bar.getHeight(), 3.5f);
                }
            }
            g.setColour(errorMode ? juce::Colour(0xffffb1ac) : juce::Colour(0xffcfd4dc));
            g.setFont(monoFont(12.0f));
            g.drawText(juce::String((int) std::lround((errorMode ? 1.0f : p) * 100.0f)) + "%",
                       w - 32 - 48, 131, 48, 20, juce::Justification::centredRight, true);

            // 7 节点管道条
            const int nodeY = 160, nodeH = 34, nodeGap = 6;
            const int nodeW = (w - 64 - nodeGap * 6) / 7;
            for (int i = 0; i < 7; ++i)
            {
                auto node = juce::Rectangle<int>(32 + i * (nodeW + nodeGap), nodeY, nodeW, nodeH);
                const bool doneStep = (i < stepIndex);
                const bool current = (i == stepIndex);
                juce::Colour fill = juce::Colour(0xff1b1e23), stroke = juce::Colour(0xff2f333a), text = juce::Colour(0xff7f8691);
                if (doneStep)
                {
                    fill = juce::Colour(0xff63b37f).withAlpha(0.13f);
                    stroke = juce::Colour(0xff63b37f).withAlpha(0.45f);
                    text = juce::Colour(0xff8ed0a4);
                }
                else if (current)
                {
                    const float pulse = 0.72f + 0.28f * (0.5f + 0.5f * std::sin((float) animSec * 4.2f));
                    fill = accentCol.withAlpha(0.18f * pulse + 0.05f);
                    stroke = accentCol.withAlpha(0.85f);
                    text = errorMode ? juce::Colour(0xffffc1bd) : juce::Colour(0xffe8f0ff);
                }
                g.setColour(fill);
                g.fillRoundedRectangle(node.toFloat(), 4.0f);
                g.setColour(stroke);
                g.drawRoundedRectangle(node.toFloat().reduced(0.5f), 4.0f, current ? 1.4f : 1.0f);
                g.setColour(doneStep ? juce::Colour(0xff63b37f) : text);
                g.setFont(monoFont(9.5f));
                g.drawText("0" + juce::String(i + 1), node.getX() + 8, node.getY(), 18, nodeH, juce::Justification::centredLeft, false);
                g.setColour(text);
                g.setFont(font(11.2f, current));
                g.drawText(stageShort(i), node.getX() + 26, node.getY(), node.getWidth() - 30, nodeH, juce::Justification::centredLeft, true);
                if (doneStep)
                {
                    g.setColour(juce::Colour(0xff63b37f));
                    g.setFont(monoFont(10.5f));
                    g.drawText(juce::String::fromUTF8("✓"), node.getRight() - 20, node.getY(), 16, nodeH, juce::Justification::centred, false);
                }
            }

            // 频谱 / 信号可视化面板
            auto viz = juce::Rectangle<int>(32, 208, w - 64, 100);
            g.setColour(juce::Colour(0xff101216));
            g.fillRoundedRectangle(viz.toFloat(), 5.0f);
            g.setColour(juce::Colour(0xff2c3038));
            g.drawRoundedRectangle(viz.toFloat().reduced(0.5f), 5.0f, 1.0f);

            {
                juce::Graphics::ScopedSaveState save(g);
                g.reduceClipRegion(viz.reduced(1));
                // 网格
                g.setColour(juce::Colour(0xff1f232a));
                for (int gx = viz.getX() + 24; gx < viz.getRight(); gx += 28)
                    g.fillRect(gx, viz.getY(), 1, viz.getHeight());
                g.fillRect(viz.getX(), viz.getCentreY(), viz.getWidth(), 1);
                g.setColour(juce::Colour(0xff2e333c));
                g.fillRect(viz.getX(), viz.getCentreY() - 10, viz.getWidth(), 1);
                g.fillRect(viz.getX(), viz.getCentreY() + 10, viz.getWidth(), 1);

                const int bars = 104;
                const float level = errorMode ? 0.12f : (0.22f + 0.78f * juce::jmax(p, 0.035f) * (0.55f + 0.45f * overall));
                const float usableW = (float) viz.getWidth() - 16.0f;
                for (int i = 0; i < bars; ++i)
                {
                    const float t = (float) i / (float) (bars - 1);
                    const float env = 0.32f + 0.68f * std::sin(juce::MathConstants<float>::pi * t);
                    const float a = 0.5f + 0.5f * std::sin((float) animSec * 3.1f + (float) i * 0.31f)
                                          * std::sin((float) animSec * 1.7f + (float) i * 0.13f + 1.2f);
                    const float b = 0.5f + 0.5f * std::sin((float) animSec * 5.4f + (float) i * 0.57f + 0.7f);
                    const float c = 0.5f + 0.5f * std::sin((float) animSec * 8.0f + (float) i * 0.19f + 2.1f);
                    float amp = juce::jlimit(0.02f, 1.0f, 0.50f * a + 0.32f * b + 0.14f * c + 0.08f);
                    amp *= env * juce::jlimit(0.08f, 1.0f, level);
                    const float bh = 6.0f + amp * ((float) viz.getHeight() - 26.0f);
                    const float bx = (float) viz.getX() + 8.0f + t * (usableW - 3.0f);
                    const juce::Colour col = errorMode
                        ? juce::Colour(0xffc96865).withAlpha(0.75f)
                        : juce::Colour(0xff6b9bd2).interpolatedWith(juce::Colour(0xff9184c8), t).withAlpha(0.88f);
                    g.setColour(col);
                    g.fillRoundedRectangle(bx, (float) viz.getCentreY() - bh * 0.5f, 2.4f, bh, 1.1f);
                }

                // 扫描线
                if (!errorMode)
                {
                    const float sx = (float) viz.getX() + 6.0f
                        + std::fmod((float) animSec * 68.0f, juce::jmax(1.0f, (float) viz.getWidth() - 12.0f));
                    g.setColour(accentCol.withAlpha(0.10f));
                    g.fillRect(sx - 5.0f, (float) viz.getY() + 6.0f, 10.0f, (float) viz.getHeight() - 12.0f);
                    g.setColour(juce::Colours::white.withAlpha(0.28f));
                    g.fillRect(sx, (float) viz.getY() + 6.0f, 1.4f, (float) viz.getHeight() - 12.0f);
                }
            }
            g.setColour(juce::Colour(0xff5f6670));
            g.setFont(monoFont(8.6f));
            g.drawText(errorMode ? "TRACE HALTED" : "SPECTRUM / LIVE TRACE",
                       viz.getX() + 10, viz.getY() + 6, 200, 14, juce::Justification::centredLeft, false);
            g.drawText("SIGNAL " + juce::String((int) std::lround((errorMode ? 0.0f : p) * 100.0f)).paddedLeft('0', 3),
                       viz.getRight() - 110, viz.getY() + 6, 100, 14, juce::Justification::centredRight, false);

            // 本阶段日志流
            auto logRect = juce::Rectangle<int>(32, 322, w - 64, 74);
            g.setColour(juce::Colour(0xff0e1014));
            g.fillRoundedRectangle(logRect.toFloat(), 5.0f);
            g.setColour(juce::Colour(0xff2a2e35));
            g.drawRoundedRectangle(logRect.toFloat().reduced(0.5f), 5.0f, 1.0f);
            {
                juce::Graphics::ScopedSaveState save(g);
                g.reduceClipRegion(logRect.reduced(1));
                const int maxLines = 4;
                const int showCount = juce::jmin(maxLines, logs.size());
                if (showCount == 0)
                {
                    g.setColour(juce::Colour(0xff5f6670));
                    g.setFont(monoFont(10.5f));
                    g.drawText(juce::String::fromUTF8("› 等待工作进程事件流…"),
                               logRect.getX() + 12, logRect.getY() + 12, logRect.getWidth() - 24, 16,
                               juce::Justification::centredLeft, true);
                }
                else
                {
                    const int first = logs.size() - showCount;
                    for (int i = 0; i < showCount; ++i)
                    {
                        const auto& line = logs[first + i];
                        const int y = logRect.getY() + 8 + i * 15;
                        g.setColour(errorMode ? juce::Colour(0xffc96865) : accentCol);
                        g.setFont(monoFont(10.4f));
                        g.drawText(juce::String::fromUTF8("›"), logRect.getX() + 10, y, 12, 14, juce::Justification::centredLeft, false);
                        g.setColour(i == showCount - 1 ? juce::Colour(0xffcfd4dc) : juce::Colour(0xff8b929d));
                        g.setFont(monoFont(10.4f));
                        g.drawText(line, logRect.getX() + 24, y, logRect.getWidth() - 36, 14,
                                   juce::Justification::centredLeft, true);
                    }
                }
            }

            // 底部状态与唯一按钮
            g.setColour(juce::Colour(0xff6d747f));
            g.setFont(font(10.3f));
            g.drawText(juce::String::fromUTF8("独立工作进程 ") + processLabel
                           + juce::String::fromUTF8("  ·  取消将立即终止全部进程与计算"),
                       32, 416, w - 64 - 160, 36, juce::Justification::centredLeft, true);
        }

        void resized() override
        {
            cancelBtn.setBounds(getWidth() - 32 - 146, 414, 146, 36);
        }
    };

    class RemixStageWindow : public juce::DialogWindow
    {
    public:
        RemixStageWindow(RemixStageContent* content, juce::Component* ownerComp, const juce::String& title)
            : juce::DialogWindow("DJ Remix · " + title, juce::Colour(0xff13151a), false, true)
        {
            setUsingNativeTitleBar(false);
            setTitleBarButtonsRequired(0, false);
            setTitleBarHeight(0);
            setResizable(false, false);
            setContentOwned(content, true);
            setSize(740, 470);
            if (ownerComp != nullptr && ownerComp->isShowing())
                centreAroundComponent(ownerComp, 740, 470);
            else
                centreWithSize(740, 470);
            setAlwaysOnTop(true);
            setVisible(true);
            enterModalState(true, nullptr, false);
        }

        void closeButtonPressed() override {}
        bool keyPressed(const juce::KeyPress& k) override
        {
            return k == juce::KeyPress::escapeKey || k == juce::KeyPress::returnKey;
        }
    };

    // =========================================================================
    // RemixController::Impl
    // =========================================================================
    struct RemixController::Impl : private juce::Timer
    {
        RemixController* owner = nullptr;
        juce::Component* ownerComp = nullptr;

        std::unique_ptr<juce::ChildProcess> child;
        juce::File jobDir, jobFile, eventsFile, resultFile, sourceWavFile, workDataDir, outputDir, logDir, jobRoot;

        struct StageState
        {
            bool reached = false;
            bool shown = false;
            RemixEvent latest;
            juce::StringArray logs;
        };
        std::array<StageState, kStageCount> stages;

        std::unique_ptr<RemixStageWindow> activeWindow;
        RemixStageContent* activeContent = nullptr;
        int currentStep = -1;
        int maxStepSeen = -1;
        juce::int64 eventsReadOffset = 0;
        int workerPid = 0;
        bool running = false;
        bool workerFinished = false;
        bool cancelPending = false;
        bool errorShown = false;
        RemixJobResult finalResult;
        juce::String finalError;
        double startWallSec = 0.0;
        double stepShownSec = 0.0;
        double deadSinceSec = 0.0;

        ~Impl() override
        {
            shutdown();
        }

        void notifyStatus(const juce::String& msg)
        {
            if (owner != nullptr && owner->onStatus)
                owner->onStatus(msg);
        }

        void closeActivePopup()
        {
            if (activeWindow != nullptr)
            {
                auto* w = activeWindow.release();
                activeContent = nullptr;
                w->setVisible(false);
                w->exitModalState(0);
                juce::MessageManager::callAsync([w] { delete w; });
            }
            activeContent = nullptr;
            currentStep = -1;
        }

        void cleanupJobDir()
        {
            if (jobDir != juce::File() && jobDir.exists())
                jobDir.deleteRecursively();
            jobDir = juce::File();
            jobFile = juce::File();
            eventsFile = juce::File();
            resultFile = juce::File();
            sourceWavFile = juce::File();
            workDataDir = juce::File();
        }

        void resetState()
        {
            stages = {};
            currentStep = -1;
            maxStepSeen = -1;
            eventsReadOffset = 0;
            workerPid = 0;
            workerFinished = false;
            cancelPending = false;
            errorShown = false;
            finalResult = {};
            finalError = {};
            deadSinceSec = 0.0;
        }

        bool start(const RemixConfig& cfg, const Project& project, const ProjectStore& store,
                   juce::Component* ownerComponent, int selectedTrack)
        {
            if (running)
                return false;
            ownerComp = ownerComponent;
            resetState();
            cleanupJobDir();

            const auto stamp = juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S");
            const auto uniqueSuffix = juce::Uuid().toString().substring(0, 6);
            jobRoot = store.dataDir().getChildFile("remix_jobs");
            jobRoot.createDirectory();
            jobDir = jobRoot.getChildFile("remix_" + stamp + "_" + uniqueSuffix);
            if (!jobDir.createDirectory())
            {
                notifyStatus(juce::String::fromUTF8("无法创建 DJ Remix 临时目录，请检查数据目录权限与磁盘空间。"));
                return false;
            }
            workDataDir = jobDir.getChildFile("work_data");
            workDataDir.createDirectory();
            eventsFile = jobDir.getChildFile("events.jsonl");
            resultFile = jobDir.getChildFile("result.json");
            jobFile = jobDir.getChildFile("job.json");
            outputDir = store.projectsDir();
            outputDir.createDirectory();
            logDir = store.dataDir().getChildFile("remix_logs");
            logDir.createDirectory();

            juce::String sourceName;
            if (cfg.trackIndex >= 0)
            {
                sourceWavFile = jobDir.getChildFile("source.wav");
                if (!renderTrackSource(store, project, cfg.trackIndex, sourceWavFile, sourceName))
                {
                    notifyStatus(juce::String::fromUTF8("无法把所选轨道渲染为 Remix 音频源（请确认轨道内有有效音频片段）。"));
                    cleanupJobDir();
                    return false;
                }
                if (sourceName.isEmpty())
                    sourceName = "轨道 " + juce::String(cfg.trackIndex + 1);
            }
            else
            {
                if (!cfg.externalFile.existsAsFile())
                {
                    notifyStatus(juce::String::fromUTF8("所选外部音频文件不存在。"));
                    cleanupJobDir();
                    return false;
                }
                sourceWavFile = cfg.externalFile;
                sourceName = cfg.externalFile.getFileNameWithoutExtension();
            }

            {
                // 堆上创建并交给 var 接管所有权，避免 var 释放栈对象
                auto* jobObj = new juce::DynamicObject();
                jobObj->setProperty("sourceWav", sourceWavFile.getFullPathName());
                jobObj->setProperty("sourceName", sourceName);
                jobObj->setProperty("preset", cfg.preset);
                jobObj->setProperty("keepReference", cfg.keepReference);
                jobObj->setProperty("addDrumLayer", cfg.addDrumLayer);
                jobObj->setProperty("refineWhisper", cfg.refineWhisper);
                jobObj->setProperty("useGpu", cfg.useGpu);
                jobObj->setProperty("useSpecialistModel", cfg.useSpecialistModel);
                jobObj->setProperty("useStemCache", true);
                jobObj->setProperty("cacheDir", store.dataDir().getChildFile("remix_cache").getFullPathName());
                jobObj->setProperty("outputDir", outputDir.getFullPathName());
                jobObj->setProperty("logDir", logDir.getFullPathName());
                jobObj->setProperty("workDataDir", workDataDir.getFullPathName());
                jobFile.replaceWithText(juce::JSON::toString(juce::var(jobObj), true));
            }
            eventsFile.deleteFile();
            resultFile.deleteFile();

            child = std::make_unique<juce::ChildProcess>();
            juce::StringArray cmd;
            cmd.add(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName());
            cmd.add("--dj-remix-worker");
            cmd.add(jobFile.getFullPathName());
            cmd.add(eventsFile.getFullPathName());
            cmd.add(resultFile.getFullPathName());
            if (!child->start(cmd, 0))
            {
                notifyStatus(juce::String::fromUTF8("无法启动 DJ Remix 独立工作进程。"));
                child.reset();
                cleanupJobDir();
                return false;
            }
            workerPid = 0;
            running = true;
            startWallSec = juce::Time::getMillisecondCounterHiRes() * 0.001;
            deadSinceSec = 0.0;
            startTimer(70);

            StageState& s0 = stages[0];
            s0.reached = true;
            s0.latest.step = 0;
            s0.latest.stepCount = kStageCount;
            s0.latest.stepProgress = 0.02f;
            s0.latest.overallProgress = 0.01f;
            s0.latest.title = stageTitle(0);
            s0.latest.detail = juce::String::fromUTF8("独立工作进程已启动，正在读取音频并分析节拍与能量曲线…");
            s0.latest.level = 0;
            s0.latest.elapsedSec = 0.0;
            s0.logs.add(juce::String::fromUTF8("独立工作进程已启动"));

            notifyStatus(juce::String::fromUTF8("DJ Remix 独立工作进程已启动，正在解析音频…"));
            return true;
        }

        void openPopup(int s, double nowSec)
        {
            if (s < 0 || s >= kStageCount)
                return;
            stages[(size_t) s].shown = true;
            currentStep = s;
            stepShownSec = nowSec;
            auto* content = new RemixStageContent(s, stages[(size_t) s].latest, stages[(size_t) s].logs,
                                                  [this] { cancelPending = true; });
            content->setProcessLabel(juce::String::fromUTF8("工作进程已隔离"));
            activeContent = content;
            activeWindow = std::make_unique<RemixStageWindow>(content, ownerComp, stageTitle(s));
        }

        void showErrorPopup(const juce::String& message)
        {
            const auto err = message.isNotEmpty() ? message : juce::String::fromUTF8("DJ Remix 工作进程失败，未返回具体原因。");
            errorShown = true;
            if (activeContent != nullptr)
            {
                activeContent->setErrorMessage(err);
                return;
            }
            const int s = juce::jlimit(0, kStageCount - 1, juce::jmax(0, maxStepSeen));
            RemixEvent e;
            e.step = s;
            e.stepCount = kStageCount;
            e.stepProgress = 0.0f;
            e.overallProgress = 0.0f;
            e.title = juce::String::fromUTF8("DJ Remix 中止");
            e.detail = err;
            juce::StringArray errLogs;
            errLogs.add(juce::String::fromUTF8("错误：") + err);
            auto* content = new RemixStageContent(s, e, errLogs, [this] { cancelPending = true; });
            content->setProcessLabel(juce::String::fromUTF8("工作进程已隔离"));
            content->setErrorMessage(err);
            activeContent = content;
            activeWindow = std::make_unique<RemixStageWindow>(content, ownerComp, juce::String::fromUTF8("DJ Remix 中止"));
        }

        void handleEvent(const juce::DynamicObject& o, double nowSec)
        {
            const int step = juce::jlimit(0, kStageCount - 1, (int) o.getProperty("step"));
            maxStepSeen = juce::jmax(maxStepSeen, step);
            auto& st = stages[(size_t) step];
            st.reached = true;
            RemixEvent e;
            e.step = step;
            e.stepCount = kStageCount;
            e.stepProgress = juce::jlimit(0.0f, 1.0f, (float) (double) o.getProperty("stepProgress"));
            e.overallProgress = juce::jlimit(0.0f, 1.0f, (float) (double) o.getProperty("overallProgress"));
            e.title = o.getProperty("title").toString();
            if (e.title.isEmpty())
                e.title = stageTitle(step);
            e.detail = o.getProperty("detail").toString();
            e.logLine = o.getProperty("logLine").toString();
            e.level = (int) o.getProperty("level");
            e.elapsedSec = (double) o.getProperty("elapsedSec");
            st.latest = e;
            if (e.logLine.isNotEmpty() && (st.logs.isEmpty() || st.logs[st.logs.size() - 1] != e.logLine))
                st.logs.add(e.logLine);
        }

        void readEvents()
        {
            if (!eventsFile.existsAsFile())
                return;
            juce::FileInputStream in (eventsFile);
            if (!in.openedOk())
                return;
            const juce::int64 total = in.getTotalLength();
            if (total <= eventsReadOffset)
                return;
            const juce::int64 remain = total - eventsReadOffset;
            if (remain <= 0 || remain > 4 * 1024 * 1024)
                return;
            if (!in.setPosition(eventsReadOffset))
                return;
            juce::MemoryBlock block;
            block.setSize((size_t) remain);
            const int got = in.read(block.getData(), (int) remain);
            if (got <= 0)
                return;
            const char* data = static_cast<const char*>(block.getData());
            int lastNewline = -1;
            for (int i = got - 1; i >= 0; --i)
            {
                if (data[i] == '\n')
                {
                    lastNewline = i;
                    break;
                }
            }
            if (lastNewline < 0)
                return; // 最后一行仍在写入，等下一拍拿到完整行

            const juce::String chunk = juce::String::fromUTF8(data, lastNewline + 1);
            eventsReadOffset += (juce::int64) lastNewline + 1;
            juce::StringArray lines;
            lines.addLines(chunk);
            const double nowSec = juce::Time::getMillisecondCounterHiRes() * 0.001;
            int okCount = 0, failCount = 0;
            juce::String lastError;
            for (const auto& rawLine : lines)
            {
                const auto line = rawLine.trim();
                if (line.isEmpty())
                    continue;
                juce::var parsed;
                const auto parseResult = juce::JSON::parse(line, parsed);
                auto* o = parsed.getDynamicObject();
                if (o == nullptr)
                {
                    ++failCount;
                    lastError = parseResult.getErrorMessage();
                    continue;
                }
                ++okCount;
                handleEvent(*o, nowSec);
            }
            if (juce::SystemStats::getEnvironmentVariable("SHENGLAN_REMIX_TRACE", "").isNotEmpty())
            {
                const auto line = "t=" + juce::String(nowSec, 3)
                    + " total=" + juce::String(total)
                    + " offset=" + juce::String(eventsReadOffset)
                    + " lines=" + juce::String(lines.size())
                    + " ok=" + juce::String(okCount)
                    + " fail=" + juce::String(failCount)
                    + (lastError.isNotEmpty() ? " err=" + lastError : juce::String())
                    + "\n";
                const auto traceFile = jobDir.getChildFile("ui_trace.log");
                traceFile.appendText(line, true, false, "\n");
            }
        }

        bool readResultFile()
        {
            if (!resultFile.existsAsFile())
                return false;
            const auto parsed = juce::JSON::parse(resultFile.loadFileAsString());
            auto* o = parsed.getDynamicObject();
            if (o == nullptr)
                return false;
            RemixJobResult r;
            r.ok = (bool) o->getProperty("ok");
            r.cancelled = (bool) o->getProperty("cancelled");
            r.error = o->getProperty("error").toString();
            r.title = o->getProperty("title").toString();
            r.summary = o->getProperty("summary").toString();
            r.diagnostics = o->getProperty("diagnostics").toString();
            r.preset = o->getProperty("preset").toString();
            r.bpm = (double) o->getProperty("bpm");
            r.bpmConfidence = (double) o->getProperty("bpmConfidence");
            r.durationSec = (double) o->getProperty("durationSec");
            r.trackCount = (int) o->getProperty("trackCount");
            r.clipCount = (int) o->getProperty("clipCount");
            r.specialistUsed = (bool) o->getProperty("specialistUsed");
            r.specialistSummary = o->getProperty("specialistSummary").toString();
            r.projectFile = juce::File(o->getProperty("projectFile").toString());
            r.logFile = juce::File(o->getProperty("logFile").toString());
            r.planFile = juce::File(o->getProperty("planFile").toString());
            if (r.ok && !r.projectFile.existsAsFile())
            {
                r.ok = false;
                r.error = juce::String::fromUTF8("生成的工程文件不存在，可能磁盘空间不足或保存失败。");
            }
            if (!r.ok && r.error.isEmpty())
                r.error = juce::String::fromUTF8("DJ Remix 工作进程返回失败，但未提供具体原因。");
            finalResult = r;
            return true;
        }

        void synthesizeMissingStages()
        {
            for (int s = 0; s < kStageCount; ++s)
            {
                auto& st = stages[(size_t) s];
                if (!st.reached)
                {
                    st.reached = true;
                    RemixEvent e;
                    e.step = s;
                    e.stepCount = kStageCount;
                    e.stepProgress = 1.0f;
                    e.overallProgress = (float) (s + 1) / (float) kStageCount;
                    e.title = stageTitle(s);
                    e.detail = juce::String::fromUTF8("阶段已完成（工作进程未单独上报该阶段事件，结果已确认写入）。");
                    e.level = 1;
                    st.latest = e;
                    st.logs.add(juce::String::fromUTF8("阶段已完成"));
                }
            }
            if (stages[6].logs.isEmpty() && finalResult.logFile.getFullPathName().isNotEmpty())
                stages[6].logs.add(juce::String::fromUTF8("日志与计划已保存：") + finalResult.logFile.getFileName());
        }

        void checkWorkerExit(double nowSec)
        {
            if (workerFinished || child == nullptr)
                return;
            if (child->isRunning())
            {
                deadSinceSec = 0.0;
                return;
            }
            if (deadSinceSec <= 0.0)
                deadSinceSec = nowSec;
            if (readResultFile())
            {
                workerFinished = true;
                if (finalResult.ok)
                    synthesizeMissingStages();
                return;
            }
            // 进程已退出但结果文件还没出现：最多等 0.6s（防止极端情况下文件刷盘延迟）
            if (nowSec - deadSinceSec > 0.6)
            {
                workerFinished = true;
                finalResult = {};
                finalResult.ok = false;
                finalResult.error = juce::String::fromUTF8("DJ Remix 工作进程异常退出，且未生成结果文件。");
            }
        }

        void completeSuccess()
        {
            running = false;
            stopTimer();
            const RemixJobResult result = finalResult;
            closeActivePopup();
            cleanupJobDir();
            resetState();
            if (owner != nullptr && owner->onCompleted)
                owner->onCompleted(result);
        }

        void handleCancelNow()
        {
            running = false;
            stopTimer();
            closeActivePopup();
            if (child != nullptr)
            {
                if (child->isRunning())
                    child->kill();
                if (!child->waitForProcessToFinish(1500) && child->isRunning())
                    child->kill();
                child.reset();
            }
            cleanupJobDir();
            resetState();
            if (owner != nullptr && owner->onCancelled)
                owner->onCancelled();
        }

        void handleCloseError()
        {
            const auto err = finalResult.error;
            running = false;
            stopTimer();
            closeActivePopup();
            if (child != nullptr)
            {
                if (child->isRunning())
                {
                    child->kill();
                    child->waitForProcessToFinish(800);
                }
                child.reset();
            }
            cleanupJobDir();
            resetState();
            if (owner != nullptr && owner->onFailed)
                owner->onFailed(err);
        }

        void tickUi(double nowSec)
        {
            if (errorShown)
                return;

            if (activeWindow == nullptr)
            {
                if (workerFinished && !finalResult.ok)
                {
                    showErrorPopup(finalResult.error);
                    return;
                }
                int next = -1;
                for (int i = 0; i < kStageCount; ++i)
                {
                    if (stages[(size_t) i].reached && !stages[(size_t) i].shown)
                    {
                        next = i;
                        break;
                    }
                }
                if (next >= 0)
                {
                    openPopup(next, nowSec);
                    return;
                }
                if (workerFinished)
                    completeSuccess();
                return;
            }

            const int s = currentStep;
            if (s < 0 || s >= kStageCount)
                return;
            const bool done = (maxStepSeen > s) || workerFinished;
            RemixEvent shownEvent = stages[(size_t) s].latest;
            if (done)
            {
                shownEvent.step = s;
                shownEvent.stepProgress = 1.0f;
                shownEvent.overallProgress = juce::jmax(shownEvent.overallProgress,
                                                        (float) (s + 1) / (float) kStageCount);
                if (shownEvent.detail.isEmpty())
                    shownEvent.detail = juce::String::fromUTF8("阶段完成");
            }
            if (activeContent != nullptr)
                activeContent->setEvent(shownEvent, stages[(size_t) s].logs);

            const double heldMs = (nowSec - stepShownSec) * 1000.0;
            if (done && heldMs >= kMinStageMs)
            {
                closeActivePopup();
                if (workerFinished)
                {
                    if (!finalResult.ok)
                    {
                        showErrorPopup(finalResult.error);
                        return;
                    }
                    bool remaining = false;
                    for (int i = 0; i < kStageCount; ++i)
                        if (stages[(size_t) i].reached && !stages[(size_t) i].shown)
                            remaining = true;
                    if (!remaining)
                        completeSuccess();
                }
            }
        }

        void timerCallback() override
        {
            if (cancelPending)
            {
                cancelPending = false;
                if (errorShown)
                    handleCloseError();
                else
                    handleCancelNow();
                return;
            }
            if (!running || child == nullptr)
                return;

            const double nowSec = juce::Time::getMillisecondCounterHiRes() * 0.001;
            readEvents();
            checkWorkerExit(nowSec);
            if (!running)
                return;

            // 让配置对话框先完全关闭，再弹出第一个阻断状态窗
            if (nowSec - startWallSec < 0.22)
                return;
            tickUi(nowSec);
        }

        void shutdown()
        {
            stopTimer();
            running = false;
            cancelPending = false;
            errorShown = false;
            if (activeWindow != nullptr)
            {
                auto* w = activeWindow.release();
                activeContent = nullptr;
                w->setVisible(false);
                w->exitModalState(0);
                juce::MessageManager::callAsync([w] { delete w; });
            }
            activeContent = nullptr;
            currentStep = -1;
            if (child != nullptr)
            {
                if (child->isRunning())
                {
                    child->kill();
                    if (!child->waitForProcessToFinish(1200) && child->isRunning())
                        child->kill();
                }
                child.reset();
            }
            cleanupJobDir();
            resetState();
            ownerComp = nullptr;
        }
    };

    RemixController::RemixController()
        : impl(std::make_unique<Impl>())
    {
        impl->owner = this;
    }

    RemixController::~RemixController()
    {
        if (impl != nullptr)
        {
            impl->owner = nullptr;
            impl->shutdown();
        }
    }

    bool RemixController::start(const RemixConfig& cfg, const Project& project, const ProjectStore& store,
                                juce::Component* ownerComponent, int selectedTrack)
    {
        return impl != nullptr && impl->start(cfg, project, store, ownerComponent, selectedTrack);
    }

    void RemixController::shutdown()
    {
        if (impl != nullptr)
            impl->shutdown();
    }

    bool RemixController::isRunning() const
    {
        return impl != nullptr && impl->running;
    }
}