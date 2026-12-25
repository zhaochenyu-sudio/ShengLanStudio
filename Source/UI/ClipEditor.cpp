#include "ClipEditor.h"
#include <algorithm>
#include <cmath>

namespace sl::ui
{
    namespace
    {
        juce::String noteName(int p)
        {
            static const char* names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
            p = juce::jlimit(0, 127, p);
            return juce::String(names[p % 12]) + juce::String(p / 12 - 1);
        }
        bool blackKey(int p)
        {
            const int m = ((p % 12) + 12) % 12;
            return m == 1 || m == 3 || m == 6 || m == 8 || m == 10;
        }
        int parsePitchClass(const juce::String& s)
        {
            static const char* flats[] = { "C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B" };
            static const char* sharps[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
            const auto t = s.trim().toLowerCase();
            for (int i = 0; i < 12; ++i)
            {
                if (t == juce::String(flats[i]).toLowerCase()) return i;
                if (t == juce::String(sharps[i]).toLowerCase()) return i;
            }
            if (t.startsWith("db")) return 1;
            if (t.startsWith("eb")) return 3;
            if (t.startsWith("gb")) return 6;
            if (t.startsWith("ab")) return 8;
            if (t.startsWith("bb")) return 10;
            if (t.startsWith("f#") || t.startsWith("f♯")) return 6;
            return 0;
        }
    }

    juce::String ClipEditor::pitchName(int p) { return noteName(p); }
    bool ClipEditor::isBlackKey(int p) { return blackKey(p); }
    double ClipEditor::nowMs() const { return juce::Time::getMillisecondCounterHiRes(); }

    ClipEditor::ClipEditor(ProjectStore& s) : store(s)
    {
        setOpaque(true);
        setWantsKeyboardFocus(true);

        addAndMakeVisible(titleLabel);
        titleLabel.setColour(juce::Label::textColourId, text());
        titleLabel.setFont(font(12.5f, true));
        titleLabel.setInterceptsMouseClicks(false, false);
        titleLabel.setMinimumHorizontalScale(0.7f);
        titleLabel.setText("Clip 编辑器 · 未选择片段", juce::dontSendNotification);

        auto styleBtn = [this](juce::TextButton& b, bool toggle = false)
        {
            b.setColour(juce::TextButton::buttonColourId, panel3());
            b.setColour(juce::TextButton::buttonOnColourId, accent().withAlpha(0.85f));
            b.setColour(juce::TextButton::textColourOffId, text());
            b.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
            if (toggle) b.setClickingTogglesState(true);
            addAndMakeVisible(b);
        };

        styleBtn(undoBtn); styleBtn(redoBtn);
        styleBtn(zoomOutBtn); styleBtn(zoomFitBtn); styleBtn(zoomInBtn);
        styleBtn(drawToolBtn, true); styleBtn(selectToolBtn, true);
        drawToolBtn.setRadioGroupId(7101);
        selectToolBtn.setRadioGroupId(7101);
        drawToolBtn.setToggleState(true, juce::dontSendNotification);
        styleBtn(copyBtn); styleBtn(pasteBtn); styleBtn(delBtn);
        styleBtn(scaleBtn, true); styleBtn(quantBtn); styleBtn(humanBtn);
        styleBtn(transDownBtn); styleBtn(transUpBtn);
        styleBtn(lenMinusBtn); styleBtn(lenPlusBtn);
        styleBtn(selectAllBtn); styleBtn(dupBtn); styleBtn(legatoBtn);
        styleBtn(normalizeBtn); styleBtn(reverseBtn, true);
        styleBtn(cropBtn); styleBtn(clearSelBtn); styleBtn(resetClipBtn);
        styleBtn(warpBtn, true); styleBtn(warpResetBtn);

        auto styleLabel = [this](juce::Label& l, const juce::String& t)
        {
            l.setText(t, juce::dontSendNotification);
            l.setFont(font(11.0f));
            l.setColour(juce::Label::textColourId, dim());
            l.setJustificationType(juce::Justification::centredRight);
            l.setInterceptsMouseClicks(false, false);
            addAndMakeVisible(l);
        };
        styleLabel(velLabel, "力度");
        styleLabel(gainLabel, "增益");
        styleLabel(fadeInLabel, "淡入");
        styleLabel(fadeOutLabel, "淡出");

        // 力度滑块
        velSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        velSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 34, 20);
        velSlider.setRange(1.0, 127.0, 1.0);
        velSlider.setValue(96.0, juce::dontSendNotification);
        velSlider.setColour(juce::Slider::trackColourId, accent());
        velSlider.setColour(juce::Slider::backgroundColourId, panel3());
        velSlider.setColour(juce::Slider::thumbColourId, text());
        velSlider.setColour(juce::Slider::textBoxTextColourId, text());
        velSlider.setColour(juce::Slider::textBoxBackgroundColourId, panel2());
        velSlider.setColour(juce::Slider::textBoxOutlineColourId, stroke());
        velSlider.setTooltip("所选音符力度（1–127）");
        velSlider.onValueChange = [this]
        {
            auto* c = getClip();
            if (c == nullptr || c->kind != "midi" || selectedNotes.empty()) return;
            const int v = juce::jlimit(1, 127, (int)velSlider.getValue());
            bool changed = false;
            for (int idx : selectedNotes)
                if (idx >= 0 && idx < (int)c->notes.size() && c->notes[(size_t)idx].velocity != v) { changed = true; break; }
            if (!changed) return;
            ensureSliderUndo();
            for (int idx : selectedNotes)
                if (idx >= 0 && idx < (int)c->notes.size()) c->notes[(size_t)idx].velocity = v;
            updateTitleLabel();
            repaint();
            if (onEdited) onEdited();
        };
        addAndMakeVisible(velSlider);

        auto styleAudioSlider = [this](juce::Slider& s, double lo, double hi, double interval, int decimals)
        {
            s.setSliderStyle(juce::Slider::LinearHorizontal);
            s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 50, 20);
            s.setRange(lo, hi, interval);
            s.setNumDecimalPlacesToDisplay(decimals);
            s.setColour(juce::Slider::trackColourId, accent());
            s.setColour(juce::Slider::backgroundColourId, panel3());
            s.setColour(juce::Slider::thumbColourId, text());
            s.setColour(juce::Slider::textBoxTextColourId, text());
            s.setColour(juce::Slider::textBoxBackgroundColourId, panel2());
            s.setColour(juce::Slider::textBoxOutlineColourId, stroke());
            addAndMakeVisible(s);
        };
        styleAudioSlider(gainSlider, -24.0, 12.0, 0.1, 1);
        gainSlider.setTextValueSuffix(" dB");
        gainSlider.setTooltip("片段增益（−24 ～ +12 dB）");
        styleAudioSlider(fadeInSlider, 0.0, 3.0, 0.01, 2);
        fadeInSlider.setTextValueSuffix(" s");
        fadeInSlider.setTooltip("淡入时长");
        styleAudioSlider(fadeOutSlider, 0.0, 3.0, 0.01, 2);
        fadeOutSlider.setTextValueSuffix(" s");
        fadeOutSlider.setTooltip("淡出时长");

        gainSlider.onValueChange = [this]
        {
            auto* c = getClip();
            if (c == nullptr || c->kind != "audio") return;
            const double g = std::pow(10.0, gainSlider.getValue() / 20.0);
            if (std::abs(g - c->gain) < 1e-7) return;
            ensureSliderUndo();
            c->gain = g;
            updateTitleLabel();
            repaint();
            if (onEdited) onEdited();
        };
        fadeInSlider.onValueChange = [this]
        {
            auto* c = getClip();
            if (c == nullptr || c->kind != "audio") return;
            double v = juce::jmax(0.0, fadeInSlider.getValue());
            const double maxF = juce::jmax(0.01, juce::jmin(3.0, c->durationSec));
            if (v > maxF) { v = maxF; fadeInSlider.setValue(v, juce::dontSendNotification); }
            if (std::abs(v - c->fadeInSec) < 1e-4) return;
            ensureSliderUndo();
            c->fadeInSec = v;
            updateTitleLabel();
            repaint();
            if (onEdited) onEdited();
        };
        fadeOutSlider.onValueChange = [this]
        {
            auto* c = getClip();
            if (c == nullptr || c->kind != "audio") return;
            double v = juce::jmax(0.0, fadeOutSlider.getValue());
            const double maxF = juce::jmax(0.01, juce::jmin(3.0, c->durationSec));
            if (v > maxF) { v = maxF; fadeOutSlider.setValue(v, juce::dontSendNotification); }
            if (std::abs(v - c->fadeOutSec) < 1e-4) return;
            ensureSliderUndo();
            c->fadeOutSec = v;
            updateTitleLabel();
            repaint();
            if (onEdited) onEdited();
        };

        // 网格吸附
        snapCombo.addItem("1/4", 1);
        snapCombo.addItem("1/8", 2);
        snapCombo.addItem("1/16", 3);
        snapCombo.addItem("1/32", 4);
        snapCombo.addItem("1/8 三连", 5);
        snapCombo.addItem("1/16 三连", 6);
        snapCombo.addItem("吸附 关", 7);
        snapCombo.setSelectedId(3, juce::dontSendNotification);
        snapCombo.setTooltip("网格吸附精度");
        snapCombo.onChange = [this]
        {
            switch (snapCombo.getSelectedId())
            {
                case 1: snapBeats = 1.0; break;
                case 2: snapBeats = 0.5; break;
                case 3: snapBeats = 0.25; break;
                case 4: snapBeats = 0.125; break;
                case 5: snapBeats = 1.0 / 3.0; break;
                case 6: snapBeats = 1.0 / 6.0; break;
                default: snapBeats = 0.0; break;
            }
            if (onStatus) onStatus("网格吸附：" + snapCombo.getText());
        };
        addAndMakeVisible(snapCombo);

        // 按钮动作
        undoBtn.onClick = [this] { undo(); };
        redoBtn.onClick = [this] { redo(); };
        zoomOutBtn.onClick = [this]
        {
            auto* c = getClip(); if (c == nullptr) return;
            if (c->kind == "midi") zoomMidiBy(1.0 / 1.30, viewStartBeat + (midiGridArea().getWidth() / pixelsPerBeat) * 0.5, midiGridArea().getCentreX());
            else zoomAudioBy(1.0 / 1.35, viewStartSec + audioVisibleSec() * 0.5);
        };
        zoomFitBtn.onClick = [this]
        {
            auto* c = getClip(); if (c == nullptr) return;
            if (c->kind == "midi") fitMidiZoom(); else fitAudioZoom();
            repaint();
        };
        zoomInBtn.onClick = [this]
        {
            auto* c = getClip(); if (c == nullptr) return;
            if (c->kind == "midi") zoomMidiBy(1.30, viewStartBeat + (midiGridArea().getWidth() / pixelsPerBeat) * 0.5, midiGridArea().getCentreX());
            else zoomAudioBy(1.35, viewStartSec + audioVisibleSec() * 0.5);
        };
        drawToolBtn.onClick = [this] { applyTool(false); };
        selectToolBtn.onClick = [this] { applyTool(true); };
        copyBtn.onClick = [this] { copySelected(); };
        pasteBtn.onClick = [this] { pasteNotes(); };
        delBtn.onClick = [this] { deleteSelected(); };
        selectAllBtn.onClick = [this]
        {
            auto* c = getClip();
            if (c == nullptr || c->kind != "midi") return;
            selectAll();
            if (onStatus) onStatus("已全选 " + juce::String((int)c->notes.size()) + " 个音符");
        };
        dupBtn.onClick = [this] { duplicateSelected(); };
        legatoBtn.onClick = [this] { legatoSelected(); };
        scaleBtn.onClick = [this]
        {
            scaleHighlight = scaleBtn.getToggleState();
            repaint();
            if (onStatus) onStatus(scaleHighlight ? "音阶高亮：开" : "音阶高亮：关");
        };
        quantBtn.onClick = [this] { quantizeSelected(); };
        humanBtn.onClick = [this] { humanizeSelected(); };
        transDownBtn.onClick = [this] { transposeSelected(-1); };
        transUpBtn.onClick = [this] { transposeSelected(1); };
        lenMinusBtn.onClick = [this] { changeLength(-4); };
        lenPlusBtn.onClick = [this] { changeLength(4); };

        normalizeBtn.onClick = [this] { normalizeClip(); };
        reverseBtn.onClick = [this] { reverseClip(); };
        cropBtn.onClick = [this] { cropToSelection(); };
        clearSelBtn.onClick = [this]
        {
            audioSelActive = false; audioSelStartSec = audioSelEndSec = 0.0;
            updateControlState(); updateTitleLabel(); repaint();
        };
        resetClipBtn.onClick = [this] { resetAudioClip(); };
        warpBtn.onClick = [this] { toggleWarp(); };
        warpResetBtn.onClick = [this] { resetWarpMap(); };

        updateControlState();
    }

    // ===================== 目标与基础状态 =====================

    Clip* ClipEditor::getClip() const
    {
        if (project == nullptr || trackIndex < 0 || trackIndex >= (int)project->tracks.size() || clipId.isEmpty()) return nullptr;
        for (auto& c : project->tracks[(size_t)trackIndex].clips)
            if (c.id == clipId) return &c;
        return nullptr;
    }

    void ClipEditor::setTarget(Project* p, int ti, const juce::String& cid)
    {
        if (project == p && trackIndex == ti && clipId == cid)
        {
            refreshFromSelection();
            return;
        }
        project = p;
        trackIndex = ti;
        clipId = cid;
        selectedNotes.clear();
        undoStack.clear();
        redoStack.clear();
        pasteCount = 0;
        audioSelActive = false;
        audioSelStartSec = audioSelEndSec = 0.0;
        dragMode = DragMode::None;
        dragWarpIndex = -1;
        dragWarpOrigBeat = 0.0;
        dragChanged = false;
        dragCreatedNew = false;
        audioSliderDragging = false;
        lastSliderUndoMs = -1.0e9;

        auto* c = getClip();
        if (c == nullptr)
        {
            loadedAssetId.clear();
            waveLoaded = false;
            waveMin.clear(); waveMax.clear();
            audioDurationSec = 0.0;
        }
        else if (c->kind == "midi")
        {
            fitMidiZoom();
            int lo = 127, hi = 0;
            if (!c->notes.empty())
            {
                for (auto& n : c->notes) { lo = juce::jmin(lo, n.pitch); hi = juce::jmax(hi, n.pitch); }
                const int centre = (lo + hi) / 2;
                lowPitch = juce::jlimit(0, juce::jmax(0, 127 - midiRows()), centre - midiRows() / 2);
            }
            else
            {
                lowPitch = 48;
            }
            static const double snapTable[] = { 1.0, 0.5, 0.25, 0.125, 1.0 / 3.0, 1.0 / 6.0, 0.0 };
            int snapId = 7;
            for (int i = 0; i < 7; ++i) if (std::abs(snapBeats - snapTable[i]) < 1e-5) snapId = i + 1;
            snapCombo.setSelectedId(snapId, juce::dontSendNotification);
        }
        else
        {
            loadWaveForClip(*c);
            fitAudioZoom();
            syncAudioSliders();
        }
        updateTitleLabel();
        updateControlState();
        layoutHeader();
        repaint();
    }

    void ClipEditor::clearTarget()
    {
        setTarget(nullptr, -1, {});
    }

    void ClipEditor::refreshFromSelection()
    {
        auto* c = getClip();
        if (c != nullptr)
        {
            // 外部替换资产/时长的兜底刷新
            if (c->kind == "audio")
            {
                if (c->assetId != loadedAssetId) loadWaveForClip(*c);
                syncAudioSliders();
            }
            else
            {
                for (auto it = selectedNotes.begin(); it != selectedNotes.end();)
                    if (*it < 0 || *it >= (int)c->notes.size()) it = selectedNotes.erase(it); else ++it;
                if (selectedNotes.empty() && c->notes.size() > 0) velSlider.setValue(96.0, juce::dontSendNotification);
                syncMidiControls();
            }
        }
        else
        {
            selectedNotes.clear();
            loadedAssetId.clear();
            waveLoaded = false;
        }
        updateTitleLabel();
        updateControlState();
        repaint();
    }

    void ClipEditor::setPlayheadBeats(double beats)
    {
        if (std::abs(beats - playheadBeat) < 1e-6)
        {
            playheadBeat = beats;
            return;
        }
        playheadBeat = beats;
        auto* c = getClip();
        if (c == nullptr || !isShowing()) return;
        const double t = nowMs();
        if (t - lastPlayheadPaintMs < 45.0) return; // ≈22fps 足够顺滑，避免空耗 CPU
        lastPlayheadPaintMs = t;
        repaint();
    }

    // ===================== 几何 =====================

    juce::Rectangle<int> ClipEditor::midiGridArea() const
    {
        const int w = juce::jmax(120, getWidth() - kKeysW - 12);
        const int h = juce::jmax(40, getHeight() - kHeaderH - kRulerH - kVelH - 10);
        return { kKeysW, kHeaderH + kRulerH, w, h };
    }
    juce::Rectangle<int> ClipEditor::velArea() const
    {
        const auto grid = midiGridArea();
        return { grid.getX(), grid.getBottom() + 4, grid.getWidth(), juce::jmax(24, kVelH - 6) };
    }
    juce::Rectangle<int> ClipEditor::audioWaveArea() const
    {
        const int w = juce::jmax(120, getWidth() - 24);
        const int h = juce::jmax(40, getHeight() - kHeaderH - kRulerH - 26);
        return { 12, kHeaderH + kRulerH, w, h };
    }
    int ClipEditor::midiRows() const { return juce::jmax(4, midiGridArea().getHeight() / kRowH); }
    double ClipEditor::clipLen() const { auto* c = getClip(); return c != nullptr ? juce::jmax(0.25, c->lengthBeats) : 4.0; }
    double ClipEditor::snapValue() const { return snapBeats; }
    double ClipEditor::snapBeat(double b) const { return snapBeats > 0.0 ? std::round(b / snapBeats) * snapBeats : b; }

    int ClipEditor::yToPitch(int y) const
    {
        const auto g = midiGridArea();
        const int row = juce::jlimit(0, midiRows() - 1, (y - g.getY()) / kRowH);
        return juce::jlimit(0, 127, lowPitch + midiRows() - 1 - row);
    }
    int ClipEditor::pitchToY(int pitch) const
    {
        const auto g = midiGridArea();
        return g.getY() + (lowPitch + midiRows() - 1 - pitch) * kRowH;
    }
    double ClipEditor::xToBeat(int x) const
    {
        const auto g = midiGridArea();
        return viewStartBeat + (double)(x - g.getX()) / juce::jmax(1.0, pixelsPerBeat);
    }
    float ClipEditor::beatToX(double beat) const
    {
        const auto g = midiGridArea();
        return (float)g.getX() + (float)((beat - viewStartBeat) * pixelsPerBeat);
    }
    juce::Rectangle<float> ClipEditor::noteRect(const MidiNote& n) const
    {
        const float x = beatToX(n.startBeats);
        const float w = juce::jmax(4.0f, (float)(n.durationBeats * pixelsPerBeat));
        const float y = (float)pitchToY(n.pitch);
        return { x, y + 1.0f, w, (float)kRowH - 2.0f };
    }
    double ClipEditor::fitPixelsPerBeat() const
    {
        return juce::jlimit(8.0, 360.0, (double)juce::jmax(100, midiGridArea().getWidth()) / clipLen());
    }
    void ClipEditor::fitMidiZoom() { pixelsPerBeat = fitPixelsPerBeat(); viewStartBeat = 0.0; clampMidiView(); }
    void ClipEditor::clampMidiView()
    {
        const double visible = juce::jmax(0.25, (double)midiGridArea().getWidth() / juce::jmax(1.0, pixelsPerBeat));
        const double len = clipLen();
        viewStartBeat = visible >= len ? 0.0 : juce::jlimit(0.0, len - visible, viewStartBeat);
    }
    void ClipEditor::zoomMidiBy(double factor, double anchorBeat, int anchorX)
    {
        const auto g = midiGridArea();
        const double fit = fitPixelsPerBeat();
        pixelsPerBeat = juce::jlimit(juce::jmax(4.0, fit * 0.5), juce::jmax(120.0, fit * 10.0), pixelsPerBeat * factor);
        viewStartBeat = anchorBeat - (double)(anchorX - g.getX()) / pixelsPerBeat;
        clampMidiView();
        repaint();
    }

    double ClipEditor::audioVisibleSec() const
    {
        return juce::jmax(0.05, (double)juce::jmax(100, audioWaveArea().getWidth()) / juce::jmax(1.0, pixelsPerSec));
    }
    double ClipEditor::fitPixelsPerSec() const
    {
        return juce::jmax(1.0, (double)juce::jmax(100, audioWaveArea().getWidth()) / juce::jmax(0.1, audioTimelineExtent()));
    }
    void ClipEditor::fitAudioZoom() { pixelsPerSec = fitPixelsPerSec(); viewStartSec = 0.0; clampAudioView(); }
    void ClipEditor::clampAudioView()
    {
        const double extent = juce::jmax(0.05, audioTimelineExtent());
        const double visible = audioVisibleSec();
        viewStartSec = visible >= extent ? 0.0 : juce::jlimit(0.0, extent - visible, viewStartSec);
    }
    double ClipEditor::clipOutputDuration(const Clip& c) const
    {
        if (warpActive(c) && c.lengthBeats > 0.01)
        {
            const double spb = project != nullptr ? 60.0 / juce::jmax(20.0, project->bpm) : 0.5;
            return juce::jmax(0.05, c.lengthBeats * spb);
        }
        if (c.durationSec > 0.01) return juce::jmax(0.05, c.durationSec);
        return juce::jmax(0.05, audioDurationSec - juce::jmax(0.0, c.offsetSec));
    }
    double ClipEditor::audioTimelineExtent() const
    {
        auto* c = getClip();
        if (c == nullptr) return 0.0;
        return warpActive(*c) ? clipOutputDuration(*c) : audioDurationSec;
    }
    double ClipEditor::clipOutputEndBeat(const Clip& c) const
    {
        const double spb = project != nullptr ? 60.0 / juce::jmax(20.0, project->bpm) : 0.5;
        return c.warpContentStartBeats + clipOutputDuration(c) / spb;
    }
    double ClipEditor::warpOutputSecForMarker(const Clip& c, const WarpPoint& m) const
    {
        const double spb = project != nullptr ? 60.0 / juce::jmax(20.0, project->bpm) : 0.5;
        const double forwardSec = (m.beat - c.warpContentStartBeats) * spb;
        return c.reversed ? clipOutputDuration(c) - forwardSec : forwardSec;
    }
    float ClipEditor::warpMarkerX(const Clip& c, const WarpPoint& m) const
    {
        return (float)audioSecToX(warpOutputSecForMarker(c, m));
    }
    int ClipEditor::warpMarkerAt(const Clip& c, int x) const
    {
        if (!warpActive(c)) return -1;
        int best = -1;
        double bestDist = 8.0;
        for (int i = 0; i < (int)c.warpMarkers.size(); ++i)
        {
            const double d = std::abs((double)x - (double)warpMarkerX(c, c.warpMarkers[(size_t)i]));
            if (d < bestDist) { bestDist = d; best = i; }
        }
        return best;
    }
    void ClipEditor::zoomAudioBy(double factor, double anchorSec)
    {
        const double fit = fitPixelsPerSec();
        const double oldVisible = audioVisibleSec();
        const double frac = juce::jlimit(0.0, 1.0, (anchorSec - viewStartSec) / juce::jmax(0.01, oldVisible));
        pixelsPerSec = juce::jlimit(fit, juce::jmax(fit * 10.0, 200.0), pixelsPerSec * factor);
        const double visible = audioVisibleSec();
        viewStartSec = anchorSec - visible * frac;
        clampAudioView();
        repaint();
    }
    double ClipEditor::audioSecToX(double sec) const
    {
        const auto r = audioWaveArea();
        return (double)r.getX() + (sec - viewStartSec) * pixelsPerSec;
    }
    double ClipEditor::xToAudioSec(int x) const
    {
        const auto r = audioWaveArea();
        return viewStartSec + (double)(x - r.getX()) / juce::jmax(1.0, pixelsPerSec);
    }
    int ClipEditor::noteAt(int x, int y) const
    {
        auto* c = getClip();
        if (c == nullptr) return -1;
        for (int i = (int)c->notes.size() - 1; i >= 0; --i)
            if (noteRect(c->notes[(size_t)i]).expanded(1.0f, 0.0f).contains((float)x, (float)y)) return i;
        return -1;
    }

    // ===================== 撤销 / 工具 / 编辑 =====================

    bool ClipEditor::isSelected(int idx) const
    {
        return std::find(selectedNotes.begin(), selectedNotes.end(), idx) != selectedNotes.end();
    }

    void ClipEditor::setSingleSelection(int idx)
    {
        selectedNotes.clear();
        if (idx >= 0) selectedNotes.push_back(idx);
        syncSelectionUi();
        repaint();
    }
    void ClipEditor::toggleSelection(int idx)
    {
        auto it = std::find(selectedNotes.begin(), selectedNotes.end(), idx);
        if (it != selectedNotes.end()) selectedNotes.erase(it); else if (idx >= 0) selectedNotes.push_back(idx);
        syncSelectionUi();
        repaint();
    }
    void ClipEditor::selectAll()
    {
        auto* c = getClip();
        selectedNotes.clear();
        if (c != nullptr && c->kind == "midi")
            for (int i = 0; i < (int)c->notes.size(); ++i) selectedNotes.push_back(i);
        syncSelectionUi();
        repaint();
    }
    void ClipEditor::clearSelection()
    {
        selectedNotes.clear();
        syncSelectionUi();
        repaint();
    }
    void ClipEditor::syncSelectionUi()
    {
        std::sort(selectedNotes.begin(), selectedNotes.end());
        selectedNotes.erase(std::unique(selectedNotes.begin(), selectedNotes.end()), selectedNotes.end());
        auto* c = getClip();
        if (c != nullptr && c->kind == "midi" && !selectedNotes.empty() && !audioSliderDragging)
        {
            const int i = selectedNotes.front();
            if (i >= 0 && i < (int)c->notes.size())
                velSlider.setValue(c->notes[(size_t)i].velocity, juce::dontSendNotification);
        }
        updateTitleLabel();
        updateControlState();
    }

    void ClipEditor::pushUndo()
    {
        auto* c = getClip();
        if (c == nullptr) return;
        undoStack.push_back(*c);
        if (undoStack.size() > 40) undoStack.erase(undoStack.begin());
        redoStack.clear();
        updateControlState();
    }

    void ClipEditor::ensureSliderUndo()
    {
        const double t = nowMs();
        if (t - lastSliderUndoMs > 450.0)
        {
            pushUndo();
            lastSliderUndoMs = t;
        }
    }

    void ClipEditor::updateTitleLabel()
    {
        auto* c = getClip();
        if (c == nullptr)
        {
            juce::String t = "Clip 编辑器 · 未选择片段";
            if (project != nullptr && trackIndex >= 0 && trackIndex < (int)project->tracks.size())
                t = "Clip 编辑器 · 在编曲视图选中 " + project->tracks[(size_t)trackIndex].name + " 轨上的片段";
            titleLabel.setText(t, juce::dontSendNotification);
            titleLabel.setTooltip(t);
            return;
        }
        const auto trackName = (project != nullptr && trackIndex >= 0 && trackIndex < (int)project->tracks.size())
            ? project->tracks[(size_t)trackIndex].name : juce::String();
        juce::String t, tip;
        if (c->kind == "midi")
        {
            t << "MIDI 片段 · " << trackName << " / " << c->name << "  ·  " << (int)c->notes.size() << " 音符  ·  "
              << juce::String(c->lengthBeats, 2) << " 拍";
            if (!selectedNotes.empty()) t << "  ·  已选 " << (int)selectedNotes.size();
            tip = t + "\n双击删除音符 · Ctrl+C/V/D 复制/粘贴/再制 · Ctrl+Z/Y 撤销/重做 · 方向键微调 · Shift+方向键八度";
        }
        else
        {
            const double srK = audioSampleRate / 1000.0;
            t << "音频片段 · " << trackName << " / " << c->name << "  ·  " << juce::String(srK, 1) << "kHz "
              << audioChannels << "ch  ·  " << juce::String(c->durationSec, 2) << "s  ·  "
              << juce::String(c->gain > 1e-4 ? (juce::String(c->gain > 1.0 ? "+" : "") + juce::String(20.0 * std::log10(c->gain), 1)) : juce::String("-120.0"))
              << " dB";
            if (c->reversed) t << "  ·  倒放";
            if (warpActive(*c)) t << "  ·  Warp 保音高 · " << (int)c->warpMarkers.size() << " 标记";
            if (audioSelActive) t << "  ·  选区 " << juce::String(std::abs(audioSelEndSec - audioSelStartSec), 2) << "s";
            tip = "音频片段：" + c->name;
            if (project != nullptr && !c->assetId.isEmpty())
            {
                auto it = project->assets.find(c->assetId);
                if (it != project->assets.end() && it->second.durationSec > 0.0)
                    tip << "\n素材全长 " << juce::String(it->second.durationSec, 2) << "s，源采样率 " << it->second.sampleRate << " Hz";
            }
            tip << "\n拖动波形建立选区后「裁剪选区」；拖动片段起止手柄可调整入点/出点；Ctrl+Z/Y 撤销/重做";
            tip << "\nWarp 模式：拖动标记横向移动可改变局部速度（保音高、不变调）；双击空白添加标记；双击/右键标记删除；Alt 绕过网格吸附";
        }
        titleLabel.setText(t, juce::dontSendNotification);
        titleLabel.setTooltip(tip);
    }

    void ClipEditor::restoreClip(const Clip& snapshot)
    {
        const bool wasWarp = getClip() != nullptr && warpActive(*getClip());
        if (auto* c = getClip()) *c = snapshot;
        selectedNotes.clear();
        audioSelActive = false;
        audioSelStartSec = audioSelEndSec = 0.0;
        dragWarpIndex = -1;
        const bool nowWarp = getClip() != nullptr && warpActive(*getClip());
        if (wasWarp != nowWarp) fitAudioZoom();
    }

    void ClipEditor::finishEdit(const juce::String& statusMsg)
    {
        auto* c = getClip();
        if (c != nullptr)
        {
            if (c->kind == "audio") syncAudioSliders();
            else syncMidiControls();
        }
        updateTitleLabel();
        updateControlState();
        repaint();
        if (statusMsg.isNotEmpty() && onStatus) onStatus(statusMsg);
        if (onEdited) onEdited();
    }

    void ClipEditor::undo()
    {
        auto* c = getClip();
        if (c == nullptr || undoStack.empty()) return;
        redoStack.push_back(*c);
        Clip snap = undoStack.back();
        undoStack.pop_back();
        restoreClip(snap);
        if (c->kind == "audio" && c->assetId != loadedAssetId) loadWaveForClip(*c);
        if (c->kind == "midi") clampMidiView(); else clampAudioView();
        finishEdit("已撤销");
    }
    void ClipEditor::redo()
    {
        auto* c = getClip();
        if (c == nullptr || redoStack.empty()) return;
        undoStack.push_back(*c);
        Clip snap = redoStack.back();
        redoStack.pop_back();
        restoreClip(snap);
        if (c->kind == "audio" && c->assetId != loadedAssetId) loadWaveForClip(*c);
        if (c->kind == "midi") clampMidiView(); else clampAudioView();
        finishEdit("已重做");
    }

    void ClipEditor::applyTool(bool select)
    {
        selectTool = select;
        drawToolBtn.setToggleState(!select, juce::dontSendNotification);
        selectToolBtn.setToggleState(select, juce::dontSendNotification);
        if (onStatus) onStatus(select ? "工具：选择 / 框选（Shift 加选）" : "工具：绘制（点击空白新建音符，拖动移动/右缘缩放）");
    }

    void ClipEditor::deleteSelected()
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "midi" || selectedNotes.empty()) return;
        auto toDelete = selectedNotes;
        std::sort(toDelete.begin(), toDelete.end(), std::greater<int>());
        toDelete.erase(std::unique(toDelete.begin(), toDelete.end()), toDelete.end());
        pushUndo();
        for (int idx : toDelete)
            if (idx >= 0 && idx < (int)c->notes.size()) c->notes.erase(c->notes.begin() + idx);
        const int n = (int)toDelete.size();
        selectedNotes.clear();
        finishEdit("已删除 " + juce::String(n) + " 个音符");
    }

    void ClipEditor::quantizeSelected()
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "midi" || c->notes.empty()) return;
        const double q = snapValue() > 0.0 ? snapValue() : 0.25;
        std::vector<int> targets;
        if (!selectedNotes.empty()) targets = selectedNotes;
        else for (int i = 0; i < (int)c->notes.size(); ++i) targets.push_back(i);
        pushUndo();
        for (int i : targets)
        {
            if (i < 0 || i >= (int)c->notes.size()) continue;
            auto& n = c->notes[(size_t)i];
            n.startBeats = juce::jmax(0.0, std::round(n.startBeats / q) * q);
            n.durationBeats = juce::jmax(q, std::round(n.durationBeats / q) * q);
            if (n.startBeats >= clipLen()) n.startBeats = juce::jmax(0.0, clipLen() - q);
            n.durationBeats = juce::jmin(n.durationBeats, juce::jmax(0.0625, clipLen() - n.startBeats));
        }
        const bool sel = !selectedNotes.empty();
        finishEdit("已量化" + juce::String(sel ? "选中 " : "全部 ") + juce::String((int)targets.size()) + " 个音符 → " + juce::String(q, 3) + " 拍");
    }

    void ClipEditor::humanizeSelected()
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "midi" || c->notes.empty()) return;
        std::vector<int> targets;
        if (!selectedNotes.empty()) targets = selectedNotes;
        else for (int i = 0; i < (int)c->notes.size(); ++i) targets.push_back(i);
        pushUndo();
        juce::Random rng((juce::int64)nowMs() ^ (juce::int64)(c->notes.size() * 977));
        for (int i : targets)
        {
            if (i < 0 || i >= (int)c->notes.size()) continue;
            auto& n = c->notes[(size_t)i];
            const double shift = (rng.nextDouble() * 2.0 - 1.0) * (snapValue() > 0.0 ? juce::jmin(0.03, snapValue() * 0.2) : 0.035);
            n.startBeats = juce::jlimit(0.0, juce::jmax(0.0, clipLen() - n.durationBeats), n.startBeats + shift);
            n.durationBeats = juce::jlimit(0.0625, juce::jmax(0.0625, clipLen() - n.startBeats), n.durationBeats * (0.94 + rng.nextDouble() * 0.12));
            n.velocity = juce::jlimit(1, 127, n.velocity + rng.nextInt(25) - 12);
        }
        finishEdit("已人性化 " + juce::String((int)targets.size()) + " 个音符（时值/力度轻微随机）");
    }

    void ClipEditor::transposeSelected(int semis)
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "midi" || c->notes.empty()) return;
        std::vector<int> targets;
        if (!selectedNotes.empty()) targets = selectedNotes;
        else for (int i = 0; i < (int)c->notes.size(); ++i) targets.push_back(i);
        pushUndo();
        for (int i : targets)
            if (i >= 0 && i < (int)c->notes.size())
                c->notes[(size_t)i].pitch = juce::jlimit(0, 127, c->notes[(size_t)i].pitch + semis);
        finishEdit("已移调 " + juce::String(semis > 0 ? "+" : "") + juce::String(semis) + " 半音（" + juce::String((int)targets.size()) + " 个音符）");
    }

    void ClipEditor::changeLength(int deltaBeats)
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "midi") return;
        const double oldLen = c->lengthBeats;
        const double newLen = juce::jmax(4.0, std::ceil((oldLen + deltaBeats) / 4.0) * 4.0);
        if (std::abs(newLen - oldLen) < 1e-6) return;
        pushUndo();
        c->lengthBeats = newLen;
        for (auto it = c->notes.begin(); it != c->notes.end();)
        {
            if (it->startBeats >= newLen - 1e-6) it = c->notes.erase(it);
            else
            {
                it->durationBeats = juce::jmin(it->durationBeats, juce::jmax(0.0625, newLen - it->startBeats));
                ++it;
            }
        }
        selectedNotes.clear();
        if (std::abs(pixelsPerBeat - fitPixelsPerBeat()) < 1.0) fitMidiZoom(); else clampMidiView();
        finishEdit("MIDI 片段长度：" + juce::String(newLen, 0) + " 拍（" + juce::String(newLen / 4.0, 1) + " 小节）");
    }

    void ClipEditor::copySelected()
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "midi" || c->notes.empty()) return;
        std::vector<int> targets = selectedNotes;
        if (targets.empty()) for (int i = 0; i < (int)c->notes.size(); ++i) targets.push_back(i);
        std::sort(targets.begin(), targets.end());
        targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
        double minStart = 1e18;
        for (int i : targets) if (i >= 0 && i < (int)c->notes.size()) minStart = juce::jmin(minStart, c->notes[(size_t)i].startBeats);
        copiedNotes.clear();
        for (int i : targets)
        {
            if (i < 0 || i >= (int)c->notes.size()) continue;
            MidiNote n = c->notes[(size_t)i];
            n.startBeats -= minStart;
            copiedNotes.push_back(n);
        }
        pasteCount = 0;
        updateControlState();
        if (onStatus) onStatus("已复制 " + juce::String((int)copiedNotes.size()) + " 个音符");
    }

    void ClipEditor::pasteNotes()
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "midi" || copiedNotes.empty()) return;
        pushUndo();
        double localPlay = playheadBeat - c->startBeats;
        if (localPlay < -1e-6 || localPlay > clipLen()) localPlay = 0.0;
        // 同一位置连续粘贴时自动向后错开，避免完全重叠
        double base = snapValue() > 0.0 ? snapBeat(juce::jmax(0.0, localPlay)) : juce::jmax(0.0, localPlay);
        if (pasteCount > 0)
        {
            double span = 0.25;
            for (auto& n : copiedNotes) span = juce::jmax(span, n.startBeats + n.durationBeats);
            base = juce::jmin(juce::jmax(0.0, clipLen() - 0.05), base + span * pasteCount);
        }
        ++pasteCount;
        selectedNotes.clear();
        double maxEnd = c->lengthBeats;
        for (auto& n : copiedNotes)
        {
            MidiNote m = n;
            m.startBeats = juce::jmax(0.0, base + n.startBeats);
            m.pitch = juce::jlimit(0, 127, m.pitch);
            c->notes.push_back(m);
            selectedNotes.push_back((int)c->notes.size() - 1);
            maxEnd = juce::jmax(maxEnd, m.startBeats + m.durationBeats);
        }
        if (maxEnd > c->lengthBeats) c->lengthBeats = std::ceil(maxEnd / 4.0) * 4.0;
        if (std::abs(pixelsPerBeat - fitPixelsPerBeat()) < 1.0) fitMidiZoom(); else clampMidiView();
        finishEdit("已粘贴 " + juce::String((int)copiedNotes.size()) + " 个音符于第 " + juce::String(base, 2) + " 拍");
    }

    void ClipEditor::duplicateSelected()
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "midi" || c->notes.empty()) return;
        std::vector<int> targets = selectedNotes;
        if (targets.empty()) for (int i = 0; i < (int)c->notes.size(); ++i) targets.push_back(i);
        std::sort(targets.begin(), targets.end());
        targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
        double minStart = 1e18, maxEnd = 0.0;
        for (int i : targets)
        {
            if (i < 0 || i >= (int)c->notes.size()) continue;
            minStart = juce::jmin(minStart, c->notes[(size_t)i].startBeats);
            maxEnd = juce::jmax(maxEnd, c->notes[(size_t)i].startBeats + c->notes[(size_t)i].durationBeats);
        }
        const double delta = juce::jmax(0.25, maxEnd - minStart);
        pushUndo();
        std::vector<MidiNote> copies;
        for (int i : targets)
            if (i >= 0 && i < (int)c->notes.size()) copies.push_back(c->notes[(size_t)i]);
        selectedNotes.clear();
        double newMaxEnd = c->lengthBeats;
        for (auto& n : copies)
        {
            MidiNote m = n;
            m.startBeats = n.startBeats + delta;
            c->notes.push_back(m);
            selectedNotes.push_back((int)c->notes.size() - 1);
            newMaxEnd = juce::jmax(newMaxEnd, m.startBeats + m.durationBeats);
        }
        if (newMaxEnd > c->lengthBeats) c->lengthBeats = std::ceil(newMaxEnd / 4.0) * 4.0;
        if (std::abs(pixelsPerBeat - fitPixelsPerBeat()) < 1.0) fitMidiZoom(); else clampMidiView();
        finishEdit("已再制 " + juce::String((int)copies.size()) + " 个音符（+ " + juce::String(delta, 2) + " 拍）");
    }

    void ClipEditor::legatoSelected()
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "midi" || c->notes.empty()) return;
        std::vector<int> targets = selectedNotes;
        if (targets.empty()) for (int i = 0; i < (int)c->notes.size(); ++i) targets.push_back(i);
        std::sort(targets.begin(), targets.end());
        targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
        targets.erase(std::remove_if(targets.begin(), targets.end(), [c](int i) { return i < 0 || i >= (int)c->notes.size(); }), targets.end());
        if (targets.empty()) return;
        pushUndo();
        const double len = clipLen();
        for (int i : targets)
        {
            auto& n = c->notes[(size_t)i];
            double nextStart = len;
            for (int j : targets)
            {
                const double s = c->notes[(size_t)j].startBeats;
                if (s > n.startBeats + 1e-4) nextStart = juce::jmin(nextStart, s);
            }
            n.durationBeats = juce::jmax(0.0625, nextStart - n.startBeats);
        }
        finishEdit("已连奏 " + juce::String((int)targets.size()) + " 个音符（时值延伸到下一个音符起点）");
    }

    void ClipEditor::nudgeSelected(double beats, int semis)
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "midi" || selectedNotes.empty()) return;
        pushUndo();
        for (int i : selectedNotes)
        {
            if (i < 0 || i >= (int)c->notes.size()) continue;
            auto& n = c->notes[(size_t)i];
            n.startBeats = juce::jlimit(0.0, juce::jmax(0.0, clipLen() - n.durationBeats), n.startBeats + beats);
            n.pitch = juce::jlimit(0, 127, n.pitch + semis);
        }
        finishEdit(beats != 0.0 ? "音符微调 " + juce::String(beats, 2) + " 拍" : "音符移调 " + juce::String(semis) + " 半音");
    }

    // ===================== Audio 编辑 =====================

    void ClipEditor::loadWaveForClip(const Clip& c)
    {
        if (c.assetId == loadedAssetId && waveLoaded) return;
        loadedAssetId = c.assetId;
        waveLoaded = false;
        waveMin.clear(); waveMax.clear();
        audioDurationSec = 0.0; audioSampleRate = 48000.0; audioChannels = 2; audioFilePeak = 0.0;
        const auto file = store.getAssetFile(c.assetId);
        if (!file.existsAsFile()) return;
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(file));
        if (reader == nullptr || reader->lengthInSamples <= 0) return;
        const int ch = juce::jlimit(1, 2, (int)reader->numChannels);
        const int len = (int)reader->lengthInSamples;
        audioSampleRate = juce::jmax(1.0, reader->sampleRate);
        audioChannels = ch;
        audioDurationSec = (double)len / audioSampleRate;
        juce::AudioBuffer<float> buf(ch, len);
        reader->read(&buf, 0, len, 0, true, ch > 1);
        const int buckets = 8192;
        waveMin.assign((size_t)buckets, 0.0f);
        waveMax.assign((size_t)buckets, 0.0f);
        for (int b = 0; b < buckets; ++b)
        {
            const int start = (int)((int64_t)b * len / buckets);
            const int end = juce::jmax(start + 1, (int)((int64_t)(b + 1) * len / buckets));
            float mn = 0.0f, mx = 0.0f;
            for (int i = start; i < end && i < len; ++i)
            {
                float v = buf.getSample(0, i);
                if (ch > 1) v = 0.5f * (v + buf.getSample(1, i));
                mn = juce::jmin(mn, v);
                mx = juce::jmax(mx, v);
            }
            waveMin[(size_t)b] = mn;
            waveMax[(size_t)b] = mx;
        }
        audioFilePeak = buf.getMagnitude(0, len);
        waveLoaded = true;
    }

    void ClipEditor::syncAudioSliders()
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "audio") return;
        const double db = juce::jlimit(-24.0, 12.0, gainToDb(c->gain));
        gainSlider.setValue(db, juce::dontSendNotification);
        fadeInSlider.setValue(juce::jlimit(0.0, 3.0, c->fadeInSec), juce::dontSendNotification);
        fadeOutSlider.setValue(juce::jlimit(0.0, 3.0, c->fadeOutSec), juce::dontSendNotification);
        reverseBtn.setToggleState(c->reversed, juce::dontSendNotification);
    }

    void ClipEditor::syncMidiControls()
    {
        auto* c = getClip();
        if (c == nullptr) return;
        drawToolBtn.setToggleState(!selectTool, juce::dontSendNotification);
        selectToolBtn.setToggleState(selectTool, juce::dontSendNotification);
        scaleBtn.setToggleState(scaleHighlight, juce::dontSendNotification);
        if (c->kind == "midi" && !selectedNotes.empty() && !audioSliderDragging)
        {
            const int i = selectedNotes.front();
            if (i >= 0 && i < (int)c->notes.size())
                velSlider.setValue(c->notes[(size_t)i].velocity, juce::dontSendNotification);
        }
    }

    void ClipEditor::normalizeClip()
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "audio" || !waveLoaded || waveMin.empty()) return;
        const int buckets = (int)waveMin.size();
        const double sr = audioSampleRate;
        const double s0 = juce::jlimit(0.0, audioDurationSec, c->offsetSec);
        const double s1 = juce::jlimit(0.0, audioDurationSec, c->offsetSec + c->durationSec);
        const int b0 = juce::jlimit(0, buckets - 1, (int)(s0 / audioDurationSec * buckets));
        const int b1 = juce::jlimit(b0 + 1, buckets, (int)(s1 / audioDurationSec * buckets + 0.999));
        float peak = 0.0f;
        for (int b = b0; b < b1; ++b)
            peak = juce::jmax(peak, juce::jmax(std::abs(waveMin[(size_t)b]), std::abs(waveMax[(size_t)b])));
        if (peak < 1e-4f) { if (onStatus) onStatus("片段几乎无声，无法规范化"); return; }
        pushUndo();
        c->gain = juce::jlimit(0.05, 4.0, 0.89 / (double)peak);
        juce::ignoreUnused(sr);
        syncAudioSliders();
        finishEdit("已规范化：峰值提升到 -1.0 dBFS，片段增益 " + juce::String(gainToDb(c->gain), 1) + " dB");
    }

    void ClipEditor::reverseClip()
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "audio") return;
        pushUndo();
        c->reversed = !c->reversed;
        syncAudioSliders();
        finishEdit(c->reversed ? "已开启倒放" : "已关闭倒放");
    }

    // ===================== Warp 标记编辑（保音高 WSOLA） =====================

    void ClipEditor::toggleWarp()
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "audio") return;
        if (!c->warpEnabled)
        {
            if (!waveLoaded || audioDurationSec <= 0.01)
            {
                if (onStatus) onStatus("无法开启 Warp：音频素材波形尚未加载");
                updateControlState();
                return;
            }
            pushUndo();
            const double spb = project != nullptr ? 60.0 / juce::jmax(20.0, project->bpm) : 0.5;
            const double outDur = clipOutputDuration(*c);
            const double endBeat = juce::jmax(0.05, outDur / spb);
            const double srcStart = juce::jlimit(0.0, audioDurationSec, c->offsetSec);
            const double srcEnd = juce::jlimit(srcStart + 0.001, audioDurationSec, srcStart + outDur);
            c->warpContentStartBeats = 0.0;
            c->warpMarkers.clear();
            c->warpMarkers.push_back({ 0.0, srcStart });
            c->warpMarkers.push_back({ endBeat, srcEnd });
            c->warpEnabled = true;
            c->lengthBeats = endBeat;
            audioSelActive = false;
            audioSelStartSec = audioSelEndSec = 0.0;
            fitAudioZoom();
            finishEdit("Warp 已开启：当前线性 1.00x · 保音高 WSOLA · 拖动标记改变拉伸、不改变音高");
        }
        else
        {
            pushUndo();
            c->warpEnabled = false;
            audioSelActive = false;
            audioSelStartSec = audioSelEndSec = 0.0;
            fitAudioZoom();
            finishEdit("Warp 已关闭（标记已保留，重新开启可继续编辑）");
        }
    }

    void ClipEditor::resetWarpMap()
    {
        auto* c = getClip();
        if (c == nullptr || !warpActive(*c)) return;
        pushUndo();
        const double spb = project != nullptr ? 60.0 / juce::jmax(20.0, project->bpm) : 0.5;
        const double outDur = clipOutputDuration(*c);
        const double endBeat = juce::jmax(0.05, outDur / spb);
        const double srcStart = juce::jlimit(0.0, audioDurationSec, c->offsetSec);
        const double srcEnd = juce::jlimit(srcStart + 0.001, audioDurationSec, srcStart + outDur);
        c->warpContentStartBeats = 0.0;
        c->warpMarkers.clear();
        c->warpMarkers.push_back({ 0.0, srcStart });
        c->warpMarkers.push_back({ endBeat, srcEnd });
        fitAudioZoom();
        finishEdit("Warp 映射已重置为 1.00x 线性（保留保音高引擎）");
    }

    int ClipEditor::addWarpMarkerAtOutputSec(double outputSec)
    {
        auto* c = getClip();
        if (c == nullptr || !warpActive(*c)) return -1;
        const double spb = project != nullptr ? 60.0 / juce::jmax(20.0, project->bpm) : 0.5;
        const double outDur = clipOutputDuration(*c);
        const double localSec = juce::jlimit(0.0, outDur, outputSec);
        const double forwardSec = c->reversed ? (outDur - localSec) : localSec;
        const double contentBeat = c->warpContentStartBeats + forwardSec / spb;
        for (auto& m : c->warpMarkers)
        {
            if (std::abs(m.beat - contentBeat) < 0.05)
            {
                if (onStatus) onStatus("此处已有 Warp 标记（或距离过近）");
                return -1;
            }
        }
        WarpPoint wp;
        wp.beat = contentBeat;
        wp.sec = juce::jlimit(0.0, audioDurationSec, warpSecAtBeat(c->warpMarkers, contentBeat));
        auto it = std::lower_bound(c->warpMarkers.begin(), c->warpMarkers.end(), wp,
                                   [](const WarpPoint& a, const WarpPoint& b) { return a.beat < b.beat; });
        const int idx = (int)(it - c->warpMarkers.begin());
        c->warpMarkers.insert(it, wp);
        return idx;
    }

    bool ClipEditor::computeWarpMarkerDragBeat(int index, double visualOutputSec, bool bypassSnap, double& newBeat) const
    {
        auto* c = getClip();
        if (c == nullptr || !warpActive(*c) || index < 0 || index >= (int)c->warpMarkers.size()) return false;
        const double outDur = clipOutputDuration(*c);
        const double spb = project != nullptr ? 60.0 / juce::jmax(20.0, project->bpm) : 0.5;
        const double visSec = juce::jlimit(0.0, outDur, visualOutputSec);
        const double forwardSec = c->reversed ? (outDur - visSec) : visSec;
        double outBeat = forwardSec / spb;
        if (!bypassSnap && snapBeats > 0.0) outBeat = std::round(outBeat / snapBeats) * snapBeats;
        double newAbs = c->warpContentStartBeats + outBeat;
        const double minAbs = index > 0 ? c->warpMarkers[(size_t)index - 1].beat + 0.05 : c->warpContentStartBeats;
        const double maxAbs = index + 1 < (int)c->warpMarkers.size()
            ? c->warpMarkers[(size_t)index + 1].beat - 0.05 : clipOutputEndBeat(*c);
        newAbs = juce::jlimit(minAbs, juce::jmax(minAbs, maxAbs), newAbs);
        if (std::abs(newAbs - c->warpMarkers[(size_t)index].beat) < 1.0e-6) return false;
        newBeat = newAbs;
        return true;
    }

    juce::String ClipEditor::runWarpInteractionSmoke()
    {
        juce::StringArray lines;
        auto* c = getClip();
        if (c == nullptr || !warpActive(*c))
        {
            lines.add("warpTarget=0");
            lines.add("RESULT=FAIL");
            return lines.joinIntoString("\n");
        }
        const int initialCount = (int)c->warpMarkers.size();
        const double outDur = clipOutputDuration(*c);
        const double spb = project != nullptr ? 60.0 / juce::jmax(20.0, project->bpm) : 0.5;
        lines.add("initialMarkers=" + juce::String(initialCount) + " outDur=" + juce::String(outDur, 2) + " spb=" + juce::String(spb, 3));

        // 1) 添加中间标记（输出 25% 处，避开示例工程自带的中点标记）
        const size_t oldUndo = undoStack.size();
        pushUndo();
        const int added = addWarpMarkerAtOutputSec(outDur * 0.25);
        const bool addOk = added >= 0 && (int)c->warpMarkers.size() == initialCount + 1;
        lines.add("addMarker=" + juce::String(addOk ? "1" : "0") + " index=" + juce::String(added) + " count=" + juce::String((int)c->warpMarkers.size()));
        if (!addOk)
        {
            while (undoStack.size() > oldUndo) undoStack.pop_back();
            lines.add("RESULT=FAIL");
            return lines.joinIntoString("\n");
        }

        // 2) 拖动该标记到输出 35% 处（按吸附网格计算）
        double newBeat = 0.0;
        const bool dragChanged = computeWarpMarkerDragBeat(added, outDur * 0.35, false, newBeat);
        if (dragChanged) { pushUndo(); c->warpMarkers[(size_t)added].beat = newBeat; }
        const double expectedBeat = std::round((outDur * 0.35 / spb) / juce::jmax(0.001, snapBeats)) * snapBeats;
        const bool dragOk = dragChanged && std::abs((c->warpMarkers[(size_t)added].beat - c->warpContentStartBeats) - expectedBeat) < 0.01;
        lines.add("dragMarker=" + juce::String(dragOk ? "1" : "0") + " relBeat=" + juce::String(c->warpMarkers[(size_t)added].beat - c->warpContentStartBeats, 3)
                  + " expected=" + juce::String(expectedBeat, 3));

        // 3) 删除该标记
        deleteWarpMarker(added);
        const bool delOk = (int)c->warpMarkers.size() == initialCount;
        lines.add("deleteMarker=" + juce::String(delOk ? "1" : "0") + " count=" + juce::String((int)c->warpMarkers.size()));

        // 4) 撤销：删除 → 拖动 → 添加，应逐步回到初始状态
        undo(); // undo delete -> 恢复到拖动后状态
        const bool undoDeleteOk = (int)c->warpMarkers.size() == initialCount + 1 && added < (int)c->warpMarkers.size()
                                  && std::abs(c->warpMarkers[(size_t)added].beat - newBeat) < 0.01;
        undo(); // undo drag -> 恢复到添加时的中点拍位置
        const double midRel = c->warpMarkers.size() > (size_t)added ? c->warpMarkers[(size_t)added].beat - c->warpContentStartBeats : -1.0;
        const double midExpected = outDur * 0.25 / spb;
        const bool undoDragOk = (int)c->warpMarkers.size() == initialCount + 1 && std::abs(midRel - midExpected) < 0.02;
        undo(); // undo add -> 回到初始标记数
        const bool undoAllOk = (int)c->warpMarkers.size() == initialCount;
        lines.add("undoOk=" + juce::String(undoDeleteOk && undoDragOk && undoAllOk ? "1" : "0")
                  + " afterUndoDelete=" + juce::String(undoDeleteOk ? "1" : "0")
                  + " afterUndoDrag=" + juce::String(undoDragOk ? "1" : "0")
                  + " afterUndoAll=" + juce::String(undoAllOk ? "1" : "0"));

        // 5) 重置映射保持线性、标记数回到 2
        resetWarpMap();
        const bool resetOk = warpActive(*c) && c->warpMarkers.size() == 2;
        lines.add("resetMap=" + juce::String(resetOk ? "1" : "0") + " markers=" + juce::String((int)c->warpMarkers.size()));

        const bool ok = addOk && dragOk && delOk && undoDeleteOk && undoDragOk && undoAllOk && resetOk;
        lines.add(ok ? "RESULT=PASS" : "RESULT=FAIL");
        return lines.joinIntoString("\n");
    }

    void ClipEditor::deleteWarpMarker(int index)
    {
        auto* c = getClip();
        if (c == nullptr || !warpActive(*c) || index < 0 || index >= (int)c->warpMarkers.size()) return;
        if (c->warpMarkers.size() <= 2)
        {
            if (onStatus) onStatus("至少保留 2 个 Warp 标记（起点与终点），无法继续删除");
            return;
        }
        pushUndo();
        c->warpMarkers.erase(c->warpMarkers.begin() + index);
        dragWarpIndex = -1;
        finishEdit("已删除 Warp 标记（剩余 " + juce::String((int)c->warpMarkers.size()) + " 个）");
    }

    void ClipEditor::showWarpMenu(int screenX, int screenY, double outputSec)
    {
        auto* c = getClip();
        if (c == nullptr || !warpActive(*c)) return;
        const int hit = warpMarkerAt(*c, (int)std::round((double)audioSecToX(outputSec)));
        juce::PopupMenu menu;
        menu.addItem(1, "在此处添加 Warp 标记");
        menu.addItem(2, "删除该 Warp 标记", hit >= 0 && c->warpMarkers.size() > 2);
        menu.addSeparator();
        menu.addItem(3, "重置为 1.00x 线性映射");
        menu.addItem(4, "关闭 Warp");
        juce::Component::SafePointer<ClipEditor> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(juce::Rectangle<int>(screenX, screenY, 1, 1)),
            [safe, outputSec, hit](int result)
            {
                if (safe == nullptr || result == 0) return;
                auto* cc = safe->getClip();
                if (cc == nullptr || !safe->warpActive(*cc)) return;
                if (result == 1)
                {
                    safe->pushUndo();
                    const int n = (int)cc->warpMarkers.size();
                    const int idx = safe->addWarpMarkerAtOutputSec(outputSec);
                    if (idx >= 0) safe->finishEdit("已添加 Warp 标记 · 当前 " + juce::String((int)cc->warpMarkers.size()) + " 个");
                    else if (!safe->undoStack.empty() && (int)cc->warpMarkers.size() == n) safe->undoStack.pop_back();
                }
                else if (result == 2) safe->deleteWarpMarker(hit);
                else if (result == 3) safe->resetWarpMap();
                else if (result == 4)
                {
                    safe->pushUndo();
                    cc->warpEnabled = false;
                    safe->fitAudioZoom();
                    safe->finishEdit("Warp 已关闭（标记已保留）");
                }
            });
    }

    void ClipEditor::cropToSelection()
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "audio" || !audioSelActive) return;
        const double a = juce::jlimit(0.0, audioDurationSec, juce::jmin(audioSelStartSec, audioSelEndSec));
        const double b = juce::jlimit(0.0, audioDurationSec, juce::jmax(audioSelStartSec, audioSelEndSec));
        if (b - a < 0.05) { if (onStatus) onStatus("选区太短（至少 0.05 秒）"); return; }
        pushUndo();
        c->offsetSec = a;
        c->durationSec = b - a;
        {
            const double spb = project != nullptr ? 60.0 / juce::jmax(20.0, project->bpm) : 0.5;
            c->lengthBeats = juce::jmax(0.25, (b - a) / spb);
        }
        audioSelActive = false;
        audioSelStartSec = audioSelEndSec = 0.0;
        syncAudioSliders();
        finishEdit("已裁剪片段到选区：" + juce::String(a, 2) + "s → " + juce::String(b, 2) + "s（" + juce::String(b - a, 2) + "s）");
    }

    void ClipEditor::resetAudioClip()
    {
        auto* c = getClip();
        if (c == nullptr || c->kind != "audio") return;
        pushUndo();
        c->offsetSec = 0.0;
        c->durationSec = audioDurationSec > 0.05 ? audioDurationSec : c->durationSec;
        c->gain = 1.0;
        c->fadeInSec = 0.0;
        c->fadeOutSec = 0.0;
        c->reversed = false;
        c->warpEnabled = false;
        c->warpContentStartBeats = 0.0;
        c->warpMarkers.clear();
        {
            const double spb = project != nullptr ? 60.0 / juce::jmax(20.0, project->bpm) : 0.5;
            c->lengthBeats = juce::jmax(0.25, c->durationSec / spb);
        }
        audioSelActive = false;
        audioSelStartSec = audioSelEndSec = 0.0;
        fitAudioZoom();
        syncAudioSliders();
        finishEdit("已重置音频片段：完整素材 · 0 dB · 无淡入淡出 · 正向 · Warp 关闭");
    }

    // ===================== 控件状态与布局 =====================

    void ClipEditor::updateControlState()
    {
        auto* c = getClip();
        const bool has = c != nullptr;
        const bool midi = has && c->kind == "midi";
        const bool audio = has && c->kind == "audio";

        auto vis = [](juce::Component& comp, bool v) { comp.setVisible(v); };
        vis(undoBtn, has); vis(redoBtn, has);
        vis(zoomOutBtn, has); vis(zoomFitBtn, has); vis(zoomInBtn, has);

        vis(drawToolBtn, midi); vis(selectToolBtn, midi); vis(copyBtn, midi); vis(pasteBtn, midi); vis(delBtn, midi);
        vis(snapCombo, midi); vis(scaleBtn, midi); vis(quantBtn, midi); vis(humanBtn, midi);
        vis(velLabel, midi); vis(velSlider, midi);
        vis(transDownBtn, midi); vis(transUpBtn, midi); vis(lenMinusBtn, midi); vis(lenPlusBtn, midi);
        vis(selectAllBtn, midi); vis(dupBtn, midi); vis(legatoBtn, midi);

        vis(normalizeBtn, audio); vis(reverseBtn, audio); vis(cropBtn, audio); vis(clearSelBtn, audio); vis(resetClipBtn, audio);
        vis(warpBtn, audio); vis(warpResetBtn, audio);
        vis(gainLabel, audio); vis(gainSlider, audio); vis(fadeInLabel, audio); vis(fadeInSlider, audio);
        vis(fadeOutLabel, audio); vis(fadeOutSlider, audio);

        undoBtn.setEnabled(!undoStack.empty());
        redoBtn.setEnabled(!redoStack.empty());
        if (midi)
        {
            const int nNotes = (int)c->notes.size();
            delBtn.setEnabled(!selectedNotes.empty());
            copyBtn.setEnabled(nNotes > 0);
            pasteBtn.setEnabled(!copiedNotes.empty());
            quantBtn.setEnabled(nNotes > 0);
            humanBtn.setEnabled(nNotes > 0);
            transDownBtn.setEnabled(nNotes > 0);
            transUpBtn.setEnabled(nNotes > 0);
            lenMinusBtn.setEnabled(c->lengthBeats > 4.0);
            lenPlusBtn.setEnabled(c->lengthBeats < 256.0);
            selectAllBtn.setEnabled(nNotes > 0);
            dupBtn.setEnabled(nNotes > 0);
            legatoBtn.setEnabled(nNotes > 0);
            velSlider.setEnabled(!selectedNotes.empty());
            scaleBtn.setToggleState(scaleHighlight, juce::dontSendNotification);
            drawToolBtn.setToggleState(!selectTool, juce::dontSendNotification);
            selectToolBtn.setToggleState(selectTool, juce::dontSendNotification);
        }
        if (audio)
        {
            const bool warpOn = warpActive(*c);
            const bool hasSel = audioSelActive && std::abs(audioSelEndSec - audioSelStartSec) >= 0.05;
            cropBtn.setEnabled(hasSel && waveLoaded && !warpOn);
            clearSelBtn.setEnabled(audioSelActive && !warpOn);
            normalizeBtn.setEnabled(waveLoaded);
            resetClipBtn.setEnabled(waveLoaded);
            reverseBtn.setToggleState(c->reversed, juce::dontSendNotification);
            warpBtn.setToggleState(c->warpEnabled, juce::dontSendNotification);
            warpBtn.setEnabled(waveLoaded);
            warpResetBtn.setEnabled(warpOn);
        }
    }

    void ClipEditor::layoutHeader()
    {
        const int w = juce::jmax(300, getWidth());
        auto* c = getClip();
        const bool audio = c != nullptr && c->kind == "audio";
        const int y1 = 6, h1 = 26, gap = 5;
        int x = w - 12;
        auto placeR = [&](juce::Component& comp, int width)
        {
            x -= width;
            comp.setBounds(x, y1, width, h1);
            x -= gap;
        };
        if (audio)
        {
            placeR(resetClipBtn, 48);
            placeR(clearSelBtn, 68);
            placeR(cropBtn, 74);
            placeR(reverseBtn, 64);
            placeR(normalizeBtn, 62);
            placeR(redoBtn, 66);
            placeR(undoBtn, 66);
        }
        else
        {
            placeR(delBtn, 50);
            placeR(pasteBtn, 46);
            placeR(copyBtn, 46);
            placeR(redoBtn, 66);
            placeR(undoBtn, 66);
            placeR(selectToolBtn, 62);
            placeR(drawToolBtn, 62);
        }
        titleLabel.setBounds(12, 5, juce::jmax(80, x - 14), 28);

        // Row 2 工具条
        int lx = 12;
        const int y2 = 35, h2 = 24;
        auto placeL = [&](juce::Component& comp, int width, int g = 6)
        {
            comp.setBounds(lx, y2, width, h2);
            lx += width + g;
        };
        if (audio)
        {
            placeL(gainLabel, 28, 3);
            placeL(gainSlider, 132, 8);
            placeL(fadeInLabel, 28, 3);
            placeL(fadeInSlider, 112, 8);
            placeL(fadeOutLabel, 28, 3);
            placeL(fadeOutSlider, 112, 12);
            placeL(warpBtn, 58, 5);
            placeL(warpResetBtn, 66, 5);
        }
        else
        {
            placeL(snapCombo, 78, 6);
            placeL(scaleBtn, 52);
            placeL(quantBtn, 52);
            placeL(humanBtn, 60, 8);
            placeL(velLabel, 28, 2);
            placeL(velSlider, 136, 10);
            placeL(transDownBtn, 60);
            placeL(transUpBtn, 60);
            placeL(lenMinusBtn, 62);
            placeL(lenPlusBtn, 62);
            placeL(selectAllBtn, 48, 8);
            placeL(dupBtn, 48);
            placeL(legatoBtn, 48);
        }
        int zx = w - 12;
        auto placeZR = [&](juce::Component& comp, int width)
        {
            zx -= width;
            comp.setBounds(zx, y2, width, h2);
            zx -= 5;
        };
        placeZR(zoomInBtn, 28);
        placeZR(zoomFitBtn, 42);
        placeZR(zoomOutBtn, 28);
    }

    void ClipEditor::resized()
    {
        layoutHeader();
    }

    // ===================== 绘制辅助 =====================

    void ClipEditor::parseScale(bool inScale[12], int& root, bool& minor) const
    {
        for (int i = 0; i < 12; ++i) inScale[i] = false;
        root = 0;
        minor = true;
        juce::String key = project != nullptr ? project->key.trim() : juce::String("C minor");
        if (key.isNotEmpty())
        {
            const auto parts = juce::StringArray::fromTokens(key, " ", "");
            if (!parts.isEmpty()) root = parsePitchClass(parts[0]);
            const auto mode = key.toLowerCase();
            minor = mode.contains("minor") || mode.contains("min") || mode.contains("小调");
            if (!minor && (mode.contains("major") || mode.contains("maj") || mode.contains("大调"))) minor = false;
        }
        static const int majorScale[] = { 0, 2, 4, 5, 7, 9, 11 };
        static const int minorScale[] = { 0, 2, 3, 5, 7, 8, 10 };
        const int* sc = minor ? minorScale : majorScale;
        for (int i = 0; i < 7; ++i) inScale[(root + sc[i]) % 12] = true;
    }

    void ClipEditor::drawEmpty(juce::Graphics& g, const juce::String& msg)
    {
        const int top = kHeaderH;
        g.saveState();
        g.reduceClipRegion(0, top, getWidth(), getHeight() - top);
        g.setColour(panel());
        g.fillRect(0, top, getWidth(), getHeight() - top);
        g.setColour(stroke());
        g.drawHorizontalLine(top, 0.0f, (float)getWidth());
        g.setColour(dim());
        g.setFont(font(13.0f));
        g.drawFittedText(msg, 24, top + 20, juce::jmax(40, getWidth() - 48), juce::jmax(20, getHeight() - top - 40), juce::Justification::centred, 2);
        g.restoreState();
    }

    void ClipEditor::drawMidi(juce::Graphics& g, Clip& c)
    {
        const auto grid = midiGridArea();
        const auto vel = velArea();
        const int nRows = midiRows();
        const double len = clipLen();
        const auto trackCol = (project != nullptr && trackIndex >= 0 && trackIndex < (int)project->tracks.size())
            ? colourFromHex(project->tracks[(size_t)trackIndex].color) : accent();

        bool inScale[12]; int root = 0; bool minor = true;
        parseScale(inScale, root, minor);

        // 键盘 & 网格背景
        for (int r = 0; r < nRows; ++r)
        {
            const int p = lowPitch + nRows - 1 - r;
            const int y = grid.getY() + r * kRowH;
            const bool black = isBlackKey(p);
            const bool scaleOk = inScale[((p % 12) + 12) % 12];
            juce::Colour rowCol = black ? bg().darker(0.15f) : panel2().darker(0.22f);
            if (scaleHighlight)
            {
                if (scaleOk && !black) rowCol = rowCol.brighter(0.10f).withRotatedHue(0.0f);
                if (!scaleOk) rowCol = rowCol.darker(0.22f);
            }
            g.setColour(rowCol);
            g.fillRect(grid.getX(), y, grid.getWidth(), kRowH - 1);
            if (p % 12 == root && scaleHighlight)
            {
                g.setColour(accent().withAlpha(0.07f));
                g.fillRect(grid.getX(), y, grid.getWidth(), kRowH - 1);
            }
            // 钢琴键
            g.setColour(black ? juce::Colour(0xff131722) : (scaleHighlight && !scaleOk ? juce::Colour(0xff9aa3b8) : juce::Colour(0xffe6ebf7)));
            g.fillRect(0, y, black ? 32 : kKeysW - 1, kRowH - 1);
            if (scaleHighlight && p % 12 == root)
            {
                g.setColour(accent().withAlpha(0.75f));
                g.fillRect(0, y, 4, kRowH - 1);
            }
            g.setColour(stroke().withAlpha(0.45f));
            g.drawHorizontalLine(y + kRowH - 1, 0.0f, (float)kKeysW);
            if (p % 12 == 0)
            {
                g.setColour(juce::Colour(0xff2a3245));
                g.setFont(monoFont(8.5f));
                g.drawText(pitchName(p), 4, y, kKeysW - 8, kRowH, juce::Justification::centredRight, false);
            }
        }

        // 网格线
        g.saveState();
        g.reduceClipRegion(grid);
        const double visibleBeats = (double)grid.getWidth() / juce::jmax(1.0, pixelsPerBeat);
        double minorStep = 0.25;
        if (pixelsPerBeat < 14.0) minorStep = 4.0;
        else if (pixelsPerBeat < 26.0) minorStep = 1.0;
        else if (pixelsPerBeat < 52.0) minorStep = 0.5;
        else if (pixelsPerBeat < 108.0) minorStep = 0.25;
        else minorStep = 0.125;
        const double bStart = std::floor(viewStartBeat / minorStep) * minorStep;
        const double bEnd = viewStartBeat + visibleBeats + minorStep;
        for (double b = bStart; b <= bEnd + 1e-6; b += minorStep)
        {
            if (b < -1e-6) continue;
            const float x = beatToX(b);
            const bool isBeat = std::abs(b - std::round(b)) < 1e-4;
            const bool isBar = isBeat && (((long long)std::llround(b)) % 4 == 0);
            if (isBar) g.setColour(stroke().brighter(0.28f));
            else if (isBeat) g.setColour(stroke().withAlpha(0.85f));
            else g.setColour(stroke().withAlpha(0.28f));
            g.drawVerticalLine((int)std::round(x), (float)grid.getY(), (float)grid.getBottom());
        }
        // 超出片段长度的区域压暗
        if (len < viewStartBeat + visibleBeats)
        {
            const float xEnd = beatToX(len);
            g.setColour(juce::Colours::black.withAlpha(0.35f));
            g.fillRect(juce::Rectangle<float>(juce::jmax((float)grid.getX(), xEnd), (float)grid.getY(),
                                              juce::jmax(0.0f, (float)grid.getRight() - juce::jmax((float)grid.getX(), xEnd)),
                                              (float)grid.getHeight()));
        }

        // 音符
        for (int i = 0; i < (int)c.notes.size(); ++i)
        {
            const auto& n = c.notes[(size_t)i];
            auto r = noteRect(n);
            if (r.getRight() < grid.getX() || r.getX() > grid.getRight()) continue;
            const bool sel = isSelected(i);
            const float velA = 0.42f + 0.52f * (float)juce::jlimit(1, 127, n.velocity) / 127.0f;
            auto col = trackCol.withMultipliedBrightness(0.72f + 0.55f * (float)juce::jlimit(1, 127, n.velocity) / 127.0f);
            if (r.getWidth() >= 4.0f)
            {
                g.setColour(col.withAlpha(velA));
                g.fillRoundedRectangle(r, 2.5f);
                g.setColour(juce::Colours::white.withAlpha(0.22f));
                g.fillRect(r.getX() + 2.0f, r.getY() + 1.0f, juce::jmax(0.0f, r.getWidth() - 4.0f), 1.5f);
                if (r.getWidth() > 12.0f)
                {
                    g.setColour(juce::Colours::black.withAlpha(0.20f));
                    g.fillRect(r.getRight() - 4.0f, r.getY() + 1.5f, 2.2f, r.getHeight() - 3.0f);
                }
                g.setColour(sel ? juce::Colours::white : col.brighter(0.35f));
                g.drawRoundedRectangle(r.reduced(0.4f), 2.5f, sel ? 1.7f : 0.8f);
                if (r.getWidth() > 30.0f)
                {
                    g.setColour(juce::Colour(0xff08101c));
                    g.setFont(monoFont(8.5f));
                    g.drawText(pitchName(n.pitch), r.toNearestInt().reduced(3, 0), juce::Justification::centredLeft, false);
                }
            }
            else
            {
                g.setColour(col.brighter(0.35f));
                g.fillRect(r.getX(), r.getY(), 3.0f, r.getHeight());
            }
        }

        // 框选
        if (dragMode == DragMode::Marquee)
        {
            const auto mr = juce::Rectangle<int>(marqueeStart, marqueeEnd).getIntersection(grid);
            g.setColour(accent().withAlpha(0.14f));
            g.fillRect(mr);
            g.setColour(accent());
            g.drawRect(mr, 1);
        }

        // 播放头（片段内局部拍）
        const double localPlay = playheadBeat - c.startBeats;
        if (localPlay >= 0.0 && localPlay <= len + 0.001)
        {
            const float px = beatToX(localPlay);
            g.setColour(red());
            g.drawVerticalLine((int)std::round(px), (float)grid.getY(), (float)grid.getBottom());
            juce::Path tri;
            tri.addTriangle(px - 4.0f, (float)grid.getY(), px + 4.0f, (float)grid.getY(), px, (float)grid.getY() + 6.0f);
            g.fillPath(tri);
        }
        g.restoreState();

        // 力度轨
        {
            g.setColour(panel2().darker(0.18f));
            g.fillRect(vel);
            g.setColour(stroke());
            g.drawRect(vel, 1);
            g.setColour(dim());
            g.setFont(font(10.0f));
            g.drawText("力度", 0, vel.getY(), kKeysW - 6, vel.getHeight(), juce::Justification::centredRight, false);
            const int top = vel.getY() + 6, bottom = vel.getBottom() - 6;
            g.setColour(stroke().withAlpha(0.45f));
            g.drawHorizontalLine(top + (bottom - top) / 2, (float)vel.getX(), (float)vel.getRight());
            g.saveState();
            g.reduceClipRegion(vel);
            for (int i = 0; i < (int)c.notes.size(); ++i)
            {
                const auto& n = c.notes[(size_t)i];
                const float bx = beatToX(n.startBeats);
                if (bx < vel.getX() - 6 || bx > vel.getRight() + 6) continue;
                const bool sel = isSelected(i);
                const float frac = (float)juce::jlimit(1, 127, n.velocity) / 127.0f;
                const float h = juce::jmax(3.0f, frac * (float)(bottom - top));
                juce::Rectangle<float> bar(bx - 2.5f, (float)bottom - h, 5.0f, h);
                g.setColour((sel ? juce::Colours::white : trackCol.brighter(0.2f)).withAlpha(sel ? 0.95f : 0.72f));
                g.fillRect(bar);
                g.setColour(sel ? juce::Colours::white : trackCol.brighter(0.45f));
                g.fillEllipse(bx - 4.0f, (float)bottom - h - 3.0f, 8.0f, 8.0f);
            }
            g.restoreState();
            // 力度轨标题角
            g.setColour(stroke());
            g.drawHorizontalLine(kHeaderH + kRulerH + 1, 0.0f, (float)getWidth());
        }

        // 标尺
        g.setColour(panel().darker(0.15f));
        g.fillRect(kKeysW, kHeaderH, getWidth() - kKeysW, kRulerH);
        g.setColour(panel());
        g.fillRect(0, kHeaderH, kKeysW, kRulerH);
        g.setColour(stroke());
        g.drawHorizontalLine(kHeaderH + kRulerH - 1, 0.0f, (float)getWidth());
        g.drawVerticalLine(kKeysW - 1, (float)kHeaderH, (float)getHeight());
        g.saveState();
        g.reduceClipRegion(kKeysW, kHeaderH, getWidth() - kKeysW, kRulerH);
        const int barStride = juce::jmax(1, (int)std::ceil(46.0 / juce::jmax(1.0, 4.0 * pixelsPerBeat)));
        const int firstBar = (int)std::floor(viewStartBeat / 4.0);
        const int lastBar = (int)std::ceil((viewStartBeat + visibleBeats) / 4.0);
        g.setFont(monoFont(9.5f));
        for (int bar = firstBar; bar <= lastBar; ++bar)
        {
            const double b = bar * 4.0;
            const float x = beatToX(b);
            g.setColour(stroke());
            g.drawVerticalLine((int)std::round(x), (float)kHeaderH, (float)(kHeaderH + kRulerH));
            if (bar >= 0 && bar % barStride == 0)
            {
                g.setColour(dim());
                g.drawText("小节 " + juce::String(bar + 1), (int)x + 4, kHeaderH, 62, kRulerH, juce::Justification::centredLeft, false);
            }
        }
        if (scaleHighlight)
        {
            g.setColour(accent().withAlpha(0.85f));
            g.setFont(font(9.5f));
            const juce::String keyTxt = (project != nullptr ? project->key : juce::String("C minor")) + " 音阶高亮";
            g.drawText(keyTxt, kKeysW + 6, kHeaderH, getWidth() - kKeysW - 16, kRulerH, juce::Justification::centredRight, false);
        }
        g.restoreState();
        g.setColour(dim2());
        g.setFont(font(9.5f));
        g.drawText("音高", 0, kHeaderH, kKeysW - 8, kRulerH, juce::Justification::centredRight, false);
    }

    void ClipEditor::drawAudio(juce::Graphics& g, Clip& c)
    {
        const auto r = audioWaveArea();
        const auto trackCol = (project != nullptr && trackIndex >= 0 && trackIndex < (int)project->tracks.size())
            ? colourFromHex(project->tracks[(size_t)trackIndex].color) : accent();

        // 标尺背景
        g.setColour(panel().darker(0.15f));
        g.fillRect(12, kHeaderH, getWidth() - 24, kRulerH);
        g.setColour(stroke());
        g.drawHorizontalLine(kHeaderH + kRulerH - 1, 0.0f, (float)getWidth());

        // 波形区
        g.setColour(bg().darker(0.10f));
        g.fillRect(r);
        g.setColour(stroke());
        g.drawRect(r, 1);

        if (!waveLoaded || audioDurationSec <= 0.0 || waveMin.empty())
        {
            g.setColour(dim());
            g.setFont(font(12.5f));
            g.drawFittedText("无法读取音频素材波形（文件可能已被移动或格式不支持）", r.reduced(20), juce::Justification::centred, 2);
            return;
        }

        const bool warpOn = warpActive(c);
        const double spb = project != nullptr ? 60.0 / juce::jmax(20.0, project->bpm) : 0.5;
        double clipStart = 0.0, clipEnd = 0.0, clipDur = 0.0;
        if (warpOn)
        {
            clipStart = 0.0;
            clipEnd = clipDur = clipOutputDuration(c);
        }
        else
        {
            clipStart = juce::jlimit(0.0, audioDurationSec, c.offsetSec);
            clipEnd = juce::jlimit(clipStart, audioDurationSec, c.offsetSec + c.durationSec);
            clipDur = juce::jmax(0.001, clipEnd - clipStart);
        }
        const double visibleSec = audioVisibleSec();
        const int buckets = (int)waveMin.size();

        // 片段区域底色
        const float x0 = (float)audioSecToX(clipStart);
        const float x1 = (float)audioSecToX(clipEnd);
        g.saveState();
        g.reduceClipRegion(r);

        // 标尺刻度
        {
            static const double steps[] = { 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0 };
            double step = 60.0;
            for (double s : steps) if (s * pixelsPerSec >= 62.0) { step = s; break; }
            const double t0 = std::floor(viewStartSec / step) * step;
            g.setFont(monoFont(9.5f));
            for (double t = t0; t <= viewStartSec + visibleSec + step; t += step)
            {
                if (t < -1e-6) continue;
                const float tx = (float)audioSecToX(t);
                g.setColour(stroke().withAlpha(0.8f));
                g.drawVerticalLine((int)std::round(tx), (float)kHeaderH, (float)(kHeaderH + kRulerH));
                g.setColour(dim());
                g.drawText(fmtTime(t), (int)tx + 4, kHeaderH, 58, kRulerH, juce::Justification::centredLeft, false);
            }
        }

        // 片段外压暗
        g.setColour(juce::Colours::black.withAlpha(0.34f));
        if (x0 > r.getX()) g.fillRect(juce::Rectangle<float>((float)r.getX(), (float)r.getY(), juce::jmax(0.0f, x0 - (float)r.getX()), (float)r.getHeight()));
        if (x1 < r.getRight()) g.fillRect(juce::Rectangle<float>(juce::jmax(x0, (float)r.getX()), (float)r.getY(), juce::jmax(0.0f, (float)r.getRight() - juce::jmax(x0, (float)r.getX())), (float)r.getHeight()));
        if (x1 > r.getX() && x0 < r.getRight())
        {
            const float a = juce::jmax(x0, (float)r.getX());
            const float b = juce::jmin(x1, (float)r.getRight());
            g.setColour(trackCol.withAlpha(0.07f));
            g.fillRect(juce::Rectangle<float>(a, (float)r.getY(), juce::jmax(0.0f, b - a), (float)r.getHeight()));
        }

        // 波形（传统模式按素材时间轴；Warp 模式按拉伸后的输出时间轴并映射源素材）
        const float centerY = (float)r.getY() + (float)r.getHeight() * 0.5f;
        const float amp = (float)r.getHeight() * 0.5f - 5.0f;
        g.setColour(stroke().withAlpha(0.55f));
        g.drawHorizontalLine((int)centerY, (float)r.getX(), (float)r.getRight());
        for (int px = r.getX(); px < r.getRight(); ++px)
        {
            const double sec = viewStartSec + (double)(px - r.getX()) / pixelsPerSec;
            double src = sec;
            bool inside = false;
            if (warpOn)
            {
                inside = sec >= 0.0 && sec <= clipDur;
                if (!inside) continue;
                const double forwardSec = c.reversed ? (clipDur - sec) : sec;
                const double beat = c.warpContentStartBeats + forwardSec / spb;
                src = warpSecAtBeat(c.warpMarkers, beat);
            }
            else
            {
                if (sec < 0.0 || sec > audioDurationSec) continue;
                inside = sec >= clipStart && sec <= clipEnd;
                if (inside && c.reversed) src = clipStart + clipEnd - sec;
            }
            if (src < 0.0 || src > audioDurationSec) continue;
            const int b = juce::jlimit(0, buckets - 1, (int)(src / audioDurationSec * buckets));
            const float mn = waveMin[(size_t)b], mx = waveMax[(size_t)b];
            const float yTop = centerY - juce::jlimit(-1.0f, 1.0f, mx) * amp;
            const float yBot = centerY - juce::jlimit(-1.0f, 1.0f, mn) * amp;
            if (inside) g.setColour(trackCol.brighter(0.12f).withAlpha(0.92f));
            else g.setColour(trackCol.withAlpha(0.26f));
            g.drawVerticalLine(px, juce::jmin(yTop, yBot), juce::jmax(yTop, yBot) + (mx - mn < 0.005f ? 1.0f : 0.0f));
        }

        // 选区（传统音频编辑模式）
        if (!warpOn && audioSelActive && std::abs(audioSelEndSec - audioSelStartSec) > 0.005)
        {
            const double sa = juce::jlimit(0.0, audioDurationSec, juce::jmin(audioSelStartSec, audioSelEndSec));
            const double sb = juce::jlimit(0.0, audioDurationSec, juce::jmax(audioSelStartSec, audioSelEndSec));
            const float sx0 = (float)audioSecToX(sa), sx1 = (float)audioSecToX(sb);
            g.setColour(accent().withAlpha(0.18f));
            g.fillRect(juce::Rectangle<float>(sx0, (float)r.getY(), juce::jmax(1.0f, sx1 - sx0), (float)r.getHeight()));
            g.setColour(accent());
            g.drawVerticalLine((int)std::round(sx0), (float)r.getY(), (float)r.getBottom());
            g.drawVerticalLine((int)std::round(sx1), (float)r.getY(), (float)r.getBottom());
            g.setFont(monoFont(9.5f));
            g.drawText("选区 " + juce::String(sb - sa, 2) + "s", (int)sx0 + 4, r.getY() + 4, 110, 16, juce::Justification::centredLeft, false);
        }

        // 淡入 / 淡出曲线
        const float fadeInW = (float)(juce::jmin(c.fadeInSec, clipDur) * pixelsPerSec);
        const float fadeOutW = (float)(juce::jmin(c.fadeOutSec, clipDur) * pixelsPerSec);
        if (fadeInW > 1.0f)
        {
            g.setColour(amber().withAlpha(0.13f));
            juce::Path p;
            p.startNewSubPath(x0, (float)r.getBottom());
            p.lineTo(x0 + fadeInW, (float)r.getY());
            p.lineTo(x0 + fadeInW, (float)r.getBottom());
            p.closeSubPath();
            g.fillPath(p);
            g.setColour(amber().withAlpha(0.9f));
            g.drawLine(x0, (float)r.getBottom(), x0 + fadeInW, (float)r.getY(), 1.4f);
        }
        if (fadeOutW > 1.0f)
        {
            g.setColour(amber().withAlpha(0.13f));
            juce::Path p;
            p.startNewSubPath(x1, (float)r.getBottom());
            p.lineTo(x1 - fadeOutW, (float)r.getY());
            p.lineTo(x1 - fadeOutW, (float)r.getBottom());
            p.closeSubPath();
            g.fillPath(p);
            g.setColour(amber().withAlpha(0.9f));
            g.drawLine(x1 - fadeOutW, (float)r.getY(), x1, (float)r.getBottom(), 1.4f);
        }

        // 片段起止手柄
        auto drawHandle = [&](float hx, const juce::String& label, bool left)
        {
            g.setColour(accent());
            g.drawVerticalLine((int)std::round(hx), (float)r.getY(), (float)r.getBottom());
            const auto handle = juce::Rectangle<float>(hx - 4.0f, (float)r.getY(), 8.0f, (float)r.getHeight());
            g.setColour(accent().withAlpha(0.20f));
            g.fillRect(handle);
            g.setColour(accent());
            g.drawRect(handle, 0.8f);
            g.setColour(text());
            g.setFont(monoFont(9.0f));
            const int tw = 92;
            const int tx = left ? (int)hx + 6 : (int)hx - tw - 6;
            g.drawText(label, tx, kHeaderH + 3, tw, kRulerH - 4, left ? juce::Justification::centredLeft : juce::Justification::centredRight, false);
        };
        if (!warpOn && x0 >= r.getX() - 1 && x0 <= r.getRight() + 1)
            drawHandle(juce::jlimit((float)r.getX(), (float)r.getRight(), x0), "起点 " + juce::String(clipStart, 2) + "s", true);
        if (!warpOn && x1 >= r.getX() - 1 && x1 <= r.getRight() + 1)
            drawHandle(juce::jlimit((float)r.getX(), (float)r.getRight(), x1), "终点 " + juce::String(clipEnd, 2) + "s", false);

        // Warp 标记层：输出时间轴上的可拖动锚点（保音高 WSOLA）
        if (warpOn)
        {
            const auto badge = juce::Rectangle<int>(r.getRight() - 232, r.getY() + 8, 224, 20);
            g.setColour(amber().withAlpha(0.18f));
            g.fillRoundedRectangle(badge.toFloat(), 4.0f);
            g.setColour(amber().withAlpha(0.85f));
            g.drawRoundedRectangle(badge.toFloat(), 4.0f, 0.9f);
            g.setFont(monoFont(9.5f));
            g.drawText("WARP · WSOLA 保音高", badge, juce::Justification::centred, false);

            for (int i = 0; i < (int)c.warpMarkers.size(); ++i)
            {
                const auto& m = c.warpMarkers[(size_t)i];
                const float mx = warpMarkerX(c, m);
                if (mx < (float)r.getX() - 10.0f || mx > (float)r.getRight() + 10.0f) continue;
                const bool active = (i == dragWarpIndex);
                const juce::Colour mc = active ? text() : amber();
                g.setColour(mc.withAlpha(active ? 0.95f : 0.65f));
                g.drawVerticalLine((int)std::round(mx), (float)r.getY(), (float)r.getBottom());
                const float flagW = 46.0f;
                const float fx = juce::jlimit((float)r.getX() + 2.0f, (float)r.getRight() - flagW - 2.0f, mx - flagW * 0.5f);
                const auto flag = juce::Rectangle<float>(fx, (float)r.getY() + 31.0f, flagW, 17.0f);
                g.setColour(active ? amber().withAlpha(0.92f) : bg().withAlpha(0.88f));
                g.fillRoundedRectangle(flag, 3.0f);
                g.setColour(mc);
                g.drawRoundedRectangle(flag, 3.0f, active ? 1.4f : 0.9f);
                g.setFont(monoFont(9.0f));
                g.setColour(active ? bg() : text());
                g.drawText(juce::String(m.beat - c.warpContentStartBeats, 2), flag, juce::Justification::centred, false);
            }
        }

        // 倒放徽标
        if (c.reversed)
        {
            const auto badge = juce::Rectangle<int>(r.getX() + 8, r.getBottom() - 26, 62, 20);
            g.setColour(amber().withAlpha(0.22f));
            g.fillRoundedRectangle(badge.toFloat(), 4.0f);
            g.setColour(amber());
            g.drawRoundedRectangle(badge.toFloat(), 4.0f, 1.0f);
            g.setFont(monoFont(10.0f));
            g.drawText("倒放中", badge, juce::Justification::centred, false);
        }

        // 播放头
        const double localSec = (playheadBeat - c.startBeats) * spb;
        if (localSec >= 0.0 && localSec <= clipDur + 0.01)
        {
            double px = warpOn ? audioSecToX(localSec)
                               : audioSecToX(c.reversed ? (clipEnd - localSec) : (clipStart + localSec));
            if (px >= r.getX() && px <= r.getRight())
            {
                g.setColour(red());
                g.drawVerticalLine((int)std::round(px), (float)r.getY(), (float)r.getBottom());
            }
        }
        g.restoreState();

        // 底部信息行
        const int infoY = getHeight() - 20;
        g.setColour(dim());
        g.setFont(font(10.5f));
        juce::String info;
        if (warpOn)
        {
            info << "Warp 保音高（WSOLA）· 输出 " << juce::String(clipDur, 2) << "s · 标记 " << (int)c.warpMarkers.size()
                 << " 个 · 源 " << juce::String(audioSampleRate / 1000.0, 1) << "kHz " << audioChannels
                 << "ch · 双击空白加标记 · 拖动标记改速 · 双击/右键标记删除 · Alt 绕过吸附";
        }
        else
        {
            info << "全素材 " << juce::String(audioDurationSec, 2) << "s · 片段 " << juce::String(clipStart, 2) << "–"
                 << juce::String(clipEnd, 2) << "s（" << juce::String(clipDur, 2) << "s） · 增益 "
                 << (c.gain > 1e-4 ? juce::String(20.0 * std::log10(c.gain), 1) : juce::String("-120")) << " dB · 淡入 "
                 << juce::String(c.fadeInSec, 2) << "s / 淡出 " << juce::String(c.fadeOutSec, 2) << "s · 源 "
                 << juce::String(audioSampleRate / 1000.0, 1) << " kHz " << audioChannels << "ch";
            if (audioFilePeak > 1e-5) info << " · 素材峰值 " << juce::String(gainToDb(audioFilePeak), 1) << " dBFS";
            info << " · 「Warp」可开启保音高时间拉伸";
        }
        g.drawText(info, 14, infoY, getWidth() - 28, 18, juce::Justification::centredLeft, true);
    }

    void ClipEditor::paint(juce::Graphics& g)
    {
        g.fillAll(panel());
        g.setColour(panel2());
        g.fillRect(0, 0, getWidth(), kHeaderH);
        g.setColour(stroke());
        g.drawHorizontalLine(0, 0.0f, (float)getWidth());
        g.drawHorizontalLine(kHeaderH - 1, 0.0f, (float)getWidth());
        g.drawVerticalLine(getWidth() - 1, 0.0f, (float)getHeight());

        auto* c = getClip();
        if (c == nullptr)
        {
            drawEmpty(g, "在编曲视图点选一个音频 / MIDI 片段，即可在这里进入 Clip 编辑：\nMIDI 可多选拖动、画力度、量化/人性化/移调/音阶高亮；音频可裁剪、淡入淡出、增益、倒放、规范化");
            return;
        }
        if (c->kind == "midi") drawMidi(g, *c);
        else drawAudio(g, *c);
    }

    // ===================== 鼠标交互 =====================

    void ClipEditor::mouseDown(const juce::MouseEvent& e)
    {
        auto* c = getClip();
        if (c == nullptr) return;
        grabKeyboardFocus();
        dragCreatedNew = false;
        if (c->kind == "midi")
        {
            const auto grid = midiGridArea();
            const auto vel = velArea();
            if (e.x < kKeysW && e.y >= grid.getY() && e.y < grid.getBottom())
            {
                const int pitch = yToPitch(e.y);
                if (onAuditionNote) onAuditionNote(pitch, 100);
                if (onStatus) onStatus("试听 " + pitchName(pitch));
                return;
            }
            if (vel.contains(e.x, e.y))
            {
                int pick = -1;
                // 优先命中已选中的音符（方便和弦批量调力度）
                for (int idx : selectedNotes)
                {
                    if (idx < 0 || idx >= (int)c->notes.size()) continue;
                    if (std::abs(e.x - (int)beatToX(c->notes[(size_t)idx].startBeats)) <= 14) { pick = idx; break; }
                }
                if (pick < 0)
                {
                    double best = 15.0;
                    for (int i = 0; i < (int)c->notes.size(); ++i)
                    {
                        const double d = std::abs((double)e.x - (double)beatToX(c->notes[(size_t)i].startBeats));
                        if (d < best) { best = d; pick = i; }
                    }
                }
                if (pick >= 0)
                {
                    if (!isSelected(pick)) { selectedNotes.clear(); selectedNotes.push_back(pick); syncSelectionUi(); }
                    dragMode = DragMode::Velocity;
                    dragStartY = e.y;
                    dragUndoPushed = false;
                    dragChanged = false;
                    repaint();
                }
                else if (!selectedNotes.empty())
                {
                    // 点在力度轨空白：保留当前多选，拖动时整体调整力度（以第一个选中音符为锚）
                    dragMode = DragMode::Velocity;
                    dragStartY = e.y;
                    dragUndoPushed = false;
                    dragChanged = false;
                }
                return;
            }
            if (!grid.contains(e.x, e.y)) return;

            const double beat = xToBeat(e.x);
            const int pitch = yToPitch(e.y);
            const int idx = noteAt(e.x, e.y);
            const bool addSel = e.mods.isShiftDown() || e.mods.isCommandDown() || e.mods.isCtrlDown();

            if (idx >= 0)
            {
                if (addSel) { toggleSelection(idx); return; }
                if (!isSelected(idx)) { selectedNotes.clear(); selectedNotes.push_back(idx); }
                std::sort(selectedNotes.begin(), selectedNotes.end());
                dragOriginals.clear();
                for (int si : selectedNotes)
                    if (si >= 0 && si < (int)c->notes.size()) dragOriginals.push_back({ si, c->notes[(size_t)si] });
                const auto r = noteRect(c->notes[(size_t)idx]);
                const bool nearRight = (r.getWidth() > 12.0f && (float)e.x >= r.getRight() - 7.0f);
                dragMode = nearRight ? DragMode::ResizeNote : DragMode::MoveNotes;
                resizeAnchor = nearRight ? idx : -1;
                dragStartBeat = beat;
                dragStartY = e.y;
                dragStartPitch = pitch;
                dragChanged = false;
                dragUndoPushed = false;
                syncSelectionUi();
                repaint();
                return;
            }

            if (selectTool)
            {
                dragMode = DragMode::Marquee;
                marqueeStart = marqueeEnd = { juce::jlimit(grid.getX(), grid.getRight(), e.x), juce::jlimit(grid.getY(), grid.getBottom(), e.y) };
                marqueeAdd = addSel;
                marqueeBaseSelection = addSel ? selectedNotes : std::vector<int>{};
                if (!addSel) selectedNotes.clear();
                syncSelectionUi();
                repaint();
                return;
            }

            // 绘制模式：空白处点击新建音符
            double nb = snapValue() > 0.0 ? snapBeat(beat) : beat;
            nb = juce::jlimit(0.0, juce::jmax(0.0, clipLen() - 0.0625), nb);
            double dur = snapValue() > 0.0 ? juce::jmax(0.25, snapValue()) : 0.5;
            dur = juce::jmin(dur, juce::jmax(0.0625, clipLen() - nb));
            pushUndo();
            MidiNote n;
            n.pitch = juce::jlimit(0, 127, pitch);
            n.startBeats = nb;
            n.durationBeats = dur;
            n.velocity = juce::jlimit(1, 127, (int)velSlider.getValue());
            c->notes.push_back(n);
            const int newIdx = (int)c->notes.size() - 1;
            selectedNotes = { newIdx };
            dragOriginals = { { newIdx, n } };
            dragMode = DragMode::MoveNotes;
            dragStartBeat = beat;
            dragStartY = e.y;
            dragStartPitch = pitch;
            dragChanged = true;
            dragCreatedNew = true;
            dragUndoPushed = true;
            velSlider.setValue(n.velocity, juce::dontSendNotification);
            if (onAuditionNote) onAuditionNote(n.pitch, n.velocity);
            if (onStatus) onStatus("已添加音符 " + pitchName(n.pitch));
            syncSelectionUi();
            repaint();
            return;
        }

        // 音频片段
        const auto r = audioWaveArea();
        if (!r.contains(e.x, e.y) || !waveLoaded) return;
        const double sec = xToAudioSec(e.x);
        if (warpActive(*c))
        {
            const int hit = warpMarkerAt(*c, e.x);
            if (e.mods.isPopupMenu())
            {
                showWarpMenu(e.getScreenX(), e.getScreenY(), sec);
                return;
            }
            if (hit >= 0)
            {
                dragMode = DragMode::WarpMarker;
                dragWarpIndex = hit;
                dragWarpOrigBeat = c->warpMarkers[(size_t)hit].beat;
                dragStartSec = sec;
                dragUndoPushed = false;
                dragChanged = false;
                repaint();
                return;
            }
            // Warp 模式：空白处单击不启动选区/裁剪（双击空白添加标记）
            return;
        }
        const double startX = audioSecToX(c->offsetSec);
        const double endX = audioSecToX(c->offsetSec + c->durationSec);
        if (std::abs((double)e.x - startX) <= 7.0)
        {
            dragMode = DragMode::AudioTrimStart;
            dragOrigOffset = c->offsetSec;
            dragOrigDur = c->durationSec;
            dragUndoPushed = false;
            dragChanged = false;
            dragStartSec = sec;
            return;
        }
        if (std::abs((double)e.x - endX) <= 7.0)
        {
            dragMode = DragMode::AudioTrimEnd;
            dragOrigOffset = c->offsetSec;
            dragOrigDur = c->durationSec;
            dragUndoPushed = false;
            dragChanged = false;
            dragStartSec = sec;
            return;
        }
        dragMode = DragMode::AudioSelect;
        dragStartSec = juce::jlimit(0.0, audioDurationSec, sec);
        audioSelStartSec = dragStartSec;
        audioSelEndSec = dragStartSec;
        audioSelActive = false;
        repaint();
    }

    void ClipEditor::mouseDrag(const juce::MouseEvent& e)
    {
        auto* c = getClip();
        if (c == nullptr || dragMode == DragMode::None) return;

        if (c->kind == "midi")
        {
            if (dragMode == DragMode::MoveNotes)
            {
                const double rawDelta = xToBeat(e.x) - dragStartBeat;
                const double deltaBeat = snapValue() > 0.0 ? std::round(rawDelta / snapValue()) * snapValue() : rawDelta;
                const int deltaPitch = yToPitch(e.y) - dragStartPitch;
                bool wouldChange = false;
                struct Upd { int idx; double start; int pitch; };
                std::vector<Upd> upd;
                for (auto& snap : dragOriginals)
                {
                    double ns = snap.note.startBeats + deltaBeat;
                    ns = juce::jlimit(0.0, juce::jmax(0.0, clipLen() - 0.0625), ns);
                    const int np = juce::jlimit(0, 127, snap.note.pitch + deltaPitch);
                    if (snap.index >= 0 && snap.index < (int)c->notes.size() && (std::abs(ns - c->notes[(size_t)snap.index].startBeats) > 1e-9 || np != c->notes[(size_t)snap.index].pitch))
                        wouldChange = true;
                    upd.push_back({ snap.index, ns, np });
                }
                if (!wouldChange) return;
                if (!dragUndoPushed) { pushUndo(); dragUndoPushed = true; }
                for (auto& u : upd)
                    if (u.idx >= 0 && u.idx < (int)c->notes.size())
                    {
                        c->notes[(size_t)u.idx].startBeats = u.start;
                        c->notes[(size_t)u.idx].pitch = u.pitch;
                    }
                dragChanged = true;
                updateTitleLabel();
                repaint();
            }
            else if (dragMode == DragMode::ResizeNote)
            {
                const NoteSnap* anchor = nullptr;
                for (auto& snap : dragOriginals) if (snap.index == resizeAnchor) anchor = &snap;
                if (anchor == nullptr && !dragOriginals.empty()) anchor = &dragOriginals.front();
                if (anchor == nullptr) return;
                const double cur = xToBeat(e.x);
                const double newEnd = snapValue() > 0.0 ? snapBeat(cur) : cur;
                const double deltaDur = newEnd - (anchor->note.startBeats + anchor->note.durationBeats);
                const double minDur = snapValue() > 0.0 ? juce::jmin(snapValue(), 0.125) : 0.0625;
                struct Upd { int idx; double dur; };
                std::vector<Upd> upd;
                bool wouldChange = false;
                for (auto& snap : dragOriginals)
                {
                    if (snap.index < 0 || snap.index >= (int)c->notes.size()) continue;
                    const double maxDur = juce::jmax(0.0625, clipLen() - snap.note.startBeats);
                    const double nd = juce::jlimit(minDur, maxDur, snap.note.durationBeats + deltaDur);
                    if (std::abs(nd - c->notes[(size_t)snap.index].durationBeats) > 1e-9) wouldChange = true;
                    upd.push_back({ snap.index, nd });
                }
                if (!wouldChange) return;
                if (!dragUndoPushed) { pushUndo(); dragUndoPushed = true; }
                for (auto& u : upd) c->notes[(size_t)u.idx].durationBeats = u.dur;
                dragChanged = true;
                updateTitleLabel();
                repaint();
            }
            else if (dragMode == DragMode::Marquee)
            {
                const auto grid = midiGridArea();
                marqueeEnd = { juce::jlimit(grid.getX(), grid.getRight(), e.x), juce::jlimit(grid.getY(), grid.getBottom(), e.y) };
                repaint();
            }
            else if (dragMode == DragMode::Velocity)
            {
                const auto vel = velArea();
                const int top = vel.getY() + 6, bottom = vel.getBottom() - 6;
                const int v = juce::jlimit(1, 127, (int)std::round(127.0 * (double)(bottom - e.y) / (double)juce::jmax(1, bottom - top)));
                std::vector<int> targets = selectedNotes;
                if (targets.empty()) return;
                bool wouldChange = false;
                for (int idx : targets)
                    if (idx >= 0 && idx < (int)c->notes.size() && c->notes[(size_t)idx].velocity != v) { wouldChange = true; break; }
                if (!wouldChange) return;
                if (!dragUndoPushed) { pushUndo(); dragUndoPushed = true; }
                for (int idx : targets)
                    if (idx >= 0 && idx < (int)c->notes.size()) c->notes[(size_t)idx].velocity = v;
                velSlider.setValue(v, juce::dontSendNotification);
                dragChanged = true;
                updateTitleLabel();
                repaint();
            }
            return;
        }

        // 音频拖拽
        if (dragMode == DragMode::WarpMarker)
        {
            double newBeat = 0.0;
            if (!computeWarpMarkerDragBeat(dragWarpIndex, xToAudioSec(e.x), e.mods.isAltDown(), newBeat)) return;
            if (!dragUndoPushed) { pushUndo(); dragUndoPushed = true; }
            c->warpMarkers[(size_t)dragWarpIndex].beat = newBeat;
            dragChanged = true;
            updateTitleLabel();
            repaint();
            return;
        }
        if (dragMode == DragMode::AudioTrimStart || dragMode == DragMode::AudioTrimEnd)
        {
            const double sec = juce::jlimit(0.0, juce::jmax(0.05, audioDurationSec), xToAudioSec(e.x));
            const double minDur = 0.05;
            double newOffset = dragOrigOffset, newDur = dragOrigDur;
            if (dragMode == DragMode::AudioTrimStart)
            {
                const double end = dragOrigOffset + dragOrigDur;
                newOffset = juce::jlimit(0.0, juce::jmax(0.0, end - minDur), sec);
                newDur = end - newOffset;
            }
            else
            {
                const double ne = juce::jlimit(dragOrigOffset + minDur, juce::jmax(dragOrigOffset + minDur, audioDurationSec), sec);
                newDur = ne - dragOrigOffset;
            }
            if (std::abs(newOffset - c->offsetSec) < 1e-5 && std::abs(newDur - c->durationSec) < 1e-5) return;
            if (!dragUndoPushed) { pushUndo(); dragUndoPushed = true; }
            c->offsetSec = newOffset;
            c->durationSec = juce::jmax(minDur, newDur);
            {
                const double spb = project != nullptr ? 60.0 / juce::jmax(20.0, project->bpm) : 0.5;
                c->lengthBeats = juce::jmax(0.25, c->durationSec / spb);
            }
            dragChanged = true;
            syncAudioSliders();
            updateTitleLabel();
            repaint();
        }
        else if (dragMode == DragMode::AudioSelect)
        {
            const double sec = juce::jlimit(0.0, audioDurationSec, xToAudioSec(e.x));
            audioSelStartSec = dragStartSec;
            audioSelEndSec = sec;
            audioSelActive = std::abs(audioSelEndSec - audioSelStartSec) > 0.01;
            updateTitleLabel();
            updateControlState();
            repaint();
        }
    }

    void ClipEditor::mouseUp(const juce::MouseEvent&)
    {
        auto* c = getClip();
        if (c == nullptr) { dragMode = DragMode::None; return; }
        const auto mode = dragMode;
        dragMode = DragMode::None;

        if (c->kind == "midi")
        {
            if (mode == DragMode::Marquee)
            {
                const auto grid = midiGridArea();
                const auto mr = juce::Rectangle<int>(marqueeStart, marqueeEnd).getIntersection(grid);
                if (mr.getWidth() >= 3 || mr.getHeight() >= 3)
                {
                    std::vector<int> out = marqueeAdd ? marqueeBaseSelection : std::vector<int>{};
                    for (int i = 0; i < (int)c->notes.size(); ++i)
                        if (noteRect(c->notes[(size_t)i]).intersects(mr.toFloat()))
                            out.push_back(i);
                    std::sort(out.begin(), out.end());
                    out.erase(std::unique(out.begin(), out.end()), out.end());
                    selectedNotes = out;
                }
                syncSelectionUi();
                repaint();
                return;
            }
            if (dragChanged && mode != DragMode::None)
            {
                juce::String msg = "已编辑音符";
                if (dragCreatedNew) msg = "已添加音符（拖动可移动，点右缘拖动可调时值）";
                else if (mode == DragMode::MoveNotes) msg = "已移动 " + juce::String((int)selectedNotes.size()) + " 个音符";
                else if (mode == DragMode::ResizeNote) msg = "已调整 " + juce::String((int)selectedNotes.size()) + " 个音符时值";
                else if (mode == DragMode::Velocity) msg = "已调整力度为 " + juce::String((int)velSlider.getValue());
                finishEdit(msg);
                return;
            }
            if (mode != DragMode::None) syncSelectionUi();
            return;
        }

        // 音频
        if (mode == DragMode::WarpMarker)
        {
            const int movedIdx = dragWarpIndex;
            dragWarpIndex = -1;
            if (dragChanged && movedIdx >= 0 && movedIdx < (int)c->warpMarkers.size())
            {
                const double spb = project != nullptr ? 60.0 / juce::jmax(20.0, project->bpm) : 0.5;
                const double relBeat = c->warpMarkers[(size_t)movedIdx].beat - c->warpContentStartBeats;
                finishEdit("Warp 标记已移动到 " + juce::String(relBeat, 2) + " 拍（" + juce::String(relBeat * spb, 2)
                           + "s）· 保音高 WSOLA 引擎已重建");
            }
            else repaint();
            return;
        }
        if ((mode == DragMode::AudioTrimStart || mode == DragMode::AudioTrimEnd) && dragChanged)
        {
            finishEdit(mode == DragMode::AudioTrimStart
                ? "片段起点：" + juce::String(c->offsetSec, 2) + "s，时长 " + juce::String(c->durationSec, 2) + "s"
                : "片段终点：" + juce::String(c->offsetSec + c->durationSec, 2) + "s，时长 " + juce::String(c->durationSec, 2) + "s");
            return;
        }
        if (mode == DragMode::AudioSelect)
        {
            const double a = juce::jmin(audioSelStartSec, audioSelEndSec);
            const double b = juce::jmax(audioSelStartSec, audioSelEndSec);
            audioSelStartSec = a; audioSelEndSec = b;
            audioSelActive = (b - a) >= 0.03;
            if (!audioSelActive) { audioSelStartSec = audioSelEndSec = 0.0; }
            updateTitleLabel();
            updateControlState();
            repaint();
            if (onStatus) onStatus(audioSelActive ? "已选择 " + juce::String(a, 2) + "s → " + juce::String(b, 2) + "s（" + juce::String(b - a, 2) + "s）" : "已清除选区");
        }
    }

    void ClipEditor::mouseDoubleClick(const juce::MouseEvent& e)
    {
        auto* c = getClip();
        if (c == nullptr) return;
        if (c->kind == "midi")
        {
            if (e.x < kKeysW || !midiGridArea().contains(e.x, e.y)) return;
            const int idx = noteAt(e.x, e.y);
            if (idx >= 0)
            {
                pushUndo();
                c->notes.erase(c->notes.begin() + idx);
                selectedNotes.clear();
                finishEdit("已删除音符");
            }
        }
        else
        {
            if (audioWaveArea().contains(e.x, e.y))
            {
                if (warpActive(*c))
                {
                    const int hit = warpMarkerAt(*c, e.x);
                    if (hit >= 0)
                    {
                        deleteWarpMarker(hit);
                        return;
                    }
                    const double sec = xToAudioSec(e.x);
                    if (sec < 0.0 || sec > clipOutputDuration(*c)) return;
                    const size_t oldUndo = undoStack.size();
                    pushUndo();
                    const int idx = addWarpMarkerAtOutputSec(sec);
                    if (idx >= 0)
                        finishEdit("已添加 Warp 标记 · 共 " + juce::String((int)c->warpMarkers.size()) + " 个（保音高 WSOLA）");
                    else
                        while (undoStack.size() > oldUndo) undoStack.pop_back();
                    return;
                }
                audioSelActive = false; audioSelStartSec = audioSelEndSec = 0.0;
                updateTitleLabel(); updateControlState(); repaint();
            }
        }
    }

    void ClipEditor::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
    {
        auto* c = getClip();
        if (c == nullptr) return;
        const bool ctrl = e.mods.isCommandDown() || e.mods.isCtrlDown();
        if (c->kind == "midi")
        {
            const auto grid = midiGridArea();
            if (ctrl)
            {
                const int ax = juce::jlimit(grid.getX(), grid.getRight(), e.x);
                zoomMidiBy(wheel.deltaY > 0.0f ? 1.22 : 1.0 / 1.22, xToBeat(ax), ax);
            }
            else if (e.mods.isShiftDown())
            {
                viewStartBeat -= (double)wheel.deltaY * (double)grid.getWidth() / juce::jmax(1.0, pixelsPerBeat) * 0.18;
                clampMidiView();
                repaint();
            }
            else
            {
                const int step = wheel.deltaY > 0.0f ? 2 : -2;
                lowPitch = juce::jlimit(0, juce::jmax(0, 127 - midiRows()), lowPitch + step);
                repaint();
            }
            return;
        }
        // 音频
        if (ctrl)
        {
            const auto r = audioWaveArea();
            const double ax = xToAudioSec(juce::jlimit(r.getX(), r.getRight(), e.x));
            zoomAudioBy(wheel.deltaY > 0.0f ? 1.22 : 1.0 / 1.22, ax);
        }
        else
        {
            viewStartSec -= (double)wheel.deltaY * audioVisibleSec() * 0.20;
            clampAudioView();
            repaint();
        }
    }

    bool ClipEditor::keyPressed(const juce::KeyPress& key)
    {
        auto* c = getClip();
        if (c == nullptr) return false;
        const auto mods = key.getModifiers();
        const bool cmd = mods.isCommandDown() || mods.isCtrlDown();
        const juce::juce_wchar kc = juce::CharacterFunctions::toLowerCase((juce::juce_wchar)(key.getKeyCode() & 0xffff));
        const juce::juce_wchar ch = (kc >= 'a' && kc <= 'z') ? kc : juce::CharacterFunctions::toLowerCase(key.getTextCharacter());

        if (cmd && ch == 'z')
        {
            if (mods.isShiftDown()) redo(); else undo();
            return true;
        }
        if (cmd && ch == 'y') { redo(); return true; }

        if (c->kind == "midi")
        {
            if (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey) { deleteSelected(); return true; }
            if (cmd && ch == 'c') { copySelected(); return true; }
            if (cmd && ch == 'v') { pasteNotes(); return true; }
            if (cmd && ch == 'd') { duplicateSelected(); return true; }
            if (cmd && ch == 'a') { selectAll(); if (onStatus) onStatus("已全选 " + juce::String((int)c->notes.size()) + " 个音符"); return true; }
            if (key == juce::KeyPress::leftKey || key == juce::KeyPress::rightKey)
            {
                const double step = snapValue() > 0.0 ? snapValue() : 0.25;
                nudgeSelected(key == juce::KeyPress::rightKey ? step : -step, 0);
                return true;
            }
            if (key == juce::KeyPress::upKey || key == juce::KeyPress::downKey)
            {
                const int semis = (mods.isShiftDown() ? 12 : 1) * (key == juce::KeyPress::upKey ? 1 : -1);
                nudgeSelected(0.0, semis);
                return true;
            }
            if (key == juce::KeyPress::escapeKey) { clearSelection(); return true; }
        }
        return false;
    }
}