#include "StageMode.h"
#include "Theme.h"
#include <thread>

namespace sl::ui
{
    StageModePanel::StageModePanel(ProjectStore& s, AudioEngine& e, Project& p)
        : store(s), engine(e), project(p)
    {
        runtime = std::make_shared<SpecialistRuntime>();

        auto styleBtn = [this](juce::TextButton& b)
        {
            b.setColour(juce::TextButton::buttonColourId, panel2());
            b.setColour(juce::TextButton::buttonOnColourId, accent().withAlpha(0.42f));
            b.setColour(juce::TextButton::textColourOffId, text());
            b.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
            addAndMakeVisible(b);
        };
        for (auto* b : { &prevBtn, &nextBtn, &stopBtn, &autoBtn, &aiBtn, &allLeadBtn, &clearLeadBtn })
            styleBtn(*b);
        autoBtn.setToggleState(true, juce::dontSendNotification);

        prevBtn.onClick = [this] { if (!programs.empty()) selectProgram(juce::jmax(0, selectedProgram - 1)); };
        nextBtn.onClick = [this] { playNext(); };
        stopBtn.onClick = [this] { stopPlayback(); };
        autoBtn.onClick = [this]
        {
            autoAdvance = !autoAdvance;
            autoBtn.setToggleState(autoAdvance, juce::dontSendNotification);
            autoBtn.setButtonText(autoAdvance ? "自动衔接：开" : "自动衔接：关");
            repaint();
        };
        aiBtn.onClick = [this] { requestAiPlan(); };
        allLeadBtn.onClick = [this]
        {
            for (size_t i = 0; i < channels.size(); ++i)
            {
                channels[i].lead = true;
                if (i < leadBtns.size()) leadBtns[i]->setToggleState(true, juce::dontSendNotification);
            }
            repaint();
        };
        clearLeadBtn.onClick = [this]
        {
            for (size_t i = 0; i < channels.size(); ++i)
            {
                channels[i].lead = false;
                if (i < leadBtns.size()) leadBtns[i]->setToggleState(false, juce::dontSendNotification);
            }
            repaint();
        };

        auto styleEdit = [this](juce::TextEditor& ed, bool multiline)
        {
            ed.setMultiLine(multiline, multiline);
            ed.setReturnKeyStartsNewLine(multiline);
            ed.setFont(font(12.5f));
            ed.setColour(juce::TextEditor::backgroundColourId, panel2());
            ed.setColour(juce::TextEditor::textColourId, text());
            ed.setColour(juce::TextEditor::outlineColourId, stroke());
            ed.setColour(juce::TextEditor::focusedOutlineColourId, accent());
            ed.setColour(juce::TextEditor::highlightColourId, accent().withAlpha(0.35f));
            addAndMakeVisible(ed);
        };
        styleEdit(sceneEdit, true);
        styleEdit(atmosphereEdit, true);
        styleEdit(resultEdit, true);
        resultEdit.setReadOnly(true);
        sceneEdit.setTextToShowWhenEmpty("例如：校园歌手大赛决赛 / 生日派对 / 小型 livehouse", dim());
        atmosphereEdit.setTextToShowWhenEmpty("例如：开场热烈、中段抒情、结尾大合唱", dim());

        refreshFromProject();
        rebuildChannels();
        startTimerHz(10);
    }

    StageModePanel::~StageModePanel()
    {
        stopTimer();
        if (analysisCancel) analysisCancel->store(true);
        engine.stopPlayback();
        if (runtime) runtime->shutdown();
    }

    void StageModePanel::refreshFromProject()
    {
        programs.clear();
        int n = 0;
        for (auto& t : project.tracks)
        {
            if (t.kind != "audio" || t.clips.empty()) continue;
            Program p;
            p.id = "p" + juce::String(n + 1);
            p.trackId = t.id;
            p.title = t.name.isNotEmpty() ? t.name : ("节目 " + juce::String(n + 1));
            if (t.role == "vocal") p.kind = "vocal";
            p.gapSec = 8.0;
            p.fader = 0.80;
            programs.push_back(p);
            ++n;
        }
        selectedProgram = programs.empty() ? -1 : 0;
        if (selectedProgram >= 0) {
            auto* tr = project.findTrack(programs[(size_t)selectedProgram].trackId);
            if (tr != nullptr)
                for (auto& c : tr->clips)
                    if (c.kind == "audio") { programs[(size_t)selectedProgram].fader = tr->volume; break; }
        }
        // 导入/载入音频后立即在后台分析，不阻塞舞台模式打开与节目编辑。
        startAsyncAnalysis();
    }

    const TrackAudioAnalysis* StageModePanel::analysisForTrack(const juce::String& trackId) const
    {
        for (const auto& pr : programs)
            if (pr.trackId == trackId && pr.analysisState == "done" && pr.analysis.ok)
                return &pr.analysis;
        return nullptr;
    }

    bool StageModePanel::anyAnalysisPending() const
    {
        for (const auto& pr : programs)
            if (pr.analysisState == "pending" || pr.analysisState == "running") return true;
        return false;
    }

    void StageModePanel::startAsyncAnalysis()
    {
        if (analysisCancel) analysisCancel->store(true);
        analysisCancel = std::make_shared<std::atomic<bool>>(false);
        if (programs.empty())
        {
            stageStatus = "待机：工程里没有音频节目";
            return;
        }
        struct AnalysisJob
        {
            juce::String trackId, title;
            double projectBpm = 120.0;
            std::vector<TrackClipRef> clips;
        };
        std::vector<AnalysisJob> jobs;
        jobs.reserve(programs.size());
        for (const auto& pr : programs)
        {
            AnalysisJob j;
            j.trackId = pr.trackId;
            j.title = pr.title;
            j.projectBpm = project.bpm;
            if (auto* tr = project.findTrack(pr.trackId))
            {
                for (const auto& c : tr->clips)
                {
                    if (c.kind != "audio" || c.assetId.isEmpty()) continue;
                    const auto file = store.getAssetFile(c.assetId);
                    if (!file.existsAsFile()) continue;
                    TrackClipRef ref;
                    ref.file = file;
                    ref.startBeat = c.startBeats;
                    ref.offsetSec = c.offsetSec;
                    ref.durationSec = c.durationSec;
                    ref.gain = c.gain;
                    ref.fadeInSec = c.fadeInSec;
                    ref.fadeOutSec = c.fadeOutSec;
                    j.clips.push_back(ref);
                }
            }
            jobs.push_back(std::move(j));
        }
        stageStatus = "正在异步分析音频 0/" + juce::String((int)jobs.size()) + "（可继续编辑节目）";
        const auto cancelFlag = analysisCancel;
        juce::Component::SafePointer<StageModePanel> safe(this);
        std::thread([safe, jobs = std::move(jobs), cancelFlag]() mutable
        {
            int completed = 0;
            for (auto& job : jobs)
            {
                if (cancelFlag->load()) return;
                juce::MessageManager::callAsync([safe, trackId = job.trackId, title = job.title, completed, total = (int)jobs.size()]
                {
                    if (safe == nullptr) return;
                    auto* p = safe.getComponent();
                    for (auto& pr : p->programs)
                        if (pr.trackId == trackId) { pr.analysisState = "running"; break; }
                    if (!p->playing)
                        p->stageStatus = "正在异步分析音频 " + juce::String(completed) + "/" + juce::String(total) + "：" + title;
                    p->repaint();
                });
                TrackAudioAnalysis res = analyzeTrackAudio(job.clips, job.projectBpm, true);
                if (cancelFlag->load()) return;
                ++completed;
                juce::MessageManager::callAsync([safe, trackId = job.trackId, res, completed, total = (int)jobs.size()]
                {
                    if (safe == nullptr) return;
                    auto* p = safe.getComponent();
                    for (auto& pr : p->programs)
                    {
                        if (pr.trackId != trackId) continue;
                        pr.analysis = res;
                        pr.analysisState = res.ok ? "done" : "failed";
                        pr.analysisError = res.error;
                        break;
                    }
                    if (!p->playing)
                    {
                        if (completed >= total)
                        {
                            int okCount = 0;
                            for (const auto& pr : p->programs) if (pr.analysisState == "done") ++okCount;
                            p->stageStatus = "分析完成 " + juce::String(okCount) + "/" + juce::String(total)
                                + " · 待机：选择节目后点击「下一首」";
                        }
                        else
                            p->stageStatus = "正在异步分析音频 " + juce::String(completed) + "/" + juce::String(total);
                    }
                    p->repaint();
                });
            }
        }).detach();
    }

    void StageModePanel::rebuildChannels()
    {
        channels.clear();
        for (auto& t : project.tracks)
        {
            if (t.kind != "audio") continue;
            if (t.role != "vocal" && t.role != "lead" && t.role != "harmony" && t.role != "other") continue;
            Channel c;
            c.id = "ch" + juce::String((int)channels.size() + 1);
            c.name = t.name.isNotEmpty() ? t.name : ("输入 " + juce::String((int)channels.size() + 1));
            c.remark = c.name;
            c.trackId = t.id;
            channels.push_back(c);
            if (channels.size() >= 6) break;
        }
        if (channels.empty())
        {
            for (int i = 0; i < 2; ++i)
            {
                Channel c;
                c.id = "ch" + juce::String(i + 1);
                c.name = "麦克风输入 " + juce::String(i + 1);
                c.remark = "主演" + juce::String(i + 1);
                channels.push_back(c);
            }
        }
        remarkEdits.clear();
        leadBtns.clear();
        for (size_t i = 0; i < channels.size(); ++i)
        {
            auto ed = std::make_unique<juce::TextEditor>();
            ed->setFont(font(12.0f));
            ed->setColour(juce::TextEditor::backgroundColourId, panel2());
            ed->setColour(juce::TextEditor::textColourId, text());
            ed->setColour(juce::TextEditor::outlineColourId, stroke());
            ed->setColour(juce::TextEditor::focusedOutlineColourId, accent());
            ed->setText(channels[i].remark, false);
            const size_t idx = i;
            ed->onTextChange = [this, idx, wptr = juce::Component::SafePointer<juce::TextEditor>(ed.get())]
            {
                if (wptr != nullptr && idx < channels.size())
                    channels[idx].remark = wptr->getText();
            };
            addAndMakeVisible(*ed);
            remarkEdits.push_back(std::move(ed));

            auto b = std::make_unique<juce::TextButton>("主演");
            b->setClickingTogglesState(true);
            b->setColour(juce::TextButton::buttonColourId, panel2());
            b->setColour(juce::TextButton::buttonOnColourId, accent().withAlpha(0.50f));
            b->setColour(juce::TextButton::textColourOffId, text());
            b->setColour(juce::TextButton::textColourOnId, juce::Colours::white);
            b->setToggleState(channels[i].lead, juce::dontSendNotification);
            b->onClick = [this, idx, raw = b.get()]
            {
                if (idx < channels.size())
                {
                    channels[idx].lead = raw->getToggleState();
                    repaint();
                }
            };
            addAndMakeVisible(*b);
            leadBtns.push_back(std::move(b));
        }
    }

    void StageModePanel::layoutChannelRows()
    {
        const auto r = channelPanelRect();
        const int rowH = 30;
        for (size_t i = 0; i < channels.size(); ++i)
        {
            const int y = r.getY() + 52 + (int)i * (rowH + 4);
            if (i < remarkEdits.size())
                remarkEdits[i]->setBounds(r.getX() + 152, y, r.getWidth() - 152 - 82, 26);
            if (i < leadBtns.size())
                leadBtns[i]->setBounds(r.getRight() - 74, y, 62, 26);
        }
    }

    juce::Rectangle<int> StageModePanel::programListRect() const
    {
        return { 12, 84, 300, getHeight() - 100 };
    }
    juce::Rectangle<int> StageModePanel::programRowRect(int idx) const
    {
        const auto list = programListRect();
        return { list.getX() + 10, list.getY() + idx * 58, list.getWidth() - 20, 52 };
    }
    juce::Rectangle<int> StageModePanel::editPanelRect() const
    {
        return { 324, 42, 350, getHeight() - 58 };
    }
    juce::Rectangle<int> StageModePanel::aiPanelRect() const
    {
        const int x = 686, w = getWidth() - 698;
        return { x, 42, w, 300 };
    }
    juce::Rectangle<int> StageModePanel::channelPanelRect() const
    {
        const int x = 686, w = getWidth() - 698;
        return { x, 354, w, getHeight() - 370 };
    }

    void StageModePanel::resized()
    {
        const auto mid = editPanelRect();
        prevBtn.setBounds(mid.getX() + 12, mid.getY() + 10, 100, 28);
        nextBtn.setBounds(mid.getX() + 118, mid.getY() + 10, 110, 28);
        stopBtn.setBounds(mid.getX() + 234, mid.getY() + 10, 96, 28);
        autoBtn.setBounds(mid.getX() + 12, mid.getY() + 46, 150, 26);

        const auto ai = aiPanelRect();
        sceneEdit.setBounds(ai.getX() + 12, ai.getY() + 34, ai.getWidth() - 24, 34);
        atmosphereEdit.setBounds(ai.getX() + 12, ai.getY() + 92, ai.getWidth() - 24, 34);
        aiBtn.setBounds(ai.getX() + 12, ai.getY() + 132, 130, 28);
        resultEdit.setBounds(ai.getX() + 12, ai.getY() + 172, ai.getWidth() - 24, 116);

        const auto ch = channelPanelRect();
        allLeadBtn.setBounds(ch.getRight() - 214, ch.getY() + 10, 104, 26);
        clearLeadBtn.setBounds(ch.getRight() - 104, ch.getY() + 10, 92, 26);
        layoutChannelRows();
    }

    void StageModePanel::paint(juce::Graphics& g)
    {
        g.fillAll(bg());
        g.setColour(text());
        g.setFont(font(18.0f, true));
        g.drawText("傻瓜舞台模式", 16, 10, 200, 26, juce::Justification::centredLeft);
        g.setColour(dim());
        g.setFont(font(12.0f));
        g.drawText("不绑定硬件 · 音频后台异步分析 · 流程图式节目单 · 场景化 AI 建议 · 多通道主演标注", 170, 12, getWidth() - 350, 24, juce::Justification::centredLeft);
        g.setColour(accent());
        g.drawText(stageStatus, getWidth() - 450, 12, 436, 24, juce::Justification::centredRight);

        // 左：节目流程
        const auto left = juce::Rectangle<int>(12, 42, 300, getHeight() - 58);
        drawCard(g, left.toFloat(), 4.0f, panel(), stroke());
        g.setColour(text());
        g.setFont(font(13.5f, true));
        g.drawText("节目流程", left.getX() + 12, left.getY() + 8, 160, 24, juce::Justification::centredLeft);
        g.setColour(dim());
        g.setFont(font(11.0f));
        g.drawText("按顺序播放 · 点击选中", left.getRight() - 160, left.getY() + 10, 148, 20, juce::Justification::centredRight);

        if (programs.empty())
        {
            g.setColour(dim());
            g.setFont(font(12.5f));
            g.drawFittedText("工程里还没有音频轨。\n先导入歌曲到编曲视图，再回到这里生成节目流程。", left.reduced(18).withTrimmedTop(60), juce::Justification::topLeft, 4);
        }
        for (int i = 0; i < (int)programs.size() && i < 10; ++i)
        {
            const auto row = programRowRect(i).toFloat();
            const bool sel = (i == selectedProgram);
            const bool act = (i == activeProgram) && playing;
            drawCard(g, row, 4.0f, sel ? panel3() : (act ? accent().withAlpha(0.18f) : panel2()),
                     sel ? accent().withAlpha(0.85f) : (act ? accent() : stroke()));
            g.setColour(act ? accent() : dim());
            g.setFont(monoFont(11.5f));
            g.drawText(juce::String(i + 1).paddedLeft('0', 2), (int)row.getX() + 8, (int)row.getY() + 8, 24, 18, juce::Justification::centredLeft);
            g.setColour(text());
            g.setFont(font(13.0f, true));
            g.drawText(programs[(size_t)i].title, (int)row.getX() + 36, (int)row.getY() + 6, (int)row.getWidth() - 46, 22, juce::Justification::centredLeft, true);
            g.setColour(dim());
            g.setFont(font(11.0f));
            const auto& pr = programs[(size_t)i];
            juce::String sub = (pr.kind == "vocal" ? "演唱" : (pr.instrumentSource == "mic_acoustic" ? "乐器·话筒" : "乐器·直插"));
            sub << " · " << (pr.volumePreference == "push_to_top" ? "推到顶" : "常规");
            if (pr.analysisState == "done" && pr.analysis.ok)
            {
                if (pr.analysis.bpm > 0.0) sub << " · " << juce::String(pr.analysis.bpm, 0) << " BPM";
                sub << " · 能量 " << juce::String((int)std::llround(pr.analysis.energy * 100.0f)) << "%";
            }
            else if (pr.analysisState == "failed") sub << " · 分析失败";
            else sub << " · 分析中…";
            g.drawText(sub, (int)row.getX() + 36, (int)row.getY() + 27, (int)row.getWidth() - 46, 18, juce::Justification::centredLeft, true);
            if (act)
            {
                g.setColour(accent());
                g.drawText("演出中", (int)row.getRight() - 52, (int)row.getY() + 6, 44, 16, juce::Justification::centredRight);
            }
        }

        // 中：选中节目与衔接设置
        const auto mid = editPanelRect();
        drawCard(g, mid.toFloat(), 4.0f, panel(), stroke());
        g.setColour(dim());
        g.setFont(font(11.5f));
        g.drawText("当前节目（点击左侧节目块切换）", mid.getX() + 12, mid.getY() + 78, mid.getWidth() - 24, 18, juce::Justification::centredLeft);
        if (selectedProgram >= 0 && selectedProgram < (int)programs.size())
        {
            auto& pr = programs[(size_t)selectedProgram];
            g.setColour(text());
            g.setFont(font(16.0f, true));
            g.drawText(pr.title, mid.getX() + 12, mid.getY() + 100, mid.getWidth() - 24, 26, juce::Justification::centredLeft, true);

            auto chip = [&](juce::Rectangle<int> r, const juce::String& label, bool on)
            {
                drawCard(g, r.toFloat(), 4.0f, on ? accent().withAlpha(0.28f) : panel2(), on ? accent() : stroke());
                g.setColour(on ? juce::Colours::white : text());
                g.setFont(font(12.0f, on));
                g.drawText(label, r, juce::Justification::centred);
            };
            g.setColour(dim());
            g.setFont(font(11.5f));
            g.drawText("节目形式", mid.getX() + 12, mid.getY() + 140, 120, 18, juce::Justification::centredLeft);
            chip({ mid.getX() + 12, mid.getY() + 162, 154, 30 }, "演唱 / 人声", pr.kind == "vocal");
            chip({ mid.getX() + 176, mid.getY() + 162, 162, 30 }, "乐器演奏", pr.kind == "instrument");

            int y = mid.getY() + 204;
            if (pr.kind == "instrument")
            {
                g.setColour(dim());
                g.setFont(font(11.5f));
                g.drawText("乐器拾音方式", mid.getX() + 12, y, 160, 18, juce::Justification::centredLeft);
                chip({ mid.getX() + 12, y + 20, 154, 30 }, "话筒拾原声（自动消噪提亮）", pr.instrumentSource == "mic_acoustic");
                chip({ mid.getX() + 176, y + 20, 162, 30 }, "直插调音台 LINE", pr.instrumentSource == "line_di");
                y += 62;
            }
            g.setColour(dim());
            g.setFont(font(11.5f));
            g.drawText("音量偏好（模型与手动均遵守）", mid.getX() + 12, y, 240, 18, juce::Justification::centredLeft);
            chip({ mid.getX() + 12, y + 20, 154, 30 }, "保持常规动态", pr.volumePreference == "normal");
            chip({ mid.getX() + 176, y + 20, 162, 30 }, "推到顶（不压死）", pr.volumePreference == "push_to_top");
            y += 62;

            g.setColour(dim());
            g.setFont(font(11.5f));
            g.drawText("与下一首间隔（秒）", mid.getX() + 12, y, 200, 18, juce::Justification::centredLeft);
            drawCard(g, juce::Rectangle<float>((float)(mid.getX() + 12), (float)(y + 22), 34.0f, 28.0f), 4.0f, panel2(), stroke());
            g.setColour(text()); g.setFont(font(16.0f, true));
            g.drawText("-", mid.getX() + 12, y + 22, 34, 28, juce::Justification::centred);
            drawCard(g, juce::Rectangle<float>((float)(mid.getX() + 118), (float)(y + 22), 34.0f, 28.0f), 4.0f, panel2(), stroke());
            g.drawText("+", mid.getX() + 118, y + 22, 34, 28, juce::Justification::centred);
            g.setFont(monoFont(15.0f));
            g.drawText(juce::String((int)pr.gapSec) + " s", mid.getX() + 46, y + 22, 72, 28, juce::Justification::centred);
            g.setFont(font(11.0f));
            g.setColour(dim2());
            g.drawText("手动点击「下一首」时不受间隔限制", mid.getX() + 160, y + 22, 178, 28, juce::Justification::centredLeft, true);
            y += 62;

            g.setColour(dim());
            g.setFont(font(11.5f));
            g.drawText("本节目推子", mid.getX() + 12, y, 160, 18, juce::Justification::centredLeft);
            const juce::Rectangle<int> faderR(mid.getX() + 12, y + 24, mid.getWidth() - 24, 12);
            g.setColour(panel2()); g.fillRoundedRectangle(faderR.toFloat(), 5.0f);
            g.setColour(accent()); g.fillRoundedRectangle(faderR.withWidth(juce::jmax(6, (int)(faderR.getWidth() * (float)pr.fader))).toFloat(), 5.0f);
            g.setColour(text()); g.setFont(monoFont(12.0f));
            g.drawText(juce::String(pr.fader * 100.0, 0) + "%", mid.getX() + 12, y + 40, mid.getWidth() - 24, 20, juce::Justification::centredRight);
            g.setColour(dim()); g.setFont(font(11.0f));
            g.drawText("点击推子条任意位置可手动调整", mid.getX() + 12, y + 40, 240, 20, juce::Justification::centredLeft);

            // 底部：异步分析状态与真实特征摘要
            const int infoY = mid.getBottom() - 68;
            g.setColour(stroke()); g.drawHorizontalLine(infoY, (float)(mid.getX() + 12), (float)(mid.getRight() - 12));
            g.setColour(dim()); g.setFont(font(11.5f, true));
            g.drawText("音频异步分析（不阻塞界面）", mid.getX() + 12, infoY + 8, mid.getWidth() - 24, 18, juce::Justification::centredLeft);
            g.setColour(pr.analysisState == "failed" ? red() : (pr.analysisState == "done" ? accent() : amber()));
            g.setFont(font(11.5f));
            juce::String anaText;
            if (pr.analysisState == "done" && pr.analysis.ok)
                anaText = pr.analysis.summary;
            else if (pr.analysisState == "failed")
                anaText = "分析失败：" + (pr.analysisError.isNotEmpty() ? pr.analysisError : juce::String("无法读取音频"));
            else
                anaText = (pr.analysisState == "running" ? "后台分析中…" : "排队等待后台分析…");
            g.drawFittedText(anaText, mid.getX() + 12, infoY + 28, mid.getWidth() - 24, 34, juce::Justification::topLeft, 2);
        }

        // 右侧 AI
        const auto ai = aiPanelRect();
        drawCard(g, ai.toFloat(), 4.0f, panel(), stroke());
        g.setColour(text()); g.setFont(font(13.5f, true));
        g.drawText("AI 演出策划", ai.getX() + 12, ai.getY() + 8, 160, 24, juce::Justification::centredLeft);
        g.setColour(dim()); g.setFont(font(11.0f));
        g.drawText("场景", ai.getX() + 12, ai.getY() + 18, 60, 14, juce::Justification::centredLeft);
        g.drawText("气氛", ai.getX() + 12, ai.getY() + 76, 60, 14, juce::Justification::centredLeft);
        g.setColour(aiBusy ? amber() : (aiStatus.startsWith("失败") ? red() : dim()));
        g.setFont(font(11.5f));
        g.drawText(aiBusy ? "专项模型思考中…" : aiStatus, ai.getX() + 150, ai.getY() + 132, ai.getWidth() - 162, 28, juce::Justification::centredLeft, true);

        // 右下通道
        const auto ch = channelPanelRect();
        drawCard(g, ch.toFloat(), 4.0f, panel(), stroke());
        g.setColour(text()); g.setFont(font(13.5f, true));
        g.drawText("输入通道 / 麦克风", ch.getX() + 12, ch.getY() + 10, 170, 24, juce::Justification::centredLeft);
        g.setColour(dim()); g.setFont(font(11.0f));
        g.drawText("备注姓名/角色 · 一键设为主演", ch.getX() + 12, ch.getY() + 32, ch.getWidth() - 24, 16, juce::Justification::centredLeft);
        for (size_t i = 0; i < channels.size() && i < 6; ++i)
        {
            const int y = ch.getY() + 52 + (int)i * 34;
            g.setColour(channels[i].lead ? accent() : dim());
            g.setFont(font(12.0f, channels[i].lead));
            g.drawText(channels[i].name, ch.getX() + 12, y, 134, 26, juce::Justification::centredLeft, true);
        }
    }

    void StageModePanel::markEdited() { repaint(); }

    void StageModePanel::selectProgram(int idx)
    {
        if (idx < 0 || idx >= (int)programs.size()) return;
        selectedProgram = idx;
        repaint();
    }

    void StageModePanel::playProgram(int idx)
    {
        if (idx < 0 || idx >= (int)programs.size())
        {
            stageStatus = "节目单为空或已播完";
            repaint();
            return;
        }
        selectedProgram = idx;
        activeProgram = idx;
        auto& pr = programs[(size_t)idx];
        auto* tr = project.findTrack(pr.trackId);
        if (tr == nullptr)
        {
            stageStatus = "该节目没有可播放音轨";
            repaint();
            return;
        }
        double firstStart = 1.0e18, lastEnd = 0.0;
        for (auto& c : tr->clips)
        {
            if (c.kind != "audio") continue;
            firstStart = juce::jmin(firstStart, c.startBeats);
            lastEnd = juce::jmax(lastEnd, c.endBeats(project.bpm));
        }
        if (firstStart > 1.0e17)
        {
            stageStatus = "该音轨没有音频片段";
            repaint();
            return;
        }
        engine.seekBeats(firstStart);
        engine.setPlaying(true);
        activeStartMs = juce::Time::getMillisecondCounterHiRes();
        activeDurationSec = (lastEnd - firstStart) * 60.0 / juce::jmax(20.0, project.bpm);
        playing = true;
        activeInfo = "正在演出：" + pr.title;
        stageStatus = "正在演出：" + pr.title;
        repaint();
    }

    void StageModePanel::playNext()
    {
        if (programs.empty()) { stageStatus = "节目单为空：请先在工程中导入音频"; repaint(); return; }
        int next = (activeProgram >= 0 ? activeProgram + 1 : juce::jmax(0, selectedProgram));
        if (next >= (int)programs.size())
        {
            stopPlayback();
            stageStatus = "全部节目已播完";
            repaint();
            return;
        }
        playProgram(next);
    }

    void StageModePanel::stopPlayback()
    {
        engine.stopPlayback();
        playing = false;
        activeProgram = -1;
        activeInfo.clear();
        stageStatus = "已停止：待机";
        repaint();
    }

    void StageModePanel::requestAiPlan()
    {
        if (aiBusy) return;
        if (programs.empty())
        {
            aiStatus = "失败：没有节目可分析";
            repaint();
            return;
        }
        if (anyAnalysisPending())
        {
            int done = 0;
            for (const auto& pr : programs) if (pr.analysisState == "done" || pr.analysisState == "failed") ++done;
            aiStatus = "等待异步分析完成 " + juce::String(done) + "/" + juce::String((int)programs.size());
            repaint();
            return;
        }
        aiBusy = true;
        aiStatus = "请求中";
        aiResult.clear();
        resultEdit.setText("专项模型正在根据场景、节目形式与通道备注生成排演建议…", false);
        repaint();

        auto* input = new juce::DynamicObject();
        auto* ev = new juce::DynamicObject();
        ev->setProperty("scene", sceneEdit.getText().trim().isEmpty() ? juce::String("现场演出") : sceneEdit.getText().trim());
        ev->setProperty("desired_atmosphere", atmosphereEdit.getText().trim());
        ev->setProperty("notes", "傻瓜舞台模式流程规划");
        ev->setProperty("phase", "middle");
        ev->setProperty("next_mode", autoAdvance ? "auto_gap" : "manual");
        input->setProperty("event", juce::var(ev));
        juce::Array<juce::var> progs;
        for (auto& pr : programs)
        {
            double dur = 180.0;
            if (pr.analysis.ok && pr.analysis.durationSec > 0.0)
                dur = pr.analysis.durationSec;
            else if (auto* tr = project.findTrack(pr.trackId))
            {
                double first = 1.0e18, last = 0.0;
                for (auto& c : tr->clips)
                {
                    if (c.kind != "audio") continue;
                    first = juce::jmin(first, c.startBeats);
                    last = juce::jmax(last, c.endBeats(project.bpm));
                }
                if (first < 1.0e17 && last > first)
                    dur = (last - first) * 60.0 / juce::jmax(20.0, project.bpm);
            }
            auto* o = new juce::DynamicObject();
            o->setProperty("id", pr.id);
            o->setProperty("title", pr.title);
            o->setProperty("kind", pr.kind);
            o->setProperty("instrument_source", pr.kind == "instrument" ? pr.instrumentSource : juce::String(""));
            o->setProperty("instrument", pr.kind == "instrument"
                ? (pr.instrumentSource == "mic_acoustic" ? juce::String("原声乐器（话筒）") : juce::String("电声乐器（LINE）"))
                : juce::String("人声"));
            o->setProperty("duration_sec", (int)juce::roundToInt(dur));
            o->setProperty("gap_after_sec", (int)juce::roundToInt(pr.gapSec));
            o->setProperty("auto_next", autoAdvance);
            o->setProperty("volume_preference", pr.volumePreference == "push_to_top" ? juce::String("push_to_top") : juce::String("ai_balance"));
            juce::String pnotes = pr.volumePreference == "push_to_top" ? juce::String("希望音量推到顶") : juce::String("按场景自动平衡");
            if (pr.analysis.ok)
                pnotes << "；实测能量" << juce::String((int)std::llround(pr.analysis.energy * 100.0f))
                       << "% 人声" << juce::String((int)std::llround(pr.analysis.vocalActivity * 100.0f))
                       << "% 亮度" << juce::String((int)std::llround(pr.analysis.brightness * 100.0f)) << "%";
            o->setProperty("notes", pnotes);
            progs.add(juce::var(o));
        }
        input->setProperty("programs", progs);
        juce::Array<juce::var> chs;
        for (auto& c : channels)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty("id", c.id);
            o->setProperty("device_name", c.name);
            o->setProperty("remark", c.remark.isNotEmpty() ? c.remark : c.name);
            o->setProperty("ui_role", c.lead ? juce::String("lead") : juce::String("unknown"));
            auto* feat = new juce::DynamicObject();
            const TrackAudioAnalysis* ana = analysisForTrack(c.trackId);
            if (ana != nullptr)
            {
                feat->setProperty("has_signal", true);
                feat->setProperty("rms_db", (double)ana->rmsDb);
                feat->setProperty("peak_db", (double)ana->peakDb);
                feat->setProperty("vocal_activity", (double)ana->vocalActivity);
                feat->setProperty("brightness", (double)ana->brightness);
            }
            else
            {
                feat->setProperty("has_signal", false);
                feat->setProperty("rms_db", -80.0);
                feat->setProperty("peak_db", -90.0);
                feat->setProperty("vocal_activity", 0.0);
                feat->setProperty("brightness", 0.0);
            }
            o->setProperty("features", juce::var(feat));
            chs.add(juce::var(o));
        }
        input->setProperty("channels", chs);
        const auto inputJson = juce::JSON::toString(juce::var(input), true);
        const auto rt = runtime;
        juce::Component::SafePointer<StageModePanel> safe(this);
        std::thread([safe, rt, inputJson]() mutable
        {
            juce::String out, err;
            const bool ok = rt->requestPlan("live_mix", inputJson, out, err);
            juce::MessageManager::callAsync([safe, ok, out, err]
            {
                if (auto* p = safe.getComponent()) p->aiBusy = false;
                if (safe == nullptr) return;
                auto* p2 = safe.getComponent();
                p2->aiBusy = false;
                if (!ok) { p2->aiStatus = "失败：" + err; p2->resultEdit.setText("生成失败：" + err, false); p2->repaint(); return; }
                p2->aiStatus = "已返回建议";
                p2->aiResult = out;
                p2->resultEdit.setText(out, false);
                // 若模型给出节目推子/主演建议，回写到界面状态
                auto parsed = juce::JSON::parse(out);
                if (auto* arr = parsed.getProperty("program_plans", juce::var()).getArray())
                {
                    for (auto& v : *arr)
                    {
                        const auto id = v.getProperty("program_id", juce::var()).toString();
                        const double fader = (double)v.getProperty("fader_target", juce::var(0.8));
                        for (auto& pr : p2->programs)
                            if (pr.id == id || pr.title == id) pr.fader = juce::jlimit(0.0, 1.0, fader);
                    }
                }
                if (auto* carr = parsed.getProperty("channel_plans", juce::var()).getArray())
                {
                    for (auto& v : *carr)
                    {
                        const auto id = v.getProperty("channel_id", juce::var()).toString();
                        const bool lead = (bool)v.getProperty("is_lead", juce::var(false));
                        for (size_t i = 0; i < p2->channels.size(); ++i)
                        {
                            if (p2->channels[i].id == id)
                            {
                                p2->channels[i].lead = lead;
                                if (i < p2->leadBtns.size()) p2->leadBtns[i]->setToggleState(lead, juce::dontSendNotification);
                            }
                        }
                    }
                }
                for (auto& pr : p2->programs)
                    if (auto* tr = p2->project.findTrack(pr.trackId)) tr->volume = pr.fader;
                p2->engine.updateTrackParams(p2->project);
                p2->repaint();
            });
        }).detach();
    }

    void StageModePanel::mouseDown(const juce::MouseEvent& e)
    {
        // 节目块选择
        for (int i = 0; i < (int)programs.size() && i < 10; ++i)
            if (programRowRect(i).contains(e.getPosition())) { selectProgram(i); return; }

        if (selectedProgram < 0 || selectedProgram >= (int)programs.size()) return;
        auto& pr = programs[(size_t)selectedProgram];
        const auto mid = editPanelRect();

        const juce::Rectangle<int> vocalR(mid.getX() + 12, mid.getY() + 162, 154, 30);
        const juce::Rectangle<int> instR(mid.getX() + 176, mid.getY() + 162, 162, 30);
        if (vocalR.contains(e.getPosition())) { pr.kind = "vocal"; repaint(); return; }
        if (instR.contains(e.getPosition())) { pr.kind = "instrument"; repaint(); return; }

        int y = mid.getY() + 204;
        if (pr.kind == "instrument")
        {
            const juce::Rectangle<int> micR(mid.getX() + 12, y + 20, 154, 30);
            const juce::Rectangle<int> lineR(mid.getX() + 176, y + 20, 162, 30);
            if (micR.contains(e.getPosition())) { pr.instrumentSource = "mic_acoustic"; repaint(); return; }
            if (lineR.contains(e.getPosition())) { pr.instrumentSource = "line_di"; repaint(); return; }
            y += 62;
        }
        const juce::Rectangle<int> normalR(mid.getX() + 12, y + 20, 154, 30);
        const juce::Rectangle<int> pushR(mid.getX() + 176, y + 20, 162, 30);
        if (normalR.contains(e.getPosition())) { pr.volumePreference = "normal"; repaint(); return; }
        if (pushR.contains(e.getPosition())) { pr.volumePreference = "push_to_top"; repaint(); return; }
        y += 62;

        const juce::Rectangle<int> minusR(mid.getX() + 12, y + 22, 34, 28);
        const juce::Rectangle<int> plusR(mid.getX() + 118, y + 22, 34, 28);
        if (minusR.contains(e.getPosition())) { pr.gapSec = juce::jmax(0.0, pr.gapSec - 1.0); repaint(); return; }
        if (plusR.contains(e.getPosition())) { pr.gapSec = juce::jmin(120.0, pr.gapSec + 1.0); repaint(); return; }
        y += 62;

        const juce::Rectangle<int> faderR(mid.getX() + 12, y + 24, mid.getWidth() - 24, 16);
        if (faderR.contains(e.getPosition()))
        {
            pr.fader = juce::jlimit(0.0, 1.0, (double)(e.x - faderR.getX()) / (double)juce::jmax(1, faderR.getWidth()));
            if (auto* tr = project.findTrack(pr.trackId)) tr->volume = pr.fader;
            engine.updateTrackParams(project);
            repaint();
            return;
        }
    }

    void StageModePanel::timerCallback()
    {
        if (!playing || activeProgram < 0 || activeProgram >= (int)programs.size()) return;
        const double elapsed = (juce::Time::getMillisecondCounterHiRes() - activeStartMs) / 1000.0;
        const auto& pr = programs[(size_t)activeProgram];
        const double total = activeDurationSec + pr.gapSec;
        if (autoAdvance && elapsed >= total)
        {
            playNext();
            return;
        }
        const double remain = juce::jmax(0.0, total - elapsed);
        stageStatus = "演出中：" + pr.title + " · 剩余 " + juce::String((int)remain) + "s";
        repaint();
    }
}
