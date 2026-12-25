#include "ArrangementView.h"

namespace sl::ui
{
    namespace
    {
        juce::Rectangle<int> muteRect(const juce::Rectangle<int>& header) { return { header.getX() + 14, header.getY() + 48, 28, 19 }; }
        juce::Rectangle<int> soloRect(const juce::Rectangle<int>& header) { return { header.getX() + 46, header.getY() + 48, 28, 19 }; }
        juce::Rectangle<int> aiRect(const juce::Rectangle<int>& header)  { return { header.getX() + 78, header.getY() + 48, 46, 19 }; }
        juce::Rectangle<int> armRect(const juce::Rectangle<int>& header) { return { header.getRight() - 78, header.getY() + 27, 72, 17 }; }
    }

    ArrangementView::ArrangementView(ProjectStore& s) : store(s)
    {
        formatManager.registerBasicFormats();
        setWantsKeyboardFocus(true);
        setOpaque(true);

        auto styleSmall = [this](juce::TextButton& b)
        {
            b.setColour(juce::TextButton::buttonColourId, panel3());
            b.setColour(juce::TextButton::buttonOnColourId, accent());
            b.setColour(juce::TextButton::textColourOffId, text());
            addAndMakeVisible(b);
        };
        styleSmall(addMidiClipBtn);
        styleSmall(addAudioTrackBtn);
        styleSmall(addMidiTrackBtn);
        styleSmall(zoomOutBtn);
        styleSmall(zoomInBtn);
        styleSmall(followBtn);

        addMidiClipBtn.onClick = [this] { addMidiClip(); };
        addAudioTrackBtn.onClick = [this] { addTrack("audio"); };
        addMidiTrackBtn.onClick = [this] { addTrack("midi"); };
        zoomOutBtn.onClick = [this] { zoomBy(0.8); };
        zoomInBtn.onClick = [this] { zoomBy(1.25); };
        followBtn.setClickingTogglesState(true);
        followBtn.setToggleState(true, juce::dontSendNotification);
        followBtn.onClick = [this] { setAutoFollow(followBtn.getToggleState()); onStatus(followBtn.getToggleState() ? "平滑跟随已开启" : "平滑跟随已关闭"); };

        snapCombo.addItem("吸附 1/1", 1);
        snapCombo.addItem("吸附 1/2", 2);
        snapCombo.addItem("吸附 1/4", 3);
        snapCombo.addItem("吸附 1/8", 4);
        snapCombo.addItem("吸附 1/16", 5);
        snapCombo.setSelectedId(3, juce::dontSendNotification);
        snapCombo.onChange = [this]
        {
            const double snaps[] = { 1.0, 0.5, 0.25, 0.125, 0.0625 };
            snapBeats = snaps[juce::jlimit(0, 4, snapCombo.getSelectedId() - 1)];
        };
        addAndMakeVisible(snapCombo);

        zoomCombo.addItem("缩放 50%", 1);
        zoomCombo.addItem("缩放 75%", 2);
        zoomCombo.addItem("缩放 100%", 3);
        zoomCombo.addItem("缩放 150%", 4);
        zoomCombo.addItem("缩放 200%", 5);
        zoomCombo.addItem("缩放 300%", 6);
        zoomCombo.setSelectedId(3, juce::dontSendNotification);
        zoomCombo.onChange = [this]
        {
            const double ratios[] = { 0.5, 0.75, 1.0, 1.5, 2.0, 3.0 };
            const int id = juce::jlimit(0, 5, zoomCombo.getSelectedId() - 1);
            setZoom(38.0 * ratios[id]);
        };
        addAndMakeVisible(zoomCombo);
    }

    void ArrangementView::resized()
    {
        addMidiClipBtn.setBounds(8, 5, 96, 26);
        addAudioTrackBtn.setBounds(110, 5, 76, 26);
        addMidiTrackBtn.setBounds(192, 5, 76, 26);
        zoomOutBtn.setBounds(282, 5, 26, 26);
        zoomCombo.setBounds(312, 5, 92, 26);
        zoomInBtn.setBounds(408, 5, 26, 26);
        followBtn.setBounds(444, 5, 88, 26);
        snapCombo.setBounds(getWidth() - 124, 5, 116, 26);
        clampScroll();
    }

    void ArrangementView::setProject(Project* p)
    {
        project = p;
        refreshPeaks();
        if (project == nullptr)
        {
            selectedTrack = -1;
            selectedClipTrack = -1;
            selectedClipId.clear();
        }
        else
        {
            if (selectedTrack < 0 || selectedTrack >= (int)project->tracks.size())
                selectedTrack = project->tracks.empty() ? -1 : 0;
            if (!findClip(selectedClipTrack, selectedClipId))
            {
                selectedClipTrack = -1;
                selectedClipId.clear();
            }
        }
        clampScroll();
        repaint();
    }

    void ArrangementView::refreshPeaks()
    {
        if (project == nullptr) return;
        for (auto& kv : project->assets)
        {
            const auto& id = kv.first;
            if (peaks.find(id) != peaks.end()) continue;
            auto file = store.getAssetFile(id);
            if (!file.existsAsFile()) continue;
            std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
            if (reader == nullptr || reader->lengthInSamples <= 0) continue;
            const juce::int64 len = reader->lengthInSamples;
            const int numPts = 1400;
            std::vector<float> pk((size_t)numPts, 0.0f);
            const int step = (int)juce::jmax<juce::int64>(1, len / numPts);
            const int block = juce::jmin(1024, (int)reader->lengthInSamples);
            juce::AudioBuffer<float> buf((int)reader->numChannels, block);
            for (int i = 0; i < numPts; ++i)
            {
                const juce::int64 pos = (juce::int64)i * len / numPts;
                const int toRead = (int)juce::jmin<juce::int64>(block, len - pos);
                if (toRead <= 0) break;
                buf.clear();
                reader->read(&buf, 0, toRead, pos, true, true);
                float mx = 0.0f;
                for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                {
                    auto* d = buf.getReadPointer(ch);
                    for (int s = 0; s < toRead; ++s) mx = juce::jmax(mx, std::abs(d[s]));
                }
                pk[(size_t)i] = mx;
            }
            peaks[id] = std::move(pk);
        }
    }

    double ArrangementView::clipLengthBeats(const Clip& c) const
    {
        if (!project) return c.lengthBeats;
        return juce::jmax(0.25, c.endBeats(project->bpm) - c.startBeats);
    }

    double ArrangementView::totalBeats() const
    {
        double end = 64.0;
        if (project)
        {
            for (auto& t : project->tracks)
                for (auto& c : t.clips)
                    end = juce::jmax(end, c.startBeats + clipLengthBeats(c) + 4.0);
            if (project->loopEnabled) end = juce::jmax(end, project->loopEndBeats + 4.0);
        }
        return end;
    }

    double ArrangementView::visibleBeats() const
    {
        return juce::jmax(1.0, (double)(getWidth() - kHeaderW - 4) / pixelsPerBeat);
    }

    void ArrangementView::clampScroll()
    {
        const double maxStart = juce::jmax(0.0, totalBeats() - visibleBeats());
        viewStartBeats = juce::jlimit(0.0, maxStart, viewStartBeats);
        followTarget = juce::jlimit(0.0, maxStart, followTarget);
        const int laneH = juce::jmax(1, lanesArea().getHeight());
        const int count = project ? (int)project->tracks.size() : 0;
        const double maxY = juce::jmax(0.0, (double)count * kTrackH - laneH + 6.0);
        scrollY = juce::jlimit(0.0, maxY, scrollY);
    }

    juce::Rectangle<int> ArrangementView::timelineArea() const
    {
        return { kHeaderW, kToolbarH + kRulerH, getWidth() - kHeaderW - 2, getHeight() - kToolbarH - kRulerH - kScrollH };
    }
    juce::Rectangle<int> ArrangementView::lanesArea() const
    {
        return { kHeaderW, kToolbarH + kRulerH, getWidth() - kHeaderW - 2, getHeight() - kToolbarH - kRulerH - kScrollH };
    }
    juce::Rectangle<int> ArrangementView::rulerArea() const
    {
        return { kHeaderW, kToolbarH, getWidth() - kHeaderW - 2, kRulerH };
    }
    juce::Rectangle<int> ArrangementView::scrollArea() const
    {
        return { kHeaderW, getHeight() - kScrollH, getWidth() - kHeaderW - 2, kScrollH };
    }

    int ArrangementView::trackAtY(int y) const
    {
        if (!project || !lanesArea().contains(kHeaderW + 4, y)) return -1;
        const int localY = y - lanesArea().getY() + (int)scrollY;
        const int idx = localY / kTrackH;
        return (idx >= 0 && idx < (int)project->tracks.size()) ? idx : -1;
    }
    int ArrangementView::trackY(int idx) const
    {
        return kToolbarH + kRulerH - (int)scrollY + idx * kTrackH;
    }
    double ArrangementView::xToBeat(int x) const
    {
        return viewStartBeats + (double)(x - kHeaderW) / pixelsPerBeat;
    }
    float ArrangementView::beatToX(double beat) const
    {
        return (float)kHeaderW + (float)((beat - viewStartBeats) * pixelsPerBeat);
    }
    double ArrangementView::snapBeat(double b) const
    {
        if (snapBeats <= 0.0) return b;
        return std::round(b / snapBeats) * snapBeats;
    }
    Clip* ArrangementView::findClip(int trackIdx, const juce::String& clipId)
    {
        if (project == nullptr || trackIdx < 0 || trackIdx >= (int)project->tracks.size() || clipId.isEmpty()) return nullptr;
        for (auto& c : project->tracks[(size_t)trackIdx].clips)
            if (c.id == clipId) return &c;
        return nullptr;
    }
    Clip* ArrangementView::getSelectedClip() { return findClip(selectedClipTrack, selectedClipId); }
    Track* ArrangementView::getSelectedTrackPtr()
    {
        if (project == nullptr || selectedTrack < 0 || selectedTrack >= (int)project->tracks.size()) return nullptr;
        return &project->tracks[(size_t)selectedTrack];
    }

    juce::Rectangle<float> ArrangementView::clipRect(int trackIdx, const Clip& c) const
    {
        const float x = beatToX(c.startBeats);
        const float w = (float)juce::jmax(0.25, clipLengthBeats(c)) * (float)pixelsPerBeat;
        return { x, (float)trackY(trackIdx) + 4.0f, juce::jmax(8.0f, w), (float)kTrackH - 9.0f };
    }

    void ArrangementView::setPlayhead(double beats, bool isPlayingNow)
    {
        const double nb = juce::jmax(0.0, beats);
        const bool changed = std::abs(nb - playheadBeats) > 0.0005 || isPlayingNow != playingNow;
        playheadBeats = nb;
        playingNow = isPlayingNow;
        // 静止时播放头不动就不再整幅重绘编曲视图（含全部波形），否则 30Hz 空转白白吃 CPU
        if (changed) repaint();
    }

    void ArrangementView::advanceFollow()
    {
        if (!autoFollow || !playingNow || project == nullptr) return;
        const double vis = visibleBeats();
        if (playheadBeats > viewStartBeats + vis * 0.70 || playheadBeats < viewStartBeats + vis * 0.04)
        {
            const double maxStart = juce::jmax(0.0, totalBeats() - vis);
            followTarget = juce::jlimit(0.0, maxStart, playheadBeats - vis * 0.26);
        }
        const double diff = followTarget - viewStartBeats;
        if (std::abs(diff) > 0.0005)
        {
            viewStartBeats += diff * 0.11;
            clampScroll();
            repaint();
        }
    }

    void ArrangementView::setSelectedTrack(int idx, bool notify)
    {
        if (project == nullptr) { selectedTrack = -1; return; }
        selectedTrack = (idx >= 0 && idx < (int)project->tracks.size()) ? idx : (project->tracks.empty() ? -1 : 0);
        if (notify && onSelectionChanged) onSelectionChanged();
        repaint();
    }

    void ArrangementView::setSelectedClip(int trackIdx, const juce::String& clipId, bool notify)
    {
        selectedClipTrack = trackIdx;
        selectedClipId = clipId;
        if (clipId.isNotEmpty() && trackIdx >= 0)
        {
            selectedTrack = trackIdx;
            if (auto* c = getSelectedClip())
            {
                // 让选中片段进入可见区域
                const double s = c->startBeats, e = c->startBeats + clipLengthBeats(*c);
                if (s < viewStartBeats || e > viewStartBeats + visibleBeats())
                    viewStartBeats = juce::jmax(0.0, s - 1.0);
                // 让轨道行可见
                const int laneH = lanesArea().getHeight();
                const int y0 = trackIdx * kTrackH;
                if (y0 < scrollY) scrollY = y0;
                else if (y0 + kTrackH > scrollY + laneH) scrollY = y0 + kTrackH - laneH + 4;
                clampScroll();
            }
        }
        if (notify && onSelectionChanged) onSelectionChanged();
        repaint();
    }

    void ArrangementView::setAutoFollow(bool on)
    {
        autoFollow = on;
        followBtn.setToggleState(on, juce::dontSendNotification);
        if (on) followTarget = viewStartBeats;
    }

    void ArrangementView::setZoom(double newPpb, double anchorBeat)
    {
        const double centreBeat = anchorBeat >= 0 ? anchorBeat : viewStartBeats + visibleBeats() * 0.5;
        const double oldVis = visibleBeats();
        const double frac = juce::jlimit(0.0, 1.0, (centreBeat - viewStartBeats) / oldVis);
        pixelsPerBeat = juce::jlimit(8.0, 260.0, newPpb);
        const double newVis = visibleBeats();
        viewStartBeats = juce::jmax(0.0, centreBeat - frac * newVis);
        followTarget = viewStartBeats;
        clampScroll();
        repaint();
    }
    void ArrangementView::zoomBy(double factor) { setZoom(pixelsPerBeat * factor); }
    double ArrangementView::getSnapBeats() const { return snapBeats; }

    void ArrangementView::addMidiClip()
    {
        if (project == nullptr) return;
        if (selectedTrack < 0 || selectedTrack >= (int)project->tracks.size())
        {
            if (project->tracks.empty()) addTrack("midi");
            if (project->tracks.empty()) return;
            selectedTrack = 0;
        }
        auto& track = project->tracks[(size_t)selectedTrack];
        Clip c;
        c.id = newId("clip");
        c.kind = "midi";
        c.name = "MIDI 片段";
        c.startBeats = juce::jmax(0.0, snapBeat(dragMode == DragMode::Scrub ? 0.0 : 0.0));
        if (auto* sel = getSelectedClip()) c.startBeats = snapBeat(sel->startBeats + clipLengthBeats(*sel));
        if (c.startBeats < viewStartBeats) c.startBeats = snapBeat(viewStartBeats + 1.0);
        c.lengthBeats = 4.0;
        track.clips.push_back(c);
        setSelectedClip(selectedTrack, c.id);
        if (onProjectEdited) onProjectEdited();
        if (onStatus) onStatus("已在「" + track.name + "」添加 MIDI 片段");
    }

    void ArrangementView::addTrack(const juce::String& kind)
    {
        if (project == nullptr) return;
        Track t;
        t.id = newId("track");
        t.kind = kind;
        if (kind == "midi")
        {
            t.role = "lead";
            t.name = "MIDI 轨 " + juce::String(project->tracks.size() + 1);
        }
        else
        {
            t.role = "import";
            t.name = "音频轨 " + juce::String(project->tracks.size() + 1);
        }
        t.color = defaultColorForRole(t.role);
        project->tracks.push_back(t);
        selectedTrack = (int)project->tracks.size() - 1;
        selectedClipTrack = -1;
        selectedClipId.clear();
        if (onProjectEdited) onProjectEdited();
        if (onSelectionChanged) onSelectionChanged();
        if (onStatus) onStatus("已添加轨道「" + t.name + "」");
        repaint();
    }

    void ArrangementView::deleteSelectedClip()
    {
        if (project == nullptr) return;
        auto* c = getSelectedClip();
        if (c == nullptr) return;
        auto& clips = project->tracks[(size_t)selectedClipTrack].clips;
        const auto name = c->name;
        clips.erase(std::remove_if(clips.begin(), clips.end(), [this](const Clip& x) { return x.id == selectedClipId; }), clips.end());
        selectedClipTrack = -1;
        selectedClipId.clear();
        if (onSelectionChanged) onSelectionChanged();
        if (onProjectEdited) onProjectEdited();
        if (onStatus) onStatus("已删除片段「" + name + "」");
        repaint();
    }

    void ArrangementView::drawTrackHeader(juce::Graphics& g, int idx, juce::Rectangle<int> r)
    {
        if (project == nullptr) return;
        const auto& t = project->tracks[(size_t)idx];
        const bool sel = idx == selectedTrack;
        g.setColour(sel ? panel2().brighter(0.12f) : (idx % 2 == 0 ? panel() : panel().brighter(0.025f)));
        g.fillRect(r);
        g.setColour(stroke().withAlpha(0.7f));
        g.drawHorizontalLine(r.getBottom() - 1, (float)r.getX(), (float)r.getRight());

        auto col = colourFromHex(t.color);
        g.setColour(col);
        g.fillRoundedRectangle((float)r.getX() + 4.0f, (float)r.getY() + 6.0f, 4.0f, (float)r.getHeight() - 16.0f, 2.0f);

        g.setColour(text());
        g.setFont(font(13.5f, true));
        g.drawFittedText(t.name, r.getX() + 15, r.getY() + 6, r.getWidth() - 24, 20, juce::Justification::centredLeft, 1);

        g.setColour(dim());
        g.setFont(font(11.0f));
        juce::String sub = roleLabel(t.role) + " · " + (t.kind == "midi" ? "MIDI" : "音频");
        if (t.kind == "midi" && !t.instruments.empty()) sub += " · " + t.instruments.front().pluginName;
        else if (t.kind == "midi" && t.clips.size() > 0) sub += " · 内置合成器";
        g.drawFittedText(sub, r.getX() + 15, r.getY() + 25, r.getWidth() - 24, 16, juce::Justification::centredLeft, 1);

        auto drawBtn = [&](juce::Rectangle<int> br, const juce::String& label, bool active, juce::Colour activeCol)
        {
            g.setColour(active ? activeCol : panel3());
            g.fillRoundedRectangle(br.toFloat(), 4.0f);
            g.setColour(active ? bg() : dim());
            g.setFont(font(10.5f, true));
            g.drawText(label, br, juce::Justification::centred, false);
        };
        drawBtn(muteRect(r), "M", t.muted, red());
        drawBtn(soloRect(r), "S", t.solo, amber());
        drawBtn(aiRect(r), "AI锁", t.aiLocked, teal());

        // 右侧信息：AI 偏移 / 武装
        if (std::abs(t.aiTrimDb) > 0.01)
        {
            g.setColour(teal());
            g.setFont(monoFont(11.0f));
            g.drawText((t.aiTrimDb > 0 ? "+" : "") + juce::String(t.aiTrimDb, 1) + " dB", r.getX() + 130, r.getY() + 49, 82, 18, juce::Justification::centredRight, false);
        }
        if (t.armed)
        {
            g.setColour(red());
            g.fillEllipse((float)r.getRight() - 18.0f, (float)r.getY() + 10.0f, 7.0f, 7.0f);
        }
        if (t.kind == "midi")
        {
            const auto ar = armRect(r);
            g.setColour(t.armed ? red().withAlpha(0.28f) : panel3().withAlpha(0.7f));
            g.fillRoundedRectangle(ar.toFloat(), 4.0f);
            g.setColour(t.armed ? red() : dim());
            g.setFont(font(9.5f, true));
            g.drawText(t.armed ? "REC 已武装" : "MIDI IN · ARM", ar, juce::Justification::centred, false);
        }
    }

    void ArrangementView::drawRuler(juce::Graphics& g)
    {
        auto ra = rulerArea();
        g.setColour(panel());
        g.fillRect(ra);
        g.setColour(stroke().withAlpha(0.8f));
        g.drawHorizontalLine(ra.getBottom() - 1, 0.0f, (float)getWidth());
        if (project == nullptr) return;
        const double barLen = juce::jmax(0.25, project->timeSigNum * 4.0 / juce::jmax(1, project->timeSigDen));
        g.saveState();
        g.reduceClipRegion(ra);
        // 循环区间
        if (project->loopEnabled)
        {
            float x1 = beatToX(project->loopStartBeats), x2 = beatToX(project->loopEndBeats);
            g.setColour(accent().withAlpha(0.22f));
            g.fillRect(x1, (float)ra.getY(), x2 - x1, (float)ra.getHeight());
            g.setColour(accent());
            g.fillRect(x1, (float)ra.getY(), 2.0f, 4.0f);
            g.fillRect(x2 - 2.0f, (float)ra.getY(), 2.0f, 4.0f);
        }
        const double endBeat = viewStartBeats + visibleBeats() + barLen;
        const int firstBar = (int)std::floor(viewStartBeats / barLen);
        g.setFont(monoFont(10.5f));
        for (int bar = firstBar; ; ++bar)
        {
            const double b = bar * barLen;
            if (b > endBeat) break;
            const float x = beatToX(b);
            g.setColour(text().withAlpha(0.85f));
            g.drawVerticalLine((int)std::round(x), (float)ra.getY() + 2.0f, (float)ra.getBottom());
            g.setColour(dim());
            g.drawText(juce::String(bar + 1), (int)x + 4, ra.getY() + 3, 40, 16, juce::Justification::centredLeft, false);
            if (pixelsPerBeat >= 20.0)
            {
                const int sub = 4;
                for (int s = 1; s < sub; ++s)
                {
                    const float bx = beatToX(b + barLen * s / sub);
                    g.setColour(stroke().withAlpha(0.5f));
                    g.drawVerticalLine((int)std::round(bx), (float)ra.getBottom() - 5.0f, (float)ra.getBottom());
                }
            }
        }
        g.restoreState();
    }

    void ArrangementView::drawClip(juce::Graphics& g, int trackIdx, const Clip& c, juce::Rectangle<float> r, juce::Colour col)
    {
        const bool sel = (trackIdx == selectedClipTrack && c.id == selectedClipId);
        auto body = r.reduced(0.5f);
        g.setColour(col.withAlpha(sel ? 0.42f : 0.26f));
        g.fillRoundedRectangle(body, 6.0f);
        g.setColour(sel ? juce::Colours::white : col.withAlpha(0.85f));
        g.drawRoundedRectangle(body, 6.0f, sel ? 2.0f : 1.0f);

        // 顶栏
        auto head = body.withHeight(17.0f);
        g.setColour(col.withAlpha(sel ? 0.9f : 0.72f));
        g.fillRoundedRectangle(head, 5.0f);
        g.fillRect(head.getX(), head.getBottom() - 5.0f, head.getWidth(), 5.0f);
        g.setColour(juce::Colour(0xff0b0d14));
        g.setFont(font(10.5f, true));
        g.drawFittedText((c.kind == "midi" ? "MIDI · " : "AUDIO · ") + c.name, head.toNearestInt().reduced(5, 0), juce::Justification::centredLeft, 1);

        auto inner = body.withTrimmedTop(19.0f).withTrimmedLeft(4.0f).withTrimmedRight(4.0f).withTrimmedBottom(4.0f);
        if (inner.getWidth() < 4.0f || inner.getHeight() < 4.0f) return;

        if (c.kind == "audio")
        {
            auto it = peaks.find(c.assetId);
            if (it != peaks.end() && !it->second.empty())
            {
                const auto& pk = it->second;
                const auto ast = project ? project->assets.find(c.assetId) : std::map<juce::String, Asset>::const_iterator();
                const double assetDur = (project && ast != project->assets.end() && ast->second.durationSec > 0.0) ? ast->second.durationSec : juce::jmax(0.01, c.durationSec);
                const double startFrac = juce::jlimit(0.0, 1.0, c.offsetSec / juce::jmax(0.01, assetDur));
                const double endFrac = juce::jlimit(0.0, 1.0, (c.offsetSec + juce::jmax(0.01, c.durationSec)) / juce::jmax(0.01, assetDur));
                const int n = juce::jmax(4, (int)inner.getWidth());
                const float midY = inner.getCentreY();
                const float halfH = inner.getHeight() * 0.46f;
                g.setColour(col.brighter(0.55f).withAlpha(0.85f));
                for (int i = 0; i < n; ++i)
                {
                    const double f = startFrac + (endFrac - startFrac) * (double)i / (double)juce::jmax(1, n - 1);
                    const int idx = juce::jlimit(0, (int)pk.size() - 1, (int)(f * (pk.size() - 1)));
                    const float a = juce::jlimit(0.05f, 1.0f, pk[(size_t)idx] * 1.3f) * halfH;
                    g.fillRect(inner.getX() + (float)i, midY - a, 1.2f, a * 2.0f);
                }
            }
            else
            {
                g.setColour(col.withAlpha(0.5f));
                g.setFont(font(10.0f));
                g.drawText("音频素材缺失", inner, juce::Justification::centred, false);
            }
        }
        else
        {
            if (!c.notes.empty())
            {
                int lo = 127, hi = 0;
                for (auto& nn : c.notes) { lo = juce::jmin(lo, nn.pitch); hi = juce::jmax(hi, nn.pitch); }
                if (hi - lo < 12) { const int mid = (lo + hi) / 2; lo = mid - 6; hi = mid + 6; }
                const double lenB = juce::jmax(0.25, c.lengthBeats);
                const float h = inner.getHeight();
                for (auto& nn : c.notes)
                {
                    const float nx = inner.getX() + (float)(nn.startBeats / lenB) * inner.getWidth();
                    const float nw = juce::jmax(2.0f, (float)(nn.durationBeats / lenB) * inner.getWidth());
                    if (nx > inner.getRight()) continue;
                    const float ny = inner.getBottom() - 1.0f - (float)(nn.pitch - lo) / (float)juce::jmax(1, hi - lo) * (h - 3.0f);
                    g.setColour(col.brighter(0.6f).withAlpha(0.85f));
                    g.fillRoundedRectangle(nx, ny - 1.5f, juce::jmin(nw, inner.getRight() - nx), 3.0f, 1.5f);
                }
            }
            else
            {
                g.setColour(dim2());
                g.setFont(font(10.0f));
                g.drawText("空 MIDI 片段 · 在下方钢琴卷帘添加音符", inner, juce::Justification::centred, false);
            }
        }
        // 右侧拉伸把手
        g.setColour(sel ? juce::Colours::white.withAlpha(0.8f) : col.withAlpha(0.6f));
        g.fillRoundedRectangle(body.getRight() - 4.5f, body.getCentreY() - 10.0f, 2.5f, 20.0f, 1.5f);
    }

    void ArrangementView::drawScrollbarH(juce::Graphics& g)
    {
        auto sa = scrollArea();
        g.setColour(panel().darker(0.2f));
        g.fillRect(sa);
        const double total = totalBeats();
        const double vis = visibleBeats();
        if (total <= vis + 0.01) return;
        const float fracX = (float)(viewStartBeats / total) * (float)sa.getWidth();
        const float thumbW = juce::jmax(30.0f, (float)(vis / total) * (float)sa.getWidth());
        g.setColour(panel3().brighter(0.25f));
        g.fillRoundedRectangle(juce::Rectangle<float>((float)sa.getX() + fracX, (float)sa.getY() + 2.0f,
                                                       juce::jmin(thumbW, (float)sa.getWidth() - fracX), (float)sa.getHeight() - 4.0f), 4.0f);
    }

    void ArrangementView::paint(juce::Graphics& g)
    {
        g.fillAll(bg());
        // 工具栏背景
        g.setColour(panel());
        g.fillRect(0, 0, getWidth(), kToolbarH);
        g.setColour(stroke());
        g.drawHorizontalLine(kToolbarH - 1, 0.0f, (float)getWidth());

        // 左上角标题区
        g.setColour(panel());
        g.fillRect(0, kToolbarH, kHeaderW, kRulerH);
        g.setColour(text());
        g.setFont(font(12.0f, true));
        g.drawText("轨道", 12, kToolbarH, 46, kRulerH, juce::Justification::centredLeft, false);
        if (project != nullptr)
        {
            g.setColour(dim());
            g.setFont(monoFont(10.5f));
            g.drawText(juce::String(project->bpm, 1) + " BPM · " + project->key + " · " + juce::String(project->timeSigNum) + "/" + juce::String(project->timeSigDen),
                       kHeaderW - 122, kToolbarH, 118, kRulerH, juce::Justification::centredRight, false);
        }

        auto la = lanesArea();
        g.saveState();
        g.reduceClipRegion(la);

        // 背景轨道行
        const int nTracks = project ? (int)project->tracks.size() : 0;
        const int visibleBottom = la.getBottom() + (int)scrollY;
        for (int i = 0; i < nTracks; ++i)
        {
            const int y = trackY(i);
            if (y > la.getBottom() || y + kTrackH < la.getY()) continue;
            const bool sel = i == selectedTrack;
            g.setColour(sel ? panel2().withAlpha(0.55f) : (i % 2 == 0 ? panel().darker(0.18f) : panel().darker(0.06f)));
            g.fillRect(kHeaderW, y, getWidth() - kHeaderW, kTrackH);
            g.setColour(stroke().withAlpha(0.45f));
            g.drawHorizontalLine(y + kTrackH - 1, (float)kHeaderW, (float)getWidth());
        }
        juce::ignoreUnused(visibleBottom);

        if (project != nullptr)
        {
            const double barLen = juce::jmax(0.25, project->timeSigNum * 4.0 / juce::jmax(1, project->timeSigDen));
            const double endBeat = viewStartBeats + visibleBeats() + 1.0;
            if (project->loopEnabled)
            {
                const float x1 = beatToX(project->loopStartBeats), x2 = beatToX(project->loopEndBeats);
                g.setColour(accent().withAlpha(0.07f));
                g.fillRect(x1, (float)la.getY(), x2 - x1, (float)la.getHeight());
            }
            const int firstBar = (int)std::floor(viewStartBeats / barLen);
            for (int bar = firstBar; ; ++bar)
            {
                const double b = bar * barLen;
                if (b > endBeat) break;
                const float x = beatToX(b);
                g.setColour(stroke().withAlpha(0.7f));
                g.drawVerticalLine((int)std::round(x), (float)la.getY(), (float)la.getBottom());
                if (pixelsPerBeat >= 24.0)
                {
                    for (int q = 1; q < 4; ++q)
                    {
                        const float bx = beatToX(b + barLen * q / 4.0);
                        g.setColour(stroke().withAlpha(0.24f));
                        g.drawVerticalLine((int)std::round(bx), (float)la.getY(), (float)la.getBottom());
                    }
                }
            }

            // 片段
            for (int ti = 0; ti < nTracks; ++ti)
            {
                const int y = trackY(ti);
                if (y > la.getBottom() || y + kTrackH < la.getY()) continue;
                const auto& t = project->tracks[(size_t)ti];
                const auto col = colourFromHex(t.color);
                for (auto& c : t.clips)
                {
                    auto r = clipRect(ti, c);
                    if (r.getRight() < (float)kHeaderW || r.getX() > (float)getWidth()) continue;
                    drawClip(g, ti, c, r, col);
                }
            }
            if (nTracks == 0)
            {
                g.setColour(dim());
                g.setFont(font(14.0f));
                g.drawText("还没有轨道 —— 点击上方「＋ MIDI 轨 / ＋ 音频轨」，或用「AI 创作」生成五轨分轨", la, juce::Justification::centred, true);
            }

            // 播放头（轨道区域）
            const float px = beatToX(playheadBeats);
            if (px >= (float)kHeaderW - 1 && px <= (float)getWidth())
            {
                g.setColour(playingNow ? pink() : accent2());
                g.fillRect(px - 0.75f, (float)la.getY(), 1.5f, (float)la.getHeight());
            }
        }
        g.restoreState();

        // 轨道头（在左侧裁剪区内）
        g.saveState();
        g.reduceClipRegion(0, kToolbarH + kRulerH, kHeaderW, la.getHeight());
        for (int i = 0; i < nTracks; ++i)
        {
            const int y = trackY(i);
            if (y > kToolbarH + kRulerH + la.getHeight() || y + kTrackH < kToolbarH + kRulerH) continue;
            drawTrackHeader(g, i, { 0, y, kHeaderW, kTrackH });
        }
        g.restoreState();
        g.setColour(stroke());
        g.drawVerticalLine(kHeaderW - 1, (float)kToolbarH, (float)getHeight());

        drawRuler(g);

        // 播放头（标尺区域）
        if (project != nullptr)
        {
            auto ra = rulerArea();
            g.saveState();
            g.reduceClipRegion(ra);
            const float px = beatToX(playheadBeats);
            g.setColour(playingNow ? pink() : accent2());
            g.fillRect(px - 0.75f, (float)ra.getY(), 1.5f, (float)ra.getHeight());
            juce::Path tri;
            tri.addTriangle(px - 5.0f, (float)ra.getY(), px + 5.0f, (float)ra.getY(), px, (float)ra.getY() + 7.0f);
            g.fillPath(tri);
            g.restoreState();
        }

        drawScrollbarH(g);

        // 底部分隔线
        g.setColour(stroke());
        g.drawHorizontalLine(getHeight() - 1, 0.0f, (float)getWidth());
    }

    void ArrangementView::mouseDown(const juce::MouseEvent& e)
    {
        grabKeyboardFocus();
        if (e.y < kToolbarH) return;
        const int x = e.x, y = e.y;
        if (rulerArea().contains(x, y))
        {
            dragMode = DragMode::Scrub;
            if (onSeek) onSeek(juce::jmax(0.0, xToBeat(x)));
            return;
        }
        if (scrollArea().contains(x, y))
        {
            dragMode = DragMode::ScrollH;
            dragInitialViewStart = viewStartBeats;
            dragStartBeat = (double)x;
            return;
        }
        if (project == nullptr) return;
        if (!lanesArea().contains(x, y) && x >= kHeaderW) return;

        const int ti = trackAtY(y);
        if (ti < 0) return;
        auto& track = project->tracks[(size_t)ti];

        if (x < kHeaderW)
        {
            auto header = juce::Rectangle<int>(0, trackY(ti), kHeaderW, kTrackH);
            if (track.kind == "midi" && armRect(header).contains(x, y))
            {
                const bool newArm = !track.armed;
                for (auto& tt : project->tracks) tt.armed = false;
                track.armed = newArm;
                selectedTrack = ti;
                if (onProjectEdited) onProjectEdited();
                if (onSelectionChanged) onSelectionChanged();
                if (onStatus) onStatus(track.name + (newArm ? " 已设为录音臂（ARM）—— 按「录制」后在 MIDI 设备上演奏，再按「停止」写入" : " 取消录音臂"));
                repaint();
                return;
            }
            if (muteRect(header).contains(x, y))
            {
                track.muted = !track.muted;
                selectedTrack = ti;
                if (onLiveParamChanged) onLiveParamChanged();
                if (onSelectionChanged) onSelectionChanged();
                if (onStatus) onStatus(track.name + (track.muted ? " 已静音" : " 取消静音"));
                repaint();
                return;
            }
            if (soloRect(header).contains(x, y))
            {
                track.solo = !track.solo;
                selectedTrack = ti;
                if (onLiveParamChanged) onLiveParamChanged();
                if (onSelectionChanged) onSelectionChanged();
                if (onStatus) onStatus(track.name + (track.solo ? " 独奏" : " 取消独奏"));
                repaint();
                return;
            }
            if (aiRect(header).contains(x, y))
            {
                track.aiLocked = !track.aiLocked;
                selectedTrack = ti;
                if (onLiveParamChanged) onLiveParamChanged();
                if (onSelectionChanged) onSelectionChanged();
                if (onStatus) onStatus(track.name + (track.aiLocked ? " 已锁定 AI 不调整" : " 允许 AI 调整"));
                repaint();
                return;
            }
            // 其他位置选中轨道（清除片段选择）
            selectedTrack = ti;
            selectedClipTrack = -1;
            selectedClipId.clear();
            if (onSelectionChanged) onSelectionChanged();
            repaint();
            return;
        }

        // 时间线区域：命中片段？
        Clip* hit = nullptr;
        for (auto it = track.clips.rbegin(); it != track.clips.rend(); ++it)
        {
            if (clipRect(ti, *it).contains((float)x, (float)y)) { hit = &(*it); break; }
        }
        if (hit != nullptr)
        {
            selectedTrack = ti;
            selectedClipTrack = ti;
            selectedClipId = hit->id;
            dragTrack = ti;
            dragClipId = hit->id;
            dragStartBeat = xToBeat(x);
            dragInitialStart = hit->startBeats;
            dragInitialLen = clipLengthBeats(*hit);
            dragInitialOffset = hit->offsetSec;
            dragInitialDur = hit->durationSec;
            dragChanged = false;
            const auto cr = clipRect(ti, *hit);
            dragMode = (x >= (int)cr.getRight() - 9 && hit->kind == "midi") ? DragMode::ResizeClip : DragMode::MoveClip;
            if (onSelectionChanged) onSelectionChanged();
            repaint();
            return;
        }
        // 空白处：只选轨
        selectedTrack = ti;
        selectedClipTrack = -1;
        selectedClipId.clear();
        dragMode = DragMode::None;
        if (onSelectionChanged) onSelectionChanged();
        repaint();
    }

    void ArrangementView::mouseDrag(const juce::MouseEvent& e)
    {
        if (project == nullptr) return;
        switch (dragMode)
        {
            case DragMode::Scrub:
                if (onSeek) onSeek(juce::jmax(0.0, xToBeat(e.x)));
                break;
            case DragMode::ScrollH:
            {
                const double total = totalBeats();
                const double maxStart = juce::jmax(0.0, total - visibleBeats());
                const double sx = scrollArea().getWidth();
                if (sx > 0)
                {
                    const double delta = (double)(e.x - (int)dragStartBeat) / (double)sx * total;
                    viewStartBeats = juce::jlimit(0.0, maxStart, dragInitialViewStart + delta);
                    followTarget = viewStartBeats;
                    repaint();
                }
                break;
            }
            case DragMode::MoveClip:
            {
                auto* c = findClip(dragTrack, dragClipId);
                if (c == nullptr) break;
                const double delta = xToBeat(e.x) - dragStartBeat;
                const double ns = juce::jmax(0.0, snapBeat(dragInitialStart + delta));
                if (std::abs(ns - c->startBeats) > 1e-9) { c->startBeats = ns; dragChanged = true; repaint(); }
                break;
            }
            case DragMode::ResizeClip:
            {
                auto* c = findClip(dragTrack, dragClipId);
                if (c == nullptr) break;
                const double delta = xToBeat(e.x) - dragStartBeat;
                double nl = juce::jmax(snapBeats > 0 ? snapBeats : 0.25, snapBeat(dragInitialLen + delta));
                if (c->kind == "audio")
                {
                    const double secPerBeat = 60.0 / juce::jmax(20.0, project->bpm);
                    nl = juce::jlimit(0.125, juce::jmax(0.125, dragInitialDur / secPerBeat), nl);
                    c->durationSec = nl * secPerBeat;
                }
                else
                {
                    c->lengthBeats = nl;
                    // 缩放 MIDI 片段时，不裁掉音符；只调整可见长度
                    double minLen = 0.25;
                    for (auto& nn : c->notes) minLen = juce::jmax(minLen, nn.startBeats + nn.durationBeats);
                    if (c->lengthBeats < minLen) c->lengthBeats = minLen;
                }
                dragChanged = true;
                repaint();
                break;
            }
            default: break;
        }
    }

    void ArrangementView::mouseUp(const juce::MouseEvent&)
    {
        if ((dragMode == DragMode::MoveClip || dragMode == DragMode::ResizeClip) && dragChanged)
        {
            if (onProjectEdited) onProjectEdited();
            if (onStatus) onStatus(dragMode == DragMode::MoveClip ? "片段位置已更新" : "片段长度已更新");
        }
        dragMode = DragMode::None;
        dragClipId.clear();
        dragChanged = false;
    }

    void ArrangementView::mouseDoubleClick(const juce::MouseEvent& e)
    {
        if (project == nullptr || e.y < kToolbarH + kRulerH || e.x < kHeaderW) return;
        const int ti = trackAtY(e.y);
        if (ti < 0) return;
        auto& track = project->tracks[(size_t)ti];
        // 命中已有片段则忽略
        for (auto& c : track.clips)
            if (clipRect(ti, c).contains((float)e.x, (float)e.y)) return;
        Clip c;
        c.id = newId("clip");
        c.kind = "midi";
        c.name = "MIDI 片段";
        c.startBeats = juce::jmax(0.0, snapBeat(xToBeat(e.x)));
        c.lengthBeats = 4.0;
        track.clips.push_back(c);
        selectedTrack = ti;
        setSelectedClip(ti, c.id, false);
        if (onSelectionChanged) onSelectionChanged();
        if (onProjectEdited) onProjectEdited();
        if (onStatus) onStatus("双击创建 MIDI 片段（" + track.name + "）");
        repaint();
    }

    void ArrangementView::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
    {
        if (e.mods.isCommandDown() || e.mods.isCtrlDown())
        {
            const double anchor = xToBeat(e.x);
            const double factor = wheel.deltaY > 0 ? 1.14 : 0.88;
            setZoom(pixelsPerBeat * factor, anchor);
            return;
        }
        if (e.mods.isShiftDown() || std::abs(wheel.deltaX) > std::abs(wheel.deltaY))
        {
            double d = (double)(wheel.deltaX * 600.0f + (e.mods.isShiftDown() ? wheel.deltaY * 600.0f : 0.0f));
            if (e.mods.isShiftDown() && std::abs(wheel.deltaY) > std::abs(wheel.deltaX)) d = (double)wheel.deltaY * 600.0;
            viewStartBeats = juce::jmax(0.0, viewStartBeats - d / pixelsPerBeat);
            followTarget = viewStartBeats;
            clampScroll();
            repaint();
            return;
        }
        scrollY = juce::jmax(0.0, scrollY - (double)wheel.deltaY * 160.0);
        clampScroll();
        repaint();
    }

    bool ArrangementView::keyPressed(const juce::KeyPress& key)
    {
        if (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey)
        {
            deleteSelectedClip();
            return true;
        }
        if (key == juce::KeyPress::spaceKey) return false; // 交给 Main 处理全局空格
        return false;
    }
}