#include "LiveView.h"
#include "../SessionMap.h"
#include "../Dsp.h"

namespace sl::ui
{
    class LiveView::ChannelStrip : public juce::Component
    {
    public:
        ChannelStrip(LiveView& o, int trackIdx) : owner(o), index(trackIdx)
        {
            setOpaque(false);
            const bool isMaster = index < 0;
            fader.setSliderStyle(juce::Slider::LinearVertical);
            fader.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            fader.setRange(0.0, 1.25, 0.005);
            fader.setDoubleClickReturnValue(true, 1.0);
            fader.setTooltip("音量（双击复位 0 dB）");
            fader.setColour(juce::Slider::trackColourId, isMaster ? accent() : colourFromHex(currentTrackColour()));
            fader.setColour(juce::Slider::thumbColourId, isMaster ? juce::Colour(0xffeef2ff) : colourFromHex(currentTrackColour()).brighter(0.6f));
            fader.onValueChange = [this] { onFaderChanged(); };
            addAndMakeVisible(fader);

            if (!isMaster)
            {
                panSlider.setSliderStyle(juce::Slider::LinearHorizontal);
                panSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
                panSlider.setRange(-1.0, 1.0, 0.01);
                panSlider.setDoubleClickReturnValue(true, 0.0);
                panSlider.setColour(juce::Slider::trackColourId, accent());
                panSlider.setColour(juce::Slider::thumbColourId, text());
                panSlider.setTooltip("声像");
                panSlider.onValueChange = [this] { if (auto* t = track()) { t->pan = panSlider.getValue(); owner.applyParams(); repaint(); } };
                addAndMakeVisible(panSlider);

                sendASlider.setSliderStyle(juce::Slider::LinearHorizontal);
                sendASlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
                sendASlider.setRange(0.0, 1.0, 0.01);
                sendASlider.setColour(juce::Slider::trackColourId, teal());
                sendASlider.setColour(juce::Slider::thumbColourId, teal().brighter(0.4f));
                sendASlider.setTooltip("发送 A：混响");
                sendASlider.onValueChange = [this] { if (auto* t = track()) { t->sendA = sendASlider.getValue(); owner.applyParams(); repaint(); } };
                addAndMakeVisible(sendASlider);

                sendBSlider.setSliderStyle(juce::Slider::LinearHorizontal);
                sendBSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
                sendBSlider.setRange(0.0, 1.0, 0.01);
                sendBSlider.setColour(juce::Slider::trackColourId, pink());
                sendBSlider.setColour(juce::Slider::thumbColourId, pink().brighter(0.4f));
                sendBSlider.setTooltip("发送 B：延迟");
                sendBSlider.onValueChange = [this] { if (auto* t = track()) { t->sendB = sendBSlider.getValue(); owner.applyParams(); repaint(); } };
                addAndMakeVisible(sendBSlider);

                auto styleToggle = [this](juce::TextButton& b, juce::Colour onCol)
                {
                    b.setColour(juce::TextButton::buttonColourId, panel3());
                    b.setColour(juce::TextButton::buttonOnColourId, onCol);
                    b.setColour(juce::TextButton::textColourOffId, text());
                    addAndMakeVisible(b);
                };
                styleToggle(muteBtn, red());
                styleToggle(soloBtn, amber());
                styleToggle(aiLockBtn, teal());
                muteBtn.setButtonText("M");
                soloBtn.setButtonText("S");
                aiLockBtn.setButtonText("AI锁");
                muteBtn.onClick = [this] { if (auto* t = track()) { t->muted = !t->muted; owner.applyParams(); syncFromProject(); owner.onStatus(t->name + (t->muted ? " 已静音" : " 取消静音")); } };
                soloBtn.onClick = [this] { if (auto* t = track()) { t->solo = !t->solo; owner.applyParams(); syncFromProject(); owner.onStatus(t->name + (t->solo ? " 独奏" : " 取消独奏")); } };
                aiLockBtn.onClick = [this] { if (auto* t = track()) { t->aiLocked = !t->aiLocked; owner.applyParams(); syncFromProject(); owner.onStatus(t->name + (t->aiLocked ? " 已锁定 AI 不调整" : " 允许 AI 调整")); } };
            }
        }

        Track* track() const
        {
            if (owner.project == nullptr || index < 0 || index >= (int)owner.project->tracks.size()) return nullptr;
            return &owner.project->tracks[(size_t)index];
        }
        juce::String currentTrackColour() const
        {
            if (auto* t = track()) return t->color;
            return "#5b8cff";
        }

        void syncFromProject()
        {
            if (index < 0)
            {
                if (owner.project)
                {
                    fader.setValue(owner.project->masterVolume, juce::dontSendNotification);
                    aiTrimDb = owner.project->masterAiTrimDb;
                }
                repaint();
                return;
            }
            auto* t = track();
            if (t == nullptr) return;
            fader.setValue(t->volume, juce::dontSendNotification);
            panSlider.setValue(t->pan, juce::dontSendNotification);
            sendASlider.setValue(t->sendA, juce::dontSendNotification);
            sendBSlider.setValue(t->sendB, juce::dontSendNotification);
            muteBtn.setToggleState(t->muted, juce::dontSendNotification);
            soloBtn.setToggleState(t->solo, juce::dontSendNotification);
            aiLockBtn.setToggleState(t->aiLocked, juce::dontSendNotification);
            aiTrimDb = t->aiTrimDb;
            repaint();
        }

        void tickMeter(const TrackTelemetry* tt, const EngineTelemetry& te)
        {
            double targetLevel = -90.0, targetPeak = -90.0;
            bool act = false;
            if (index < 0)
            {
                targetLevel = te.masterLevelDb;
                targetPeak = te.masterPeakDb;
                act = te.masterPeakDb > -55.0;
                clipping = te.clipping;
            }
            else if (tt != nullptr)
            {
                targetLevel = tt->levelDb;
                targetPeak = tt->peakDb;
                act = tt->active;
                clipping = false;
            }
            active = act;
            if (targetLevel > levelDb) levelDb += (targetLevel - levelDb) * 0.55;
            else levelDb += (targetLevel - levelDb) * 0.16;
            if (targetPeak > peakDb) { peakDb = targetPeak; peakHoldDb = targetPeak; peakHoldTicks = 0; }
            else
            {
                ++peakHoldTicks;
                if (peakHoldTicks > 40) peakHoldDb = juce::jmax(-90.0, peakHoldDb - 0.55);
                peakDb += (targetPeak - peakDb) * 0.25;
            }
            if (tt != nullptr) liveTrim = tt->aiTrimDb;
            else if (owner.project) liveTrim = (index < 0) ? owner.project->masterAiTrimDb : 0.0;
            repaint(meterBounds());
        }

        void resized() override
        {
            const bool isMaster = index < 0;
            const int w = getWidth(), h = getHeight();
            const int top = 64;
            const int bottom = isMaster ? h - 58 : h - 126;
            const int meterH = juce::jmax(40, bottom - top);
            fader.setBounds(56, top - 6, 56, meterH + 12);
            meterRect = { 12, top, 40, meterH };
            if (isMaster)
            {
                aiRect = { 8, h - 44, w - 16, 24 };
            }
            else
            {
                const int btnY = h - 102;
                muteBtn.setBounds(8, btnY, 32, 22);
                soloBtn.setBounds(43, btnY, 32, 22);
                aiLockBtn.setBounds(78, btnY, 36, 22);
                panSlider.setBounds(8, btnY + 28, w - 16, 14);
                sendASlider.setBounds(8, btnY + 48, w - 16, 12);
                sendBSlider.setBounds(8, btnY + 66, w - 16, 12);
                aiRect = { 8, h - 34, w - 16, 24 };
            }
        }

        void paint(juce::Graphics& g) override
        {
            const bool isMaster = index < 0;
            auto bounds = getLocalBounds().toFloat().reduced(2.0f);
            auto col = isMaster ? accent() : colourFromHex(currentTrackColour());
            // 卡片背景
            g.setColour(panel().brighter(isMaster ? 0.05f : 0.0f));
            g.fillRoundedRectangle(bounds, 8.0f);
            g.setColour(isMaster ? accent().withAlpha(0.55f) : stroke());
            g.drawRoundedRectangle(bounds.reduced(0.5f), 8.0f, 1.0f);
            // 顶部色条
            g.setColour(col.withAlpha(isMaster ? 0.95f : 0.9f));
            g.fillRoundedRectangle(bounds.getX() + 6.0f, bounds.getY() + 5.0f, bounds.getWidth() - 12.0f, 3.5f, 1.5f);

            juce::String nm = "Master", sub = "主输出";
            if (auto* t = track()) { nm = t->name; sub = roleLabel(t->role) + " · " + (t->kind == "midi" ? "MIDI" : "音频"); }
            g.setColour(text());
            g.setFont(font(12.5f, true));
            g.drawFittedText(nm, 8, 14, getWidth() - 22, 18, juce::Justification::centred, 1);
            if (active)
            {
                g.setColour(green());
                g.fillEllipse((float)getWidth() - 16.0f, 19.0f, 6.0f, 6.0f);
            }
            g.setColour(dim());
            g.setFont(font(9.5f));
            g.drawFittedText(sub, 6, 33, getWidth() - 12, 13, juce::Justification::centred, 1);
            g.setFont(monoFont(9.5f));
            g.setColour(dim());
            double vol = 0.0;
            if (isMaster) vol = owner.project ? owner.project->masterVolume : 0.0;
            else if (auto* t = track()) vol = t->volume;
            g.drawText("VOL " + juce::String(gainToDb(vol), 1) + " dB", 6, 47, getWidth() - 12, 13, juce::Justification::centred, false);

            // 电平表
            auto mr = meterRect.toFloat();
            g.setColour(bg().darker(0.2f));
            g.fillRoundedRectangle(mr.reduced(0.0f), 4.0f);
            const float barW = 12.0f;
            const float gap = 4.0f;
            const float totalW = barW * 2 + gap;
            const float bx = mr.getCentreX() - totalW * 0.5f;
            auto dbToNorm = [](double db) { return (float)juce::jlimit(0.0, 1.0, (db + 60.0) / 66.0); };
            auto drawBar = [&](float x, double dbVal, double pk, juce::Colour c)
            {
                auto area = juce::Rectangle<float>(x, mr.getY() + 3.0f, barW, mr.getHeight() - 6.0f);
                g.setColour(panel3().withAlpha(0.5f));
                g.fillRoundedRectangle(area, 2.5f);
                const float n = dbToNorm(dbVal);
                const float bh = area.getHeight() * n;
                auto fill = area.withTop(area.getBottom() - bh);
                juce::ColourGradient grad(c.darker(0.25f), fill.getX(), area.getBottom(), (pk > -3.0 ? red() : c.brighter(0.2f)), fill.getX(), area.getY(), false);
                g.setGradientFill(grad);
                g.fillRoundedRectangle(fill, 2.0f);
                // peak hold
                if (pk > -60.0)
                {
                    const float py = area.getBottom() - area.getHeight() * dbToNorm(pk);
                    g.setColour(pk > -1.0 ? red() : juce::Colours::white.withAlpha(0.85f));
                    g.fillRect(area.getX(), py - 0.75f, area.getWidth(), 1.5f);
                }
            };
            drawBar(bx, levelDb, peakHoldDb, isMaster ? accent() : col);
            drawBar(bx + barW + gap, levelDb, peakHoldDb, isMaster ? accent() : col);
            // 刻度
            g.setFont(monoFont(7.5f));
            const double ticks[] = { -48, -36, -24, -12, -6, 0 };
            for (double db : ticks)
            {
                const float y = mr.getBottom() - 3.0f - (mr.getHeight() - 6.0f) * dbToNorm(db);
                g.setColour(dim2().withAlpha(0.8f));
                g.drawText(juce::String((int)db), (int)mr.getRight() + 1, (int)y - 5, 18, 10, juce::Justification::centredLeft, false);
            }
            // 静音遮罩
            if (!isMaster)
            {
                if (auto* t = track())
                {
                    if (t->muted)
                    {
                        g.setColour(bg().withAlpha(0.45f));
                        g.fillRoundedRectangle(bounds.reduced(1.0f), 7.0f);
                    }
                }
            }
            if (clipping)
            {
                g.setColour(red().withAlpha(0.25f));
                g.fillRoundedRectangle(mr.reduced(1.0f), 4.0f);
            }

            if (!isMaster)
            {
                g.setFont(font(8.0f));
                g.setColour(dim2());
                g.drawText("PAN", 8, panSlider.getY() - 10, 40, 10, juce::Justification::centredLeft, false);
                g.setColour(teal().withAlpha(0.9f));
                g.drawText("A", 8, sendASlider.getY() - 8, 40, 10, juce::Justification::centredLeft, false);
                g.setColour(pink().withAlpha(0.9f));
                g.drawText("B", 8, sendBSlider.getY() - 8, 40, 10, juce::Justification::centredLeft, false);
            }

            // AI 偏移徽标
            const double trim = (isMaster && owner.project) ? owner.project->masterAiTrimDb : aiTrimDb;
            auto ar = aiRect.toFloat();
            const bool nz = std::abs(trim) > 0.005;
            g.setColour(nz ? teal().withAlpha(0.22f) : panel2());
            g.fillRoundedRectangle(ar, 5.0f);
            g.setColour(nz ? teal() : stroke());
            g.drawRoundedRectangle(ar.reduced(0.5f), 5.0f, 1.0f);
            g.setColour(nz ? teal() : dim());
            g.setFont(monoFont(10.5f));
            g.drawText("AI " + juce::String(trim >= 0 ? "+" : "") + juce::String(trim, 2) + " dB", ar, juce::Justification::centred, false);
            if (!isMaster && aiLockBtn.getToggleState())
            {
                g.setColour(teal().withAlpha(0.9f));
                g.drawText("已锁", (int)ar.getRight() - 27, (int)ar.getY() - 12, 28, 10, juce::Justification::centredRight, false);
            }
        }

        juce::Rectangle<int> meterBounds() const { return { 6, 56, getWidth() - 12, juce::jmax(30, getHeight() - 180) }; }

    private:
        LiveView& owner;
        int index;
        juce::Slider fader, panSlider, sendASlider, sendBSlider;
        juce::TextButton muteBtn, soloBtn, aiLockBtn;
        juce::Rectangle<int> meterRect, aiRect;
        double levelDb = -90.0, peakDb = -90.0, peakHoldDb = -90.0, aiTrimDb = 0.0, liveTrim = 0.0;
        int peakHoldTicks = 0;
        bool active = false, clipping = false;

        void onFaderChanged()
        {
            if (index < 0)
            {
                if (owner.project) owner.project->masterVolume = fader.getValue();
            }
            else if (auto* t = track()) t->volume = fader.getValue();
            owner.applyParams();
            repaint();
        }
    };

    // 轻量级只读日志视图：只绘制可见行，避免 TextEditor 对整篇长日志反复做 HarfBuzz 排版导致界面卡死
    class LiveView::LogView : public juce::Component
    {
    public:
        LogView()
        {
            setOpaque(true);
            setWantsKeyboardFocus(false);
            setMouseClickGrabsKeyboardFocus(false);
        }

        void clearAll()
        {
            lines.clear();
            rows.clear();
            scroll = 0;
            repaint();
        }

        void append(const juce::String& line)
        {
            lines.add(line);
            while (lines.size() > 180) lines.remove(0);
            rebuildRows();
            scroll = juce::jmax(0, rows.size() - visibleRows());
            repaint();
        }

        void resized() override
        {
            rebuildRows();
            scroll = juce::jlimit(0, juce::jmax(0, rows.size() - visibleRows()), scroll);
            repaint();
        }

        void paint(juce::Graphics& g) override
        {
            auto b = getLocalBounds().toFloat().reduced(0.5f);
            g.setColour(bg());
            g.fillRoundedRectangle(b, 4.0f);
            g.setColour(stroke());
            g.drawRoundedRectangle(b, 4.0f, 1.0f);
            const int lh = 15;
            const int vr = visibleRows();
            g.setFont(monoFont(11.0f));
            g.setColour(juce::Colour(0xffc9d4ee));
            g.saveState();
            g.reduceClipRegion(getLocalBounds().reduced(1));
            int y = 6;
            for (int i = scroll; i < rows.size() && i < scroll + vr; ++i)
            {
                g.drawText(rows[i], 8, y, getWidth() - 22, lh, juce::Justification::centredLeft, false);
                y += lh;
            }
            g.restoreState();
            if (rows.size() > vr)
            {
                const float trackH = (float)(getHeight() - 12);
                const float thumbH = juce::jmax(18.0f, trackH * (float)vr / (float)rows.size());
                const int maxS = juce::jmax(1, rows.size() - vr);
                const float thumbY = 6.0f + (trackH - thumbH) * (float)scroll / (float)maxS;
                g.setColour(stroke().brighter(0.25f));
                g.fillRoundedRectangle((float)getWidth() - 7.0f, thumbY, 3.0f, thumbH, 1.5f);
            }
        }

        void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& w) override
        {
            const int maxS = juce::jmax(0, rows.size() - visibleRows());
            if (maxS <= 0) return;
            const int step = std::abs(w.deltaY) > 0.2f ? 4 : 2;
            scroll = juce::jlimit(0, maxS, scroll + (w.deltaY > 0.0f ? -step : step));
            repaint();
        }

    private:
        juce::StringArray lines, rows;
        int scroll = 0;

        int visibleRows() const { return juce::jmax(1, (getHeight() - 12) / 15); }
        static bool isWideChar(juce::juce_wchar c) { return c >= 0x2E80; }

        void rebuildRows()
        {
            rows.clear();
            const int cols = juce::jmax(24, (getWidth() - 24) / 7);
            for (const auto& line : lines)
            {
                if (line.isEmpty()) { rows.add({}); continue; }
                juce::String cur;
                int used = 0;
                for (int i = 0; i < line.length(); ++i)
                {
                    const auto c = line[i];
                    const int cw = isWideChar(c) ? 2 : 1;
                    if (used + cw > cols && cur.isNotEmpty())
                    {
                        rows.add(cur);
                        cur.clear();
                        used = 0;
                    }
                    cur << c;
                    used += cw;
                }
                if (cur.isNotEmpty()) rows.add(cur);
            }
            while (rows.size() > 1200) rows.remove(0);
        }
    };

    LiveView::~LiveView() = default;

    LiveView::LiveView(AudioEngine& e) : engine(e)
    {
        setOpaque(true);
        addAndMakeVisible(stripViewport);
        stripViewport.setViewedComponent(&stripHolder, false);
        stripViewport.setScrollBarsShown(false, true);
        stripViewport.setScrollBarThickness(8);

        sessionStopAllBtn.setColour(juce::TextButton::buttonColourId, panel3());
        sessionStopAllBtn.setColour(juce::TextButton::textColourOffId, text());
        sessionStopAllBtn.setTooltip("停止全部 Session 片段（相当于 Launchpad Session 的 Stop All）");
        sessionStopAllBtn.onClick = [this] { if (onSessionStopAll) onSessionStopAll(); };
        addAndMakeVisible(sessionStopAllBtn);

        modeCombo.addItem("建议模式（只给建议）", 1);
        modeCombo.addItem("完全控制（AI 自动混音）", 2);
        modeCombo.setSelectedId(1, juce::dontSendNotification);
        modeCombo.onChange = [this]
        {
            if (suppressComboEvents) return;
            if (onAiModeChanged) onAiModeChanged(modeCombo.getSelectedId() == 2 ? "control" : "suggest");
        };
        addAndMakeVisible(modeCombo);

        intervalCombo.addItem("每 1 秒上报", 1);
        intervalCombo.addItem("每 2 秒上报", 2);
        intervalCombo.addItem("每 3 秒上报", 3);
        intervalCombo.addItem("每 5 秒上报", 4);
        intervalCombo.setSelectedId(1, juce::dontSendNotification);
        intervalCombo.onChange = [this]
        {
            if (suppressComboEvents) return;
            const int ms[] = { 1000, 2000, 3000, 5000 };
            if (onAiIntervalChanged) onAiIntervalChanged(ms[juce::jlimit(0, 3, intervalCombo.getSelectedId() - 1)]);
        };
        addAndMakeVisible(intervalCombo);

        auto styleBtn = [this](juce::TextButton& b, juce::Colour base)
        {
            b.setColour(juce::TextButton::buttonColourId, base);
            b.setColour(juce::TextButton::buttonOnColourId, base.brighter(0.2f));
            b.setColour(juce::TextButton::textColourOffId, text());
            addAndMakeVisible(b);
        };
        styleBtn(aiToggleBtn, accent().withAlpha(0.55f));
        styleBtn(decideNowBtn, panel3());
        styleBtn(resetBtn, panel3());
        styleBtn(clearLogBtn, panel3());
        aiToggleBtn.onClick = [this] { if (onAiToggle) onAiToggle(!aiRunning); };
        decideNowBtn.onClick = [this] { if (onAiDecideNow) onAiDecideNow(); };
        resetBtn.onClick = [this] { if (onAiReset) onAiReset(); };
        clearLogBtn.onClick = [this] { clearAiLog(); if (onStatus) onStatus("AI 日志已清空"); };

        logView = std::make_unique<LogView>();
        addAndMakeVisible(*logView);
    }

    void LiveView::setProject(Project* p)
    {
        project = p;
        rebuildStrips();
        refreshFromProject();
    }

    void LiveView::rebuildStrips()
    {
        stripHolder.removeAllChildren();
        strips.clear();
        masterStrip.reset();
        if (project == nullptr) { resized(); return; }
        for (int i = 0; i < (int)project->tracks.size(); ++i)
        {
            auto s = std::make_unique<ChannelStrip>(*this, i);
            strips.push_back(std::move(s));
            stripHolder.addAndMakeVisible(*strips.back());
        }
        masterStrip = std::make_unique<ChannelStrip>(*this, -1);
        stripHolder.addAndMakeVisible(*masterStrip);
        resized();
    }

    void LiveView::refreshFromProject()
    {
        for (auto& s : strips) s->syncFromProject();
        if (masterStrip) masterStrip->syncFromProject();
        repaint();
    }

    void LiveView::applyParams()
    {
        if (onParamsChanged) onParamsChanged();
        repaint();
    }

    void LiveView::updateTelemetry(const EngineTelemetry& te)
    {
        lastTelemetry = te;
        for (auto& s : strips)
        {
            const int i = (int)(&s - strips.data());
            const TrackTelemetry* tt = (i >= 0 && i < (int)te.tracks.size()) ? &te.tracks[(size_t)i] : nullptr;
            s->tickMeter(tt, te);
        }
        if (masterStrip) masterStrip->tickMeter(nullptr, te);
        if (++sessionRepaintCounter >= 3)
        {
            sessionRepaintCounter = 0;
            repaint(0, 38, kSessionW, 430);
        }
    }

    void LiveView::setAiState(bool running, const juce::String& mode, int intervalMs,
                              const juce::String& modelInfo, const juce::String& lastSummary)
    {
        aiRunning = running;
        aiMode = mode;
        if (modelInfo.isNotEmpty()) aiModelInfo = modelInfo;
        aiSummary = lastSummary;
        if (intervalMs > 0) aiIntervalMs = intervalMs;
        suppressComboEvents = true;
        modeCombo.setSelectedId(mode == "control" ? 2 : 1, juce::dontSendNotification);
        int intervalId = 1;
        if (intervalMs == 2000) intervalId = 2;
        else if (intervalMs == 3000) intervalId = 3;
        else if (intervalMs >= 5000) intervalId = 4;
        intervalCombo.setSelectedId(intervalId, juce::dontSendNotification);
        suppressComboEvents = false;
        aiToggleBtn.setButtonText(running ? "停止 AI 监听" : "开始 AI 监听");
        aiToggleBtn.setToggleState(running, juce::dontSendNotification);
        aiToggleBtn.setColour(juce::TextButton::buttonOnColourId, red().withAlpha(0.8f));
        aiToggleBtn.setColour(juce::TextButton::buttonColourId, accent().withAlpha(0.5f));
        repaint();
    }

    void LiveView::appendAiLog(const juce::String& line)
    {
        if (logView != nullptr) logView->append(line);
    }

    void LiveView::clearAiLog()
    {
        if (logView != nullptr) logView->clearAll();
    }

    void LiveView::resized()
    {
        const int mixerW = getWidth() - kAiPanelW;
        const int stripX = kSessionW;
        const int stripW = juce::jmax(60, mixerW - stripX);
        stripViewport.setBounds(stripX, 38, stripW, getHeight() - 38);
        const int n = (int)strips.size();
        const int totalW = 10 + n * kStripW + kMasterW + 14;
        const int holderW = juce::jmax(stripW - 8, totalW);
        stripHolder.setBounds(0, 0, holderW, juce::jmax(100, stripViewport.getHeight() - 4));
        const int sh = stripHolder.getHeight();
        int x = 10;
        for (auto& s : strips)
        {
            s->setBounds(x, 4, kStripW - 4, sh - 8);
            x += kStripW;
        }
        if (masterStrip)
        {
            masterStrip->setBounds(x + 4, 4, kMasterW - 6, sh - 8);
        }
        sessionStopAllBtn.setBounds(kSessionW - 92, 44, 80, 22);
        layoutAiPanel();
    }

    juce::Rectangle<int> LiveView::sessionCellRect(int col, int rowTop) const
    {
        const int cell = 36, gap = 4;
        const int x0 = 12;
        const int y0 = 78;
        return { x0 + col * (cell + gap), y0 + rowTop * (cell + gap), cell, cell };
    }

    juce::Rectangle<int> LiveView::sessionSceneRect(int rowTop) const
    {
        const int cell = 36, gap = 4;
        const int x0 = 12 + 8 * (cell + gap) + 6;
        const int y0 = 78;
        return { x0, y0 + rowTop * (cell + gap), 26, cell };
    }

    void LiveView::mouseDown(const juce::MouseEvent& e)
    {
        const auto p = e.getPosition();
        for (int r = 0; r < 8; ++r)
        {
            if (sessionSceneRect(r).contains(p))
            {
                if (onSessionScene) onSessionScene(r);
                return;
            }
            for (int c = 0; c < 8; ++c)
            {
                if (sessionCellRect(c, r).contains(p))
                {
                    const int ti = sessionTrackOffset + c;
                    if (project != nullptr && ti >= 0 && ti < (int)project->tracks.size())
                    {
                        if (onSessionSlot) onSessionSlot(ti, r);
                    }
                    return;
                }
            }
        }
    }

    void LiveView::drawSessionPanel(juce::Graphics& g)
    {
        const juce::Rectangle<int> panelArea(0, 38, kSessionW, getHeight() - 38);
        g.setColour(panel());
        g.fillRect(panelArea);
        g.setColour(stroke());
        g.drawVerticalLine(kSessionW - 1, 38.0f, (float)getHeight());

        g.setColour(accent());
        g.setFont(font(11.5f, true));
        g.drawText("SESSION · 8×8 片段槽（Launchpad 竖版现场）", 12, 42, kSessionW - 110, 24, juce::Justification::centredLeft, false);

        const int nTracks = project != nullptr ? (int)project->tracks.size() : 0;
        bool anyPlaying = false;
        for (int r = 0; r < 8; ++r)
        {
            bool sceneHasClip = false, scenePlaying = false;
            for (int c = 0; c < 8; ++c)
            {
                auto cell = sessionCellRect(c, r);
                const int ti = sessionTrackOffset + c;
                const Track* track = (project != nullptr && ti >= 0 && ti < nTracks) ? &project->tracks[(size_t)ti] : nullptr;
                g.setColour(juce::Colour(0xff111827));
                g.fillRoundedRectangle(cell.toFloat(), 4.0f);
                g.setColour(stroke().withAlpha(0.55f));
                g.drawRoundedRectangle(cell.toFloat().reduced(0.5f), 4.0f, 1.0f);
                if (track == nullptr) continue;

                const int clipIdx = sessionClipForRow(*track, r);
                const int activeClip = engine.getSessionClip(ti);
                if (clipIdx < 0)
                {
                    if (track->armed)
                    {
                        g.setColour(juce::Colour(0xff3f1616));
                        g.drawRoundedRectangle(cell.toFloat().reduced(1.0f), 4.0f, 2.0f);
                    }
                    continue;
                }
                sceneHasClip = true;
                const auto& clip = track->clips[(size_t)clipIdx];
                const bool playing = (activeClip == clipIdx);
                if (playing) { scenePlaying = true; anyPlaying = true; }
                juce::Colour base = sessionClipColour(*track, clip);
                if (playing)
                {
                    g.setColour(juce::Colour(0xff22c55e).withAlpha(0.30f));
                    g.fillRoundedRectangle(cell.toFloat(), 4.0f);
                    g.setColour(juce::Colour(0xff4ade80));
                    g.drawRoundedRectangle(cell.toFloat().reduced(1.2f), 4.0f, 2.2f);
                }
                else
                {
                    g.setColour(base.withAlpha(activeClip >= 0 ? 0.38f : 0.80f));
                    g.fillRoundedRectangle(cell.toFloat().reduced(2.0f), 3.0f);
                }
                g.setColour(playing ? juce::Colours::white : juce::Colours::white.withAlpha(0.88f));
                g.setFont(font(8.5f, true));
                g.drawFittedText(clip.name.isNotEmpty() ? clip.name : (clip.kind == "midi" ? "MIDI" : "音频"),
                                 cell.reduced(3, 1), juce::Justification::centred, 2);
            }
            auto sc = sessionSceneRect(r);
            g.setColour(scenePlaying ? juce::Colour(0xff22c55e) : (sceneHasClip ? juce::Colour(0xff15803d) : panel3()));
            g.fillRoundedRectangle(sc.toFloat().reduced(2.0f), 4.0f);
            g.setColour(sceneHasClip ? juce::Colours::white : dim2());
            g.setFont(font(10.0f, true));
            g.drawText(juce::String(r + 1), sc, juce::Justification::centred, false);
        }

        g.setColour(dim());
        g.setFont(font(10.0f));
        g.drawText("点击槽位试听/停止该轨 · 点击右侧数字启动整行场景 · 空白槽停止对应轨", 12, 398, kSessionW - 24, 18, juce::Justification::centredLeft, true);
        if (nTracks > 8)
            g.drawText("轨道视窗：" + juce::String(sessionTrackOffset + 1) + "–" + juce::String(juce::jmin(nTracks, sessionTrackOffset + 8)) + " / " + juce::String(nTracks) + "（Launchpad ◀▶ 翻页同步）",
                       12, 418, kSessionW - 24, 18, juce::Justification::centredLeft, false);
        else
            g.drawText(anyPlaying ? "Session 正在播放：绿色脉冲 = 正在播放" : "Session 待机：与 Launchpad 8×8 网格实时同步",
                       12, 418, kSessionW - 24, 18, juce::Justification::centredLeft, false);
    }

    void LiveView::layoutAiPanel()
    {
        auto area = aiPanelArea();
        const int x0 = area.getX() + 14;
        const int w = area.getWidth() - 28;
        modeCombo.setBounds(x0, area.getY() + 64, 192, 28);
        intervalCombo.setBounds(x0 + 200, area.getY() + 64, w - 200, 28);
        aiToggleBtn.setBounds(x0, area.getY() + 102, 132, 28);
        decideNowBtn.setBounds(x0 + 138, area.getY() + 102, 86, 28);
        resetBtn.setBounds(x0 + 230, area.getY() + 102, w - 230, 28);
        clearLogBtn.setBounds(x0 + w - 68, area.getY() + 186, 68, 22);
        logView->setBounds(x0, area.getY() + 214, w, juce::jmax(80, area.getBottom() - 12 - (area.getY() + 214)));
    }

    void LiveView::paint(juce::Graphics& g)
    {
        g.fillAll(bg());
        const int mixerW = getWidth() - kAiPanelW;
        // 现场混音标题栏
        g.setColour(panel());
        g.fillRect(0, 0, mixerW, 38);
        g.setColour(stroke());
        g.drawHorizontalLine(37, 0.0f, (float)mixerW);
        g.setColour(text());
        g.setFont(font(14.0f, true));
        g.drawText("现场混音台 · Session 双视图", 14, 0, 200, 38, juce::Justification::centredLeft, false);
        g.setColour(dim());
        g.setFont(font(11.0f));
        g.drawText("左侧 8×8 Session 片段矩阵 · 右侧竖版通道条与 AI 混音 · Launchpad 双模式同步", 218, 0, mixerW - 228, 38, juce::Justification::centredLeft, true);

        drawSessionPanel(g);

        if (project == nullptr || project->tracks.empty())
        {
            g.setColour(dim());
            g.setFont(font(13.0f));
            g.drawFittedText("还没有轨道 —— 在编曲视图添加轨道，或点击顶部「AI 创作」生成五轨分轨，然后在这里实时 AI 混音。", kSessionW + 16, 80, mixerW - kSessionW - 32, 80, juce::Justification::centred, true);
        }

        // AI 面板背景
        auto ap = aiPanelArea();
        g.setColour(panel());
        g.fillRect(ap);
        g.setColour(stroke());
        g.drawVerticalLine(ap.getX(), 0.0f, (float)getHeight());
        const int x0 = ap.getX() + 14;
        const int w = ap.getWidth() - 28;
        // 标题
        g.setColour(text());
        g.setFont(font(17.0f, true));
        g.drawText("AI 现场混音", x0, ap.getY() + 12, w, 24, juce::Justification::centredLeft, false);
        g.setColour(aiRunning ? green() : dim());
        g.setFont(font(10.5f, true));
        g.drawText(aiRunning ? "监听中" : "待机", x0 + w - 80, ap.getY() + 14, 80, 20, juce::Justification::centredRight, false);
        g.setColour(dim());
        g.setFont(font(10.5f));
        g.drawText(aiModelInfo.isNotEmpty() ? aiModelInfo : "V0 5×MLP 集成 + 规则兜底", x0, ap.getY() + 38, w, 18, juce::Justification::centredLeft, true);

        // 状态区
        g.setFont(font(11.0f));
        g.setColour(dim());
        const juce::String modeTxt = aiMode == "control" ? "完全控制：AI 自动应用偏移" : "建议模式：仅在日志给出建议";
        g.drawText("当前模式：" + modeTxt, x0, ap.getY() + 136, w, 16, juce::Justification::centredLeft, false);
        g.setFont(monoFont(10.5f));
        g.setColour(dim());
        g.drawText("间隔 " + juce::String(aiIntervalMs / 1000.0, 1) + "s · 死区 0.5dB · 单步≤1.5dB · 累计±6dB · 主输出±2dB", x0, ap.getY() + 154, w, 15, juce::Justification::centredLeft, false);
        g.setColour(aiSummary.isNotEmpty() ? text() : dim());
        g.setFont(font(11.0f));
        g.drawFittedText(aiSummary.isNotEmpty() ? aiSummary : "尚无决策 —— 点击「开始 AI 监听」或「立即决策」进行每秒采样分析。", x0, ap.getY() + 172, w, 30, juce::Justification::topLeft, 2);

        // 日志区标题
        g.setColour(text());
        g.setFont(font(12.0f, true));
        g.drawText("实时决策日志", x0, ap.getY() + 186, 120, 22, juce::Justification::centredLeft, false);
    }
}