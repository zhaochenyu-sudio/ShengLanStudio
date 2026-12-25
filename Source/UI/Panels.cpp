#include "Panels.h"
#include "../Dsp.h"
#include "../LocalComposer.h"
#include "../Exporter.h"
#include "../LaunchpadPresets.h"
#include <thread>

namespace sl::ui
{
    void closeDialogFor(juce::Component* content)
    {
        if (content == nullptr) return;
        if (auto* dw = content->findParentComponentOfClass<juce::DialogWindow>())
        {
            juce::Component::SafePointer<juce::DialogWindow> p(dw);
            juce::MessageManager::callAsync([p]() mutable { if (p != nullptr) p->exitModalState(0); });
        }
    }

    void showDialog(juce::Component* parent, const juce::String& title, juce::Component* content, int w, int h)
    {
        content->setSize(w, h);
        juce::DialogWindow::LaunchOptions o;
        o.dialogTitle = title;
        o.dialogBackgroundColour = panel();
        o.content.setOwned(content);
        o.componentToCentreAround = parent;
        o.escapeKeyTriggersCloseButton = true;
        o.useNativeTitleBar = true;
        o.resizable = false;
        o.launchAsync();
    }

    bool loadAssetAudio(const ProjectStore& store, const juce::String& assetId, juce::AudioBuffer<float>& out, int& outSampleRate)
    {
        auto file = store.getAssetFile(assetId);
        if (!file.existsAsFile()) return false;
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(file));
        if (reader == nullptr || reader->lengthInSamples <= 0) return false;
        outSampleRate = (int)reader->sampleRate;
        const int len = (int)reader->lengthInSamples;
        const int ch = juce::jmax(1, (int)reader->numChannels);
        juce::AudioBuffer<float> raw(ch, len);
        reader->read(&raw, 0, len, 0, true, true);
        if (ch == 1)
        {
            out.setSize(2, len);
            out.copyFrom(0, 0, raw, 0, 0, len);
            out.copyFrom(1, 0, raw, 0, 0, len);
        }
        else
        {
            out.setSize(2, len);
            out.copyFrom(0, 0, raw, 0, 0, len);
            out.copyFrom(1, 0, raw, 1, 0, len);
        }
        return true;
    }

    // ============================================================================
    // 内置效果参数编辑器
    // ============================================================================
    class BuiltinFxEditor : public juce::Component
    {
    public:
        BuiltinFxEditor(AudioEngine& e, Project& proj, int trackIdx, int slotIdx, std::function<void()> changed)
            : engine(e), project(proj), trackIndex(trackIdx), slotIndex(slotIdx), onChanged(std::move(changed))
        {
            setOpaque(true);
            EffectSlot* slot = nullptr;
            if (trackIndex < 0) { if (slotIndex >= 0 && slotIndex < (int)project.masterFx.size()) slot = &project.masterFx[(size_t)slotIndex]; }
            else if (trackIndex < (int)project.tracks.size())
            {
                auto& ins = project.tracks[(size_t)trackIndex].inserts;
                if (slotIndex >= 0 && slotIndex < (int)ins.size()) slot = &ins[(size_t)slotIndex];
            }
            if (slot == nullptr) return;
            fxName = FxDefaults::displayName(slot->type);
            slotId = slot->id;
            auto names = FxDefaults::paramNames(slot->type);
            auto ranges = FxDefaults::paramRanges(slot->type);
            auto defaults = FxDefaults::forType(slot->type);
            for (int i = 0; i < names.size(); ++i)
            {
                auto* lab = new juce::Label();
                lab->setText(names[i], juce::dontSendNotification);
                lab->setFont(font(13.0f));
                lab->setColour(juce::Label::textColourId, text());
                addAndMakeVisible(lab);
                labels.add(lab);

                auto* sl = new juce::Slider();
                sl->setSliderStyle(juce::Slider::LinearHorizontal);
                sl->setTextBoxStyle(juce::Slider::TextBoxRight, false, 72, 22);
                const double lo = ranges.size() > i * 2 ? ranges[i * 2] : 0.0;
                const double hi = ranges.size() > i * 2 + 1 ? ranges[i * 2 + 1] : 1.0;
                sl->setRange(lo, hi, (hi - lo) > 20.0 ? 1.0 : 0.01);
                double val = defaults.count(names[i]) ? defaults[names[i]] : lo;
                auto it = slot->params.find(names[i]);
                if (it != slot->params.end()) val = it->second;
                sl->setValue(val, juce::dontSendNotification);
                sl->setColour(juce::Slider::trackColourId, accent());
                sl->onValueChange = [this, i, name = names[i]]() mutable
                {
                    EffectSlot* s = nullptr;
                    if (trackIndex < 0) { if (slotIndex < (int)project.masterFx.size()) s = &project.masterFx[(size_t)slotIndex]; }
                    else if (trackIndex < (int)project.tracks.size())
                    {
                        auto& ins = project.tracks[(size_t)trackIndex].inserts;
                        if (slotIndex < (int)ins.size()) s = &ins[(size_t)slotIndex];
                    }
                    if (s == nullptr) return;
                    const double v = sliders[i]->getValue();
                    s->params[name] = v;
                    if (trackIndex < 0) engine.setMasterBuiltinParam(slotIndex, i, v);
                    else
                    {
                        auto& t = project.tracks[(size_t)trackIndex];
                        if (t.id == slotId || !slotId.isEmpty()) engine.setBuiltinParam(t.id, slotIndex, i, v);
                    }
                    if (onChanged) onChanged();
                };
                addAndMakeVisible(sl);
                sliders.add(sl);
            }
        }

        void resized() override
        {
            int y = 52;
            for (int i = 0; i < labels.size(); ++i)
            {
                labels[i]->setBounds(16, y, 132, 26);
                sliders[i]->setBounds(154, y, getWidth() - 174, 26);
                y += 38;
            }
        }

        void paint(juce::Graphics& g) override
        {
            g.fillAll(panel());
            g.setColour(text());
            g.setFont(font(16.0f, true));
            g.drawText(fxName + " · 参数", 16, 12, getWidth() - 32, 26, juce::Justification::centredLeft, false);
            g.setColour(dim());
            g.setFont(font(10.5f));
            g.drawText("参数实时生效；关闭窗口后自动同步到工程与离线渲染", 16, 34, getWidth() - 32, 14, juce::Justification::centredLeft, false);
        }

    private:
        AudioEngine& engine;
        Project& project;
        int trackIndex, slotIndex;
        std::function<void()> onChanged;
        juce::String fxName, slotId;
        juce::OwnedArray<juce::Label> labels;
        juce::OwnedArray<juce::Slider> sliders;
    };

    // ============================================================================
    // InspectorPanel
    // ============================================================================
    InspectorPanel::InspectorPanel(AudioEngine& e, VstHost& v, ProjectStore& s) : engine(e), vst(v), store(s)
    {
        setOpaque(true);
        auto initBtn = [this](juce::TextButton& b, juce::Colour base)
        {
            b.setColour(juce::TextButton::buttonColourId, base);
            b.setColour(juce::TextButton::buttonOnColourId, accent());
            b.setColour(juce::TextButton::textColourOffId, text());
            addAndMakeVisible(b);
        };
        initBtn(targetBtn, panel3());
        initBtn(aiLockBtn, panel3());
        initBtn(vstFxBtn, accent().withAlpha(0.5f));
        initBtn(vstInstBtn, accent2().withAlpha(0.55f));
        initBtn(addBuiltinBtn, panel3());

        auto types = FxDefaults::builtinTypes();
        for (int i = 0; i < (int)types.size(); ++i)
            builtinCombo.addItem(FxDefaults::displayName(types[(size_t)i]), i + 1);
        builtinCombo.setSelectedId(1, juce::dontSendNotification);
        addAndMakeVisible(builtinCombo);

        targetBtn.onClick = [this]
        {
            masterMode = !masterMode;
            listScroll = 0;
            refresh();
            onStatus(masterMode ? "检查器目标：主输出效果链" : "检查器目标：选中轨效果链");
        };
        aiLockBtn.onClick = [this]
        {
            if (project == nullptr || selectedTrack < 0 || selectedTrack >= (int)project->tracks.size()) return;
            auto& t = project->tracks[(size_t)selectedTrack];
            t.aiLocked = !t.aiLocked;
            if (onLiveParamChanged) onLiveParamChanged();
            if (onStatus) onStatus(t.name + (t.aiLocked ? " 已锁定 AI 不调整" : " 允许 AI 调整"));
            refresh();
        };
        addBuiltinBtn.onClick = [this] { addBuiltin(); };
        vstFxBtn.onClick = [this] { if (onRequestVstEffect) onRequestVstEffect(); };
        vstInstBtn.onClick = [this] { if (onRequestVstInstrument) onRequestVstInstrument(); };
        refresh();
    }

    void InspectorPanel::setProject(Project* p)
    {
        project = p;
        listScroll = 0;
        refresh();
    }

    void InspectorPanel::setSelectedTrack(int idx)
    {
        if (selectedTrack != idx) listScroll = 0;
        selectedTrack = idx;
        refresh();
    }

    std::vector<EffectSlot>* InspectorPanel::targetList() const
    {
        if (project == nullptr) return nullptr;
        if (masterMode) return &project->masterFx;
        if (selectedTrack < 0 || selectedTrack >= (int)project->tracks.size()) return nullptr;
        return &project->tracks[(size_t)selectedTrack].inserts;
    }

    juce::Rectangle<int> InspectorPanel::listRect() const
    {
        return { 10, 192, getWidth() - 20, juce::jmax(60, getHeight() - 192 - 108) };
    }

    std::vector<InspectorPanel::Row> InspectorPanel::buildRows()
    {
        std::vector<Row> rows;
        auto lr = listRect();
        int y = lr.getY() - listScroll;
        if (project == nullptr) return rows;
        if (!masterMode && selectedTrack >= 0 && selectedTrack < (int)project->tracks.size() && project->tracks[(size_t)selectedTrack].kind == "midi")
        {
            auto& inst = project->tracks[(size_t)selectedTrack].instruments;
            for (int k = 0; k < (int)inst.size(); ++k)
            {
                Row r; r.isInstrument = true; r.slotIndex = k;
                r.rect = { lr.getX(), y, lr.getWidth(), 28 };
                rows.push_back(r);
                y += 32;
            }
        }
        if (auto* list = targetList())
        {
            for (int k = 0; k < (int)list->size(); ++k)
            {
                Row r; r.isInstrument = false; r.slotIndex = k;
                r.rect = { lr.getX(), y, lr.getWidth(), 28 };
                rows.push_back(r);
                y += 32;
            }
        }
        return rows;
    }

    void InspectorPanel::refresh()
    {
        if (project == nullptr)
        {
            targetBtn.setButtonText("目标：选中轨");
            aiLockBtn.setEnabled(false);
            vstInstBtn.setEnabled(false);
            repaint();
            return;
        }
        targetBtn.setButtonText(masterMode ? "目标：主输出" : "目标：选中轨");
        const auto* t = (!masterMode && selectedTrack >= 0 && selectedTrack < (int)project->tracks.size()) ? &project->tracks[(size_t)selectedTrack] : nullptr;
        aiLockBtn.setVisible(t != nullptr);
        aiLockBtn.setToggleState(t != nullptr && t->aiLocked, juce::dontSendNotification);
        aiLockBtn.setButtonText(t != nullptr && t->aiLocked ? "AI 已锁定" : "AI 锁定");
        aiLockBtn.setColour(juce::TextButton::buttonOnColourId, teal());
        const bool midiTrack = t != nullptr && t->kind == "midi";
        vstInstBtn.setVisible(t != nullptr);
        vstInstBtn.setEnabled(midiTrack);
        vstInstBtn.setButtonText(midiTrack ? "＋ VST3 音色" : "＋ 音色（需 MIDI 轨）");
        vstFxBtn.setEnabled(t != nullptr || masterMode);
        vstFxBtn.setButtonText(masterMode ? "＋ VST3 主输出效果" : "＋ VST3 效果");
        addBuiltinBtn.setEnabled(targetList() != nullptr);
        builtinCombo.setEnabled(targetList() != nullptr);
        repaint();
    }

    void InspectorPanel::resized()
    {
        const int w = getWidth();
        targetBtn.setBounds(10, 54, w - 20, 28);
        const int lrB = listRect().getBottom();
        addBuiltinBtn.setBounds(w - 40, lrB + 6, 30, 26);
        builtinCombo.setBounds(10, lrB + 6, w - 56, 26);
        const int half = (w - 26) / 2;
        vstFxBtn.setBounds(10, lrB + 38, half, 26);
        vstInstBtn.setBounds(16 + half, lrB + 38, half, 26);
        aiLockBtn.setBounds(10, 84, 86, 22);
    }

    void InspectorPanel::paint(juce::Graphics& g)
    {
        g.fillAll(panel());
        g.setColour(stroke());
        g.drawVerticalLine(0, 0.0f, (float)getHeight());
        const int w = getWidth();
        g.setColour(text());
        g.setFont(font(15.0f, true));
        g.drawText("检查器", 12, 12, w - 24, 24, juce::Justification::centredLeft, false);
        g.setColour(dim());
        g.setFont(font(10.5f));
        g.drawText("效果链 · 音色插件 · AI 控制", 12, 33, w - 24, 16, juce::Justification::centredLeft, false);

        if (project == nullptr)
        {
            g.setColour(dim());
            g.setFont(font(12.0f));
            g.drawFittedText("载入工程后可在此管理效果链与乐器插件", 16, 160, w - 32, 80, juce::Justification::centred, true);
            return;
        }
        const auto* t = (!masterMode && selectedTrack >= 0 && selectedTrack < (int)project->tracks.size()) ? &project->tracks[(size_t)selectedTrack] : nullptr;
        g.setFont(font(11.0f));
        if (t != nullptr)
        {
            g.setColour(text());
            g.setFont(font(12.0f, true));
            g.drawFittedText(t->name, 12, 110, w - 24, 18, juce::Justification::centredLeft, 1);
            g.setColour(dim());
            g.setFont(font(10.5f));
            juce::String l2 = roleLabel(t->role) + " · " + (t->kind == "midi" ? "MIDI 轨" : "音频轨") +
                               " · 音量 " + juce::String(gainToDb(t->volume), 1) + " dB";
            g.drawFittedText(l2, 12, 128, w - 24, 16, juce::Justification::centredLeft, 1);
            juce::String l3 = "声像 " + juce::String(t->pan, 2) + " · AI 偏移 " + juce::String(t->aiTrimDb, 2) + " dB · 发送 " +
                               juce::String(t->sendA, 2) + "/" + juce::String(t->sendB, 2);
            g.drawFittedText(l3, 12, 145, w - 24, 16, juce::Justification::centredLeft, 1);
        }
        else
        {
            g.setColour(text());
            g.setFont(font(12.0f, true));
            g.drawText("主输出 Master", 12, 110, w - 24, 18, juce::Justification::centredLeft, false);
            g.setColour(dim());
            g.setFont(font(10.5f));
            g.drawText("音量 " + juce::String(gainToDb(project->masterVolume), 1) + " dB · AI 偏移 " +
                       juce::String(project->masterAiTrimDb, 2) + " dB", 12, 128, w - 24, 16, juce::Justification::centredLeft, true);
        }

        // 效果链标题
        auto lr = listRect();
        g.setColour(text());
        g.setFont(font(12.0f, true));
        g.drawText(masterMode ? "主输出效果链" : "轨道插入效果", 12, lr.getY() - 22, w - 24, 18, juce::Justification::centredLeft, false);

        g.saveState();
        g.reduceClipRegion(lr);
        g.setColour(bg().darker(0.1f));
        g.fillRoundedRectangle(lr.toFloat(), 3.5f);
        auto rows = buildRows();
        for (auto& r : rows)
        {
            if (r.rect.getBottom() < lr.getY() || r.rect.getY() > lr.getBottom()) continue;
            EffectSlot* slot = nullptr;
            if (r.isInstrument) slot = &project->tracks[(size_t)selectedTrack].instruments[(size_t)r.slotIndex];
            else { auto* list = targetList(); if (list && r.slotIndex < (int)list->size()) slot = &(*list)[(size_t)r.slotIndex]; }
            if (slot == nullptr) continue;
            drawCard(g, r.rect.toFloat(), 5.0f, panel2(), stroke().withAlpha(0.8f));
            // 开关
            auto sw = juce::Rectangle<int>(r.rect.getX() + 5, r.rect.getY() + 5, 26, 18);
            g.setColour(slot->bypass ? panel3() : green().withAlpha(0.28f));
            g.fillRoundedRectangle(sw.toFloat(), 4.0f);
            g.setColour(slot->bypass ? dim() : green());
            g.setFont(font(9.5f, true));
            g.drawText(slot->bypass ? "关" : "开", sw, juce::Justification::centred, false);
            // 名称
            g.setColour(text());
            g.setFont(font(11.5f, true));
            const juce::String nm = r.isInstrument ? slot->pluginName : (slot->type.startsWithIgnoreCase("vst") ? slot->pluginName : FxDefaults::displayName(slot->type));
            g.drawFittedText(nm, r.rect.getX() + 36, r.rect.getY() + 2, r.rect.getWidth() - 36 - 26, 16, juce::Justification::centredLeft, 1);
            g.setColour(dim());
            g.setFont(font(8.5f));
            const juce::String sub = r.isInstrument ? "音色插件 · VST3" : (slot->type.startsWithIgnoreCase("vst") ? "效果插件 · VST3" : "内置效果 · " + slot->type);
            g.drawText(sub, r.rect.getX() + 36, r.rect.getY() + 16, r.rect.getWidth() - 36 - 26, 10, juce::Justification::centredLeft, false);
            // 删除
            auto xr = juce::Rectangle<int>(r.rect.getRight() - 24, r.rect.getY() + 5, 18, 18);
            g.setColour(dim());
            g.setFont(font(12.5f, true));
            g.drawText("×", xr, juce::Justification::centred, false);
        }
        if (rows.empty())
        {
            g.setColour(dim2());
            g.setFont(font(11.5f));
            g.drawFittedText("暂无效果\n从下方添加内置效果或 VST3 插件\n点击效果行可打开参数 / 插件界面", lr.reduced(10), juce::Justification::centred, 3);
        }
        g.restoreState();

        // 底部提示
        g.setColour(dim2());
        g.setFont(font(9.5f));
        g.drawFittedText("点击行打开参数 · 左键开/关 · × 删除 · 滚轮滚动列表", 10, getHeight() - 32, w - 20, 20, juce::Justification::centred, 1);
    }

    void InspectorPanel::addBuiltin()
    {
        if (project == nullptr) return;
        auto* list = targetList();
        if (list == nullptr) return;
        auto types = FxDefaults::builtinTypes();
        const int idx = juce::jlimit(0, (int)types.size() - 1, builtinCombo.getSelectedId() - 1);
        const auto type = types[(size_t)idx];
        EffectSlot s;
        s.id = newId("fx");
        s.type = type;
        s.params = FxDefaults::forType(type);
        list->push_back(s);
        const auto nm = FxDefaults::displayName(type);
        if (onStatus) onStatus("已添加内置效果：「" + nm + "」" + (masterMode ? "（主输出）" : ""));
        if (onProjectEdited) onProjectEdited();
        refresh();
    }

    void InspectorPanel::openSlot(bool isInstrument, int slotIndex)
    {
        if (project == nullptr) return;
        EffectSlot* slot = nullptr;
        juce::String trackId = masterMode ? "master" : "";
        if (isInstrument)
        {
            if (selectedTrack >= 0 && selectedTrack < (int)project->tracks.size())
            {
                auto& inst = project->tracks[(size_t)selectedTrack].instruments;
                if (slotIndex >= 0 && slotIndex < (int)inst.size()) { slot = &inst[(size_t)slotIndex]; trackId = project->tracks[(size_t)selectedTrack].id; }
            }
        }
        else if (auto* list = targetList())
        {
            if (slotIndex >= 0 && slotIndex < (int)list->size())
            {
                slot = &(*list)[(size_t)slotIndex];
                if (!masterMode && selectedTrack >= 0 && selectedTrack < (int)project->tracks.size()) trackId = project->tracks[(size_t)selectedTrack].id;
            }
        }
        if (slot == nullptr) return;
        if (onOpenSlot)
        {
            onOpenSlot(isInstrument, slot->id, masterMode);
            return;
        }
        if (slot->type.startsWithIgnoreCase("vst"))
        {
            auto* plugin = engine.getFxPlugin(trackId, slotIndex, isInstrument);
            if (plugin != nullptr) vst.openEditor(plugin, slot->pluginName);
            else if (onStatus) onStatus("插件窗口暂不可用（可能尚未加载实例）：" + slot->pluginName);
        }
        else
        {
            const int ti = masterMode ? -1 : selectedTrack;
            auto* ed = new BuiltinFxEditor(engine, *project, ti, slotIndex, [this]() { if (onLiveParamChanged) onLiveParamChanged(); });
            auto names = FxDefaults::paramNames(slot->type);
            showDialog(this, "内置效果 · " + FxDefaults::displayName(slot->type), ed, 480, 72 + juce::jmax(1, names.size()) * 38);
        }
    }

    void InspectorPanel::mouseDown(const juce::MouseEvent& e)
    {
        if (project == nullptr) return;
        auto lr = listRect();
        if (!lr.contains(e.x, e.y)) return;
        auto rows = buildRows();
        for (auto& r : rows)
        {
            if (!r.rect.contains(e.x, e.y)) continue;
            if (e.x >= r.rect.getRight() - 26)
            {
                // 删除
                if (r.isInstrument)
                {
                    auto& inst = project->tracks[(size_t)selectedTrack].instruments;
                    if (r.slotIndex < (int)inst.size())
                    {
                        const auto nm = inst[(size_t)r.slotIndex].pluginName;
                        inst.erase(inst.begin() + r.slotIndex);
                        if (onStatus) onStatus("已移除音色插件：" + nm);
                        if (onProjectEdited) onProjectEdited();
                    }
                }
                else if (auto* list = targetList())
                {
                    if (r.slotIndex < (int)list->size())
                    {
                        const auto nm = (*list)[(size_t)r.slotIndex].pluginName.isNotEmpty() ? (*list)[(size_t)r.slotIndex].pluginName : FxDefaults::displayName((*list)[(size_t)r.slotIndex].type);
                        list->erase(list->begin() + r.slotIndex);
                        if (onStatus) onStatus("已移除效果：" + nm);
                        if (onProjectEdited) onProjectEdited();
                    }
                }
                refresh();
                return;
            }
            if (e.x <= r.rect.getX() + 34)
            {
                // 开/关
                EffectSlot* slot = nullptr;
                if (r.isInstrument) { auto& inst = project->tracks[(size_t)selectedTrack].instruments; if (r.slotIndex < (int)inst.size()) slot = &inst[(size_t)r.slotIndex]; }
                else if (auto* list = targetList()) { if (r.slotIndex < (int)list->size()) slot = &(*list)[(size_t)r.slotIndex]; }
                if (slot != nullptr)
                {
                    slot->bypass = !slot->bypass;
                    if (!masterMode && selectedTrack >= 0 && selectedTrack < (int)project->tracks.size())
                        engine.setFxBypass(project->tracks[(size_t)selectedTrack].id, r.slotIndex, slot->bypass, r.isInstrument);
                    else if (onProjectEdited) onProjectEdited();
                    if (onStatus) onStatus((slot->bypass ? "已旁通：" : "已启用：") + (slot->pluginName.isNotEmpty() ? slot->pluginName : FxDefaults::displayName(slot->type)));
                    refresh();
                }
                return;
            }
            openSlot(r.isInstrument, r.slotIndex);
            return;
        }
    }

    void InspectorPanel::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
    {
        auto lr = listRect();
        if (!lr.contains(e.x, e.y)) return;
        auto rows = buildRows();
        int totalH = 0;
        if (project != nullptr)
        {
            int count = 0;
            if (!masterMode && selectedTrack >= 0 && selectedTrack < (int)project->tracks.size() && project->tracks[(size_t)selectedTrack].kind == "midi")
                count += (int)project->tracks[(size_t)selectedTrack].instruments.size();
            if (auto* list = targetList()) count += (int)list->size();
            totalH = count * 32;
        }
        const int maxScroll = juce::jmax(0, totalH - lr.getHeight() + 8);
        listScroll = juce::jlimit(0, maxScroll, listScroll - (wheel.deltaY > 0 ? 34 : -34));
        juce::ignoreUnused(rows);
        repaint();
    }

    // ============================================================================
    // AudioSettingsPanel
    // ============================================================================
    AudioSettingsPanel::AudioSettingsPanel(AudioEngine& e) : engine(e)
    {
        setOpaque(true);
        addAndMakeVisible(typeCombo); addAndMakeVisible(outputCombo); addAndMakeVisible(inputCombo);
        addAndMakeVisible(rateCombo); addAndMakeVisible(bufferCombo);
        addAndMakeVisible(asioPanelBtn); addAndMakeVisible(quickAsioBtn);
        for (auto* c : { &typeCombo, &outputCombo, &inputCombo, &rateCombo, &bufferCombo })
            c->setColour(juce::ComboBox::backgroundColourId, panel2());
        statusLabel.setColour(juce::Label::textColourId, dim());
        statusLabel.setFont(font(12.0f));
        statusLabel.setJustificationType(juce::Justification::topLeft);
        addAndMakeVisible(statusLabel);
        auto styleBtn = [this](juce::TextButton& b, juce::Colour c)
        {
            b.setColour(juce::TextButton::buttonColourId, c);
            b.setColour(juce::TextButton::textColourOffId, text());
            addAndMakeVisible(b);
        };
        styleBtn(refreshBtn, panel3());
        styleBtn(applyBtn, accent().withAlpha(0.55f));
        styleBtn(asioPanelBtn, accent2().withAlpha(0.38f));
        styleBtn(quickAsioBtn, accent().withAlpha(0.58f));
        asioPanelBtn.setTooltip("打开当前 ASIO 驱动自带的控制面板（如声澜自研 ASIO / 声卡驱动），可设置输出设备、首选缓冲区等");
        quickAsioBtn.setTooltip("优先启用声澜自研 ASIO（未安装时回退到本机其他 ASIO 驱动）；以后每次启动都会记住所选 ASIO 设备");
        refreshBtn.onClick = [this] { fillFromDevice(); };
        applyBtn.onClick = [this] { applySettings(); };
        asioPanelBtn.onClick = [this] { openDriverPanel(); };
        quickAsioBtn.onClick = [this] { enableBestAsio(); };
        typeCombo.onChange = [this]
        {
            if (filling) return;
            if (typeCombo.getText().equalsIgnoreCase("ASIO")) { enableBestAsio(); return; }
            auto& dm = engine.getDeviceManager();
            dm.closeAudioDevice();
            dm.setCurrentAudioDeviceType(typeCombo.getText(), true);
            engine.saveDeviceState();
            fillFromDevice();
            if (onStatus) onStatus("已切换音频系统：" + typeCombo.getText());
        };
        auto immediateApply = [this]
        {
            if (filling) return;
            applyFromCombo();
        };
        rateCombo.onChange = immediateApply;
        bufferCombo.onChange = immediateApply;
        outputCombo.onChange = immediateApply;
        inputCombo.onChange = immediateApply;
        fillFromDevice();
    }

    void AudioSettingsPanel::enableBestAsio()
    {
        auto& dm = engine.getDeviceManager();
        auto& types = dm.getAvailableDeviceTypes();
        juce::AudioIODeviceType* asioType = nullptr;
        for (auto* t : types)
            if (t != nullptr && t->getTypeName().equalsIgnoreCase("ASIO")) { asioType = t; break; }
        if (asioType == nullptr)
        {
            statusLabel.setText("未检测到 ASIO 驱动：请先安装声卡/通用 ASIO 驱动", juce::dontSendNotification);
            return;
        }
        asioType->scanForDevices();
        auto names = asioType->getDeviceNames(false);
        if (names.isEmpty())
        {
            statusLabel.setText("ASIO 已编译进引擎，但本机还没有可用的 ASIO 驱动", juce::dontSendNotification);
            return;
        }

        const bool hasShengLan = names.contains("声澜 ASIO");
        const auto curName = engine.getCurrentDeviceName();
        const auto prevType = engine.getCurrentDeviceTypeName();

        // 已经在使用声澜自研 ASIO（或本机没有声澜 ASIO 且当前已经是 ASIO）时不重复开关设备
        if (engine.isUsingAsio() && dm.getCurrentAudioDevice() != nullptr && (!hasShengLan || curName == "声澜 ASIO"))
        {
            engine.saveDeviceState();
            fillFromDevice();
            const bool shengLan = (curName == "声澜 ASIO");
            auto info = juce::String(shengLan ? "已启用声澜自研 ASIO：" : "已启用原生 ASIO：") + curName + " · "
                        + juce::String(engine.currentSampleRate(), 0) + " Hz · " + juce::String(engine.currentBlockSize()) + " smp";
            statusLabel.setText(info, juce::dontSendNotification);
            if (onStatus) onStatus(info);
            return;
        }

        // 关键：先彻底关闭当前设备。JUCE 的 setCurrentAudioDeviceType 内部可能会尝试打开默认 ASIO 设备，
        // 再对运行中的 ASIO 设备调用 setAudioDeviceSetup 时，部分第三方驱动会自旋卡死界面。
        dm.closeAudioDevice();
        dm.setCurrentAudioDeviceType(asioType->getTypeName(), false);
        dm.closeAudioDevice();

        // 候选优先级：声澜自研 ASIO 永远排第一；其次才是其它通用 ASIO 驱动。
        juce::StringArray order;
        if (hasShengLan) order.add("声澜 ASIO");
        for (auto* pref : { "FL Studio ASIO", "Steinberg built-in ASIO Driver" })
            for (auto& n : names) if (n == pref) { order.addIfNotAlreadyThere(n); break; }
        for (auto& n : names) order.addIfNotAlreadyThere(n);

        bool ok = false;
        juce::String lastErr;
        for (auto& n : order)
        {
            dm.closeAudioDevice();
            auto setup = dm.getAudioDeviceSetup();
            setup.outputDeviceName = n;
            setup.inputDeviceName = {};
            setup.useDefaultInputChannels = false;
            setup.inputChannels.clear();
            setup.useDefaultOutputChannels = false;
            setup.outputChannels.clear();
            setup.outputChannels.setRange(0, 2, true);
            setup.sampleRate = (n == "声澜 ASIO") ? 48000.0 : 0.0;
            setup.bufferSize = 0;
            const auto err = dm.setAudioDeviceSetup(setup, true);
            if (err.isEmpty() && dm.getCurrentAudioDevice() != nullptr)
            {
                ok = true;
                break;
            }
            lastErr = err.isNotEmpty() ? err : juce::String("设备未连接");
        }

        if (ok)
        {
            engine.saveDeviceState();
            fillFromDevice();
            const bool shengLan = engine.getCurrentDeviceName() == "声澜 ASIO";
            auto info = juce::String(shengLan ? "已启用声澜自研 ASIO：" : "已启用原生 ASIO：") + engine.getCurrentDeviceName()
                        + " · " + juce::String(engine.currentSampleRate(), 0) + " Hz · " + juce::String(engine.currentBlockSize()) + " smp";
            statusLabel.setText(info, juce::dontSendNotification);
            if (onStatus) onStatus(info);
        }
        else
        {
            // 恢复原音频系统（干净关闭后重新打开一次）
            dm.closeAudioDevice();
            if (prevType.isNotEmpty()) dm.setCurrentAudioDeviceType(prevType, false);
            if (dm.getCurrentAudioDevice() == nullptr && prevType.containsIgnoreCase("Windows Audio"))
                dm.initialiseWithDefaultDevices(0, 2);
            engine.saveDeviceState();
            fillFromDevice();
            statusLabel.setText("没有可用的 ASIO 驱动（" + (lastErr.isNotEmpty() ? lastErr : juce::String("设备未连接")) + "），已回到原音频系统", juce::dontSendNotification);
            if (onStatus) onStatus("ASIO 打开失败，已恢复原音频设备：" + lastErr);
        }
    }

    void AudioSettingsPanel::openDriverPanel()
    {
        auto& dm = engine.getDeviceManager();
        auto* dev = dm.getCurrentAudioDevice();
        if (dev == nullptr) { statusLabel.setText("当前没有打开的音频设备", juce::dontSendNotification); return; }
        if (!dev->hasControlPanel())
        {
            const auto msg = "当前音频系统（" + engine.getCurrentDeviceTypeName() + "）没有独立驱动控制面板，已可直接在本窗口的采样率/缓冲区下拉框中调整（选中即生效）";
            statusLabel.setText(msg, juce::dontSendNotification);
            if (onStatus) onStatus(msg);
            return;
        }
        const auto devName = dev->getName();
        dev->showControlPanel();
        const auto msg = "已请求打开驱动控制面板：" + devName + "（若驱动支持，窗口可能出现在屏幕中央或任务栏）";
        statusLabel.setText(msg, juce::dontSendNotification);
        if (onStatus) onStatus(msg);
        fillFromDevice();
        // 驱动面板保存后，驱动会向宿主发出 ASIO reset；JUCE 在约 500ms 后重启音频设备。
        // 延迟刷新一次，让采样率/缓冲区显示与引擎实际重开后的状态一致，并写回音频状态文件。
        juce::Timer::callAfterDelay(900, [safe = juce::Component::SafePointer<AudioSettingsPanel>(this)]
        {
            auto* self = safe.getComponent();
            if (self == nullptr) return;
            self->fillFromDevice();
            self->engine.saveDeviceState();
            if (self->onStatus)
                self->onStatus("音频设备已重启：" + self->engine.getCurrentDeviceTypeName() + " · "
                               + juce::String(self->engine.currentSampleRate(), 0) + " Hz · "
                               + juce::String(self->engine.currentBlockSize()) + " smp");
        });
    }

    void AudioSettingsPanel::fillFromDevice()
    {
        filling = true;
        auto& dm = engine.getDeviceManager();
        typeCombo.clear(juce::dontSendNotification);
        auto& types = dm.getAvailableDeviceTypes();
        for (int i = 0; i < types.size(); ++i)
        {
            typeCombo.addItem(types[i]->getTypeName(), i + 1);
            if (auto* cur = dm.getCurrentDeviceTypeObject())
                if (cur->getTypeName() == types[i]->getTypeName()) typeCombo.setSelectedId(i + 1, juce::dontSendNotification);
        }
        auto setup = dm.getAudioDeviceSetup();
        auto* curType = dm.getCurrentDeviceTypeObject();
        outputCombo.clear(juce::dontSendNotification);
        inputCombo.clear(juce::dontSendNotification);
        inputCombo.addItem("（不使用输入）", 1);
        if (curType != nullptr)
        {
            auto outs = curType->getDeviceNames(false);
            for (int i = 0; i < outs.size(); ++i) outputCombo.addItem(outs[i], i + 1);
            auto ins = curType->getDeviceNames(true);
            for (int i = 0; i < ins.size(); ++i) inputCombo.addItem(ins[i], i + 2);
            // 选择当前设备
            int outId = 0, inId = 1;
            for (int i = 0; i < outputCombo.getNumItems(); ++i)
                if (outputCombo.getItemText(i) == setup.outputDeviceName) outId = i + 1;
            for (int i = 0; i < inputCombo.getNumItems(); ++i)
                if (inputCombo.getItemText(i) == setup.inputDeviceName) inId = i + 1;
            if (outId == 0 && outputCombo.getNumItems() > 0) outId = 1;
            outputCombo.setSelectedId(outId, juce::dontSendNotification);
            inputCombo.setSelectedId(inId, juce::dontSendNotification);
            rateCombo.clear(juce::dontSendNotification);
            juce::Array<double> rates;
            juce::Array<int> bufs;
            if (auto* dev = dm.getCurrentAudioDevice())
            {
                rates = dev->getAvailableSampleRates();
                bufs = dev->getAvailableBufferSizes();
            }
            if (rates.isEmpty()) rates = { 44100.0, 48000.0, 96000.0 };
            if (bufs.isEmpty()) bufs = { 128, 256, 512, 1024 };
            for (int i = 0; i < rates.size(); ++i) rateCombo.addItem(juce::String((int)rates[i]) + " Hz", i + 1);
            int rateId = 1;
            for (int i = 0; i < rates.size(); ++i) if (std::abs(rates[i] - setup.sampleRate) < 1.0) rateId = i + 1;
            rateCombo.setSelectedId(rateId, juce::dontSendNotification);
            bufferCombo.clear(juce::dontSendNotification);
            for (int i = 0; i < bufs.size(); ++i) bufferCombo.addItem(juce::String(bufs[i]) + " samples", i + 1);
            int bufId = 1;
            for (int i = 0; i < bufs.size(); ++i) if (bufs[i] == setup.bufferSize) bufId = i + 1;
            bufferCombo.setSelectedId(bufId, juce::dontSendNotification);
        }
        filling = false;
        auto* curDev = dm.getCurrentAudioDevice();
        const auto curTypeName = engine.getCurrentDeviceTypeName();
        const bool isAsio = curTypeName.containsIgnoreCase("ASIO");
        int asioCount = 0;
        bool hasShengLan = false;
        for (auto* t : types)
            if (t != nullptr && t->getTypeName().equalsIgnoreCase("ASIO"))
            {
                t->scanForDevices();
                auto asioNames = t->getDeviceNames(false);
                asioCount = asioNames.size();
                hasShengLan = asioNames.contains("声澜 ASIO");
            }
        const bool usingShengLan = isAsio && curDev != nullptr && curDev->getName() == "声澜 ASIO";
        statusLabel.setColour(juce::Label::textColourId, isAsio ? accent() : dim());
        juce::String st = juce::String(usingShengLan ? "声澜自研 ASIO 已启用：" : (isAsio ? "ASIO 已启用：" : "当前：")) + curTypeName
                          + " · " + juce::String(engine.currentSampleRate(), 0) + " Hz · " + juce::String(engine.currentBlockSize()) + " smp";
        if (curDev != nullptr) st << " · " << curDev->getName();
        if (!isAsio)
        {
            if (hasShengLan) st << "\n已检测到声澜自研 ASIO 驱动；点击「启用声澜自研 ASIO」即可切换并自动记忆";
            else st << "\n本机检测到 " << juce::String(asioCount) << " 个 ASIO 驱动；点击「一键启用 ASIO 低延迟」即可切换并自动记忆";
        }
        else if (!usingShengLan && hasShengLan)
        {
            st << "\n声澜自研 ASIO 已安装，点击下方按钮即可切换到自研驱动";
        }
        statusLabel.setText(st, juce::dontSendNotification);
        asioPanelBtn.setEnabled(curDev != nullptr);
        asioPanelBtn.setButtonText(usingShengLan ? "打开声澜 ASIO 控制面板" : (isAsio ? "打开 ASIO 驱动控制面板" : "打开驱动控制面板"));
        quickAsioBtn.setEnabled((!isAsio || (hasShengLan && !usingShengLan)) && asioCount > 0);
        quickAsioBtn.setButtonText(usingShengLan ? "声澜自研 ASIO 已启用" : (hasShengLan ? "启用声澜自研 ASIO" : (isAsio ? "原生 ASIO 已启用" : "一键启用 ASIO 低延迟")));
    }

    void AudioSettingsPanel::applySettings()
    {
        applyFromCombo();
    }

    void AudioSettingsPanel::applyFromCombo()
    {
        if (applying) return;
        auto& dm = engine.getDeviceManager();
        const auto oldSetup = dm.getAudioDeviceSetup();
        auto setup = oldSetup;
        if (outputCombo.getSelectedId() > 0 && outputCombo.getText().isNotEmpty())
            setup.outputDeviceName = outputCombo.getText();
        setup.inputDeviceName = inputCombo.getSelectedId() <= 1 ? juce::String() : inputCombo.getText();
        const double newRate = rateCombo.getText().getDoubleValue();
        const int newBuf = bufferCombo.getText().getIntValue();
        if (newRate > 0.0) setup.sampleRate = newRate;
        if (newBuf > 0) setup.bufferSize = newBuf;
        applying = true;
        statusLabel.setText("正在应用音频设备设置…", juce::dontSendNotification);
        // 先关闭再打开，避免对正在运行的 ASIO 设备二次 open 导致驱动卡死
        dm.closeAudioDevice();
        auto err = dm.setAudioDeviceSetup(setup, true);
        if (err.isNotEmpty())
        {
            dm.closeAudioDevice();
            const auto rbErr = dm.setAudioDeviceSetup(oldSetup, true);
            applying = false;
            fillFromDevice();
            const auto failMsg = "切换失败：" + err + (rbErr.isEmpty() ? juce::String("（已恢复原设备设置）") : ("；恢复失败：" + rbErr));
            statusLabel.setColour(juce::Label::textColourId, red());
            statusLabel.setText(failMsg, juce::dontSendNotification);
            if (onStatus) onStatus("音频设备切换失败：" + err);
            return;
        }
        applying = false;
        engine.saveDeviceState();
        auto* curDev = dm.getCurrentAudioDevice();
        const auto curType = engine.getCurrentDeviceTypeName();
        const auto okMsg = "已应用：" + curType + " · " + juce::String(engine.currentSampleRate(), 0) + " Hz · " + juce::String(engine.currentBlockSize()) + " samples"
                            + (curDev != nullptr ? (" · " + curDev->getName()) : juce::String());
        fillFromDevice();
        statusLabel.setColour(juce::Label::textColourId, curType.containsIgnoreCase("ASIO") ? accent() : dim());
        statusLabel.setText(okMsg, juce::dontSendNotification);
        if (onStatus) onStatus("音频设备已切换：" + curType + " · " + juce::String(engine.currentSampleRate(), 0) + " Hz · " + juce::String(engine.currentBlockSize()) + " smp");
    }

    void AudioSettingsPanel::resized()
    {
        const int x = 136, w = getWidth() - 156;
        typeCombo.setBounds(x, 50, w, 28);
        outputCombo.setBounds(x, 90, w, 28);
        inputCombo.setBounds(x, 130, w, 28);
        rateCombo.setBounds(x, 170, w, 28);
        bufferCombo.setBounds(x, 210, w, 28);
        refreshBtn.setBounds(x, 254, 96, 30);
        applyBtn.setBounds(x + 104, 254, w - 104, 30);
        asioPanelBtn.setBounds(x, 292, w, 30);
        quickAsioBtn.setBounds(x, 330, w, 30);
        statusLabel.setBounds(16, 372, getWidth() - 32, 76);
    }

    void AudioSettingsPanel::paint(juce::Graphics& g)
    {
        g.fillAll(panel());
        g.setColour(text());
        g.setFont(font(16.0f, true));
        g.drawText("音频设备设置", 16, 10, getWidth() - 32, 34, juce::Justification::centredLeft, false);
        g.setColour(dim());
        g.setFont(font(10.5f));
        g.drawText("下拉框选中即立即生效；无需再点「应用」", 136, 30, getWidth() - 156, 18, juce::Justification::centredLeft, false);
        const char* labels[] = { "音频系统", "输出设备", "输入设备", "采样率", "缓冲区大小" };
        g.setFont(font(12.5f));
        for (int i = 0; i < 5; ++i)
        {
            g.setColour(dim());
            g.drawText(labels[i], 16, 50 + i * 40, 116, 28, juce::Justification::centredLeft, false);
        }
        g.setColour(dim());
        g.drawText("驱动面板", 16, 292, 116, 30, juce::Justification::centredLeft, false);
        g.drawText("ASIO 加速", 16, 330, 116, 30, juce::Justification::centredLeft, false);
        g.setColour(stroke().withAlpha(0.7f));
        g.drawHorizontalLine(44, 16.0f, (float)getWidth() - 16.0f);
    }

    // ============================================================================
    // PluginBrowserPanel
    // ============================================================================
    PluginBrowserPanel::PluginBrowserPanel(VstHost& h) : vst(h), alive(std::make_shared<std::atomic<bool>>(true))
    {
        setOpaque(true);
        searchBox.setTextToShowWhenEmpty("搜索插件名称 / 厂商…", dim2());
        searchBox.onTextChange = [this] { refilter(); };
        addAndMakeVisible(searchBox);
        filterCombo.addItem("全部插件", 1);
        filterCombo.addItem("仅效果器", 2);
        filterCombo.addItem("仅乐器 / 音色插件", 3);
        filterCombo.setSelectedId(1, juce::dontSendNotification);
        filterCombo.onChange = [this] { refilter(); };
        addAndMakeVisible(filterCombo);
        auto styleBtn = [this](juce::TextButton& b, juce::Colour c)
        {
            b.setColour(juce::TextButton::buttonColourId, c);
            b.setColour(juce::TextButton::textColourOffId, text());
            addAndMakeVisible(b);
        };
        styleBtn(scanBtn, accent().withAlpha(0.5f));
        styleBtn(addFxBtn, accent().withAlpha(0.5f));
        styleBtn(addInstBtn, accent2().withAlpha(0.55f));
        statusLabel.setColour(juce::Label::textColourId, dim());
        statusLabel.setFont(font(11.5f));
        addAndMakeVisible(statusLabel);
        scanBtn.onClick = [this] { startScan(); };
        addFxBtn.onClick = [this] { addSelected(false); };
        addInstBtn.onClick = [this] { addSelected(true); };
        listBox.setModel(this);
        listBox.setRowHeight(38);
        listBox.setColour(juce::ListBox::backgroundColourId, bg());
        addAndMakeVisible(listBox);
        addFxBtn.setEnabled(false);
        addInstBtn.setEnabled(false);
        refilter();
        if (vst.getNumPlugins() == 0 && !vst.isScanning()) startScan();
    }

    PluginBrowserPanel::~PluginBrowserPanel()
    {
        alive->store(false);
        listBox.setModel(nullptr);
    }

    void PluginBrowserPanel::resized()
    {
        const int w = getWidth();
        searchBox.setBounds(12, 12, w - 346, 28);
        filterCombo.setBounds(w - 326, 12, 150, 28);
        scanBtn.setBounds(w - 168, 12, 156, 28);
        statusLabel.setBounds(12, 44, w - 24, 20);
        listBox.setBounds(12, 68, w - 24, getHeight() - 68 - 54);
        addFxBtn.setBounds(12, getHeight() - 42, 206, 30);
        addInstBtn.setBounds(226, getHeight() - 42, 256, 30);
    }

    void PluginBrowserPanel::paint(juce::Graphics& g)
    {
        g.fillAll(panel());
        g.setColour(dim2());
        g.setFont(font(10.5f));
        g.drawText("提示：选中插件后加入当前选中轨；MIDI 轨可以在检查器里指定音色插件（VSTi）。Waves 等壳插件可能显示多个条目。",
                   490, getHeight() - 38, getWidth() - 500, 22, juce::Justification::centredRight, 1);
    }

    int PluginBrowserPanel::getNumRows() { return (int)filtered.size(); }

    void PluginBrowserPanel::paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected)
    {
        if (row < 0 || row >= (int)filtered.size()) return;
        const auto& d = filtered[(size_t)row];
        g.fillAll(selected ? accent().withAlpha(0.22f) : (row % 2 == 0 ? bg().darker(0.1f) : panel2().darker(0.25f)));
        g.setColour(selected ? accent() : stroke().withAlpha(0.55f));
        g.drawHorizontalLine(height - 1, 0.0f, (float)width);
        const bool inst = d.isInstrument || d.category.containsIgnoreCase("inst");
        auto badge = juce::Rectangle<int>(width - 62, 8, 52, 20);
        g.setColour(inst ? accent2().withAlpha(0.35f) : teal().withAlpha(0.2f));
        g.fillRoundedRectangle(badge.toFloat(), 4.0f);
        g.setColour(inst ? juce::Colour(0xffd8caff) : teal());
        g.setFont(font(9.5f, true));
        g.drawText(inst ? "乐器" : "效果", badge, juce::Justification::centred, false);
        g.setColour(text());
        g.setFont(font(12.5f, true));
        g.drawFittedText(d.name, 12, 3, width - 86, 18, juce::Justification::centredLeft, 1);
        g.setColour(dim());
        g.setFont(font(10.0f));
        juce::String sub = d.manufacturerName;
        if (sub.isNotEmpty()) sub << " · ";
        sub << (d.pluginFormatName.isNotEmpty() ? d.pluginFormatName : "VST3");
        if (d.category.isNotEmpty()) sub << " · " << d.category;
        g.drawFittedText(sub, 12, 20, width - 86, 14, juce::Justification::centredLeft, 1);
    }

    void PluginBrowserPanel::selectedRowsChanged(int lastRowSelected)
    {
        const bool valid = lastRowSelected >= 0 && lastRowSelected < (int)filtered.size();
        addFxBtn.setEnabled(valid);
        addInstBtn.setEnabled(valid);
    }

    void PluginBrowserPanel::listBoxItemDoubleClicked(int row, const juce::MouseEvent&)
    {
        if (row < 0 || row >= (int)filtered.size()) return;
        const auto& d = filtered[(size_t)row];
        addSelected(d.isInstrument || d.category.containsIgnoreCase("inst"));
    }

    void PluginBrowserPanel::refilter()
    {
        const auto all = vst.getPlugins(filterCombo.getSelectedId() == 3);
        const auto search = searchBox.getText().trim().toLowerCase();
        filtered.clear();
        for (auto& d : all)
        {
            if (filterCombo.getSelectedId() == 2 && (d.isInstrument || d.category.containsIgnoreCase("inst"))) continue;
            if (search.isNotEmpty())
            {
                const auto hay = (d.name + " " + d.manufacturerName + " " + d.category).toLowerCase();
                if (!hay.contains(search)) continue;
            }
            filtered.push_back(d);
        }
        listBox.updateContent();
        listBox.deselectAllRows();
        addFxBtn.setEnabled(false);
        addInstBtn.setEnabled(false);
        if (!scanningUi)
            statusLabel.setText("共 " + juce::String((int)filtered.size()) + " 个插件（缓存 " + juce::String(vst.getNumPlugins()) + " 个）· 真实 VST3 原生宿主", juce::dontSendNotification);
    }

    void PluginBrowserPanel::startScan()
    {
        if (scanningUi || vst.isScanning()) return;
        scanningUi = true;
        scanBtn.setEnabled(false);
        statusLabel.setText("正在扫描本机 VST3 目录（Program Files\\Common Files\\VST3 等）…", juce::dontSendNotification);
        juce::Component::SafePointer<PluginBrowserPanel> safe(this);
        auto flag = alive;
        vst.scanAsync(
            [safe, flag](int i, int total, const juce::String& path)
            {
                if (!flag->load() || safe == nullptr) return;
                safe->statusLabel.setText("扫描中 " + juce::String(i + 1) + "/" + juce::String(total) + " · " + juce::File(path).getFileName(), juce::dontSendNotification);
            },
            [safe, flag]()
            {
                if (!flag->load() || safe == nullptr) return;
                safe->scanningUi = false;
                safe->scanBtn.setEnabled(true);
                safe->refilter();
                safe->statusLabel.setText("扫描完成，共发现 " + juce::String(safe->vst.getNumPlugins()) + " 个 VST3 插件", juce::dontSendNotification);
                if (safe->onStatus) safe->onStatus("VST3 扫描完成：" + juce::String(safe->vst.getNumPlugins()) + " 个插件");
            });
    }

    void PluginBrowserPanel::addSelected(bool asInstrument)
    {
        const int row = listBox.getSelectedRow();
        if (row < 0 || row >= (int)filtered.size()) return;
        auto desc = filtered[(size_t)row];
        if (asInstrument && !(desc.isInstrument || desc.category.containsIgnoreCase("inst")))
        {
            statusLabel.setText("「" + desc.name + "」不是音色/乐器插件，已取消作为音色添加", juce::dontSendNotification);
            return;
        }
        if (onAdd) onAdd(desc, asInstrument);
        statusLabel.setText((asInstrument ? "已设为选中 MIDI 轨音色：" : "已加入选中轨效果链：") + desc.name, juce::dontSendNotification);
    }

    // ============================================================================
    // MidiPanel
    // ============================================================================
    MidiPanel::MidiPanel(MidiControl& m, AudioEngine& e, std::function<int()> sel) : midi(m), engine(e), getSelectedTrack(std::move(sel))
    {
        setOpaque(true);
        auto styleBtn = [this](juce::TextButton& b, juce::Colour c)
        {
            b.setColour(juce::TextButton::buttonColourId, c);
            b.setColour(juce::TextButton::textColourOffId, text());
            addAndMakeVisible(b);
        };
        styleBtn(refreshBtn, panel3());
        styleBtn(openInputsBtn, accent().withAlpha(0.5f));
        styleBtn(openLpBtn, accent2().withAlpha(0.55f));
        styleBtn(resendBtn, panel3());
        styleBtn(learnBtn, panel3());

        presetCombo.addItem("自动识别（按设备名，推荐）", 1);
        const auto& presets = launchpadPresets();
        for (int i = 0; i < (int)presets.size(); ++i)
            presetCombo.addItem(presets[(size_t)i].name, i + 2);
        {
            const int sel = midi.getSelectedPresetIndex();
            presetCombo.setSelectedId(sel >= 0 ? sel + 2 : 1, juce::dontSendNotification);
        }
        presetCombo.setTooltip("列出所有 Launchpad 型号绑定预设；也可以手动指定为你的实体型号");
        presetCombo.onChange = [this]
        {
            const int id = presetCombo.getSelectedId();
            const int idx = id <= 1 ? -1 : id - 2;
            midi.setSelectedPresetIndex(idx);
            refreshPresetInfo();
            if (onStatus)
                onStatus(idx < 0 ? juce::String("Launchpad 预设：自动识别（已保存）")
                                 : ("Launchpad 预设：" + juce::String(launchpadPresets()[(size_t)idx].name) + "（已保存并重新初始化）"));
        };
        addAndMakeVisible(presetCombo);

        presetInfoLabel.setColour(juce::Label::textColourId, dim());
        presetInfoLabel.setFont(font(11.0f));
        presetInfoLabel.setJustificationType(juce::Justification::topLeft);
        presetInfoLabel.setMinimumHorizontalScale(0.82f);
        addAndMakeVisible(presetInfoLabel);

        learnCombo.addItem("选中轨：音量", 1);
        learnCombo.addItem("选中轨：声像", 2);
        learnCombo.addItem("选中轨：静音开关", 3);
        learnCombo.addItem("选中轨：独奏开关", 4);
        learnCombo.addItem("选中轨：AI 锁定开关", 5);
        learnCombo.setSelectedId(1, juce::dontSendNotification);
        addAndMakeVisible(learnCombo);

        deviceText.setMultiLine(true, true);
        deviceText.setReadOnly(true);
        deviceText.setFont(monoFont(11.5f));
        deviceText.setColour(juce::TextEditor::backgroundColourId, bg());
        deviceText.setColour(juce::TextEditor::textColourId, juce::Colour(0xffc9d4ee));
        deviceText.setColour(juce::TextEditor::outlineColourId, stroke());
        addAndMakeVisible(deviceText);
        rawLabel.setColour(juce::Label::textColourId, teal());
        rawLabel.setFont(monoFont(11.5f));
        addAndMakeVisible(rawLabel);

        refreshBtn.onClick = [this] { midi.refreshDevices(); openInputs = midi.getOpenInputCount(); openOutputs = midi.getOpenOutputCount(); lpInputs = midi.getLaunchpadInputCount(); deviceText.setText("", false); timerCallback(); /* 重新构造列表 */(void)0;
            juce::String s;
            s << "【输入设备】\n";
            for (auto& d : midi.getInputDevices()) s << "  " << (d.opened ? "[开] " : "[关] ") << d.name << (d.isLaunchpad ? "   [Launchpad]" : "") << "\n";
            s << "\n【输出设备】\n";
            for (auto& d : midi.getOutputDevices()) s << "  " << (d.opened ? "[开] " : "[关] ") << d.name << (d.isLaunchpad ? "   [Launchpad]" : "") << "\n";
            deviceText.setText(s, false);
        };
        openInputsBtn.onClick = [this]
        {
            const int n = midi.openAllInputs();
            openInputs = n;
            openOutputs = midi.getOpenOutputCount();
            lpInputs = midi.getLaunchpadInputCount();
            if (onStatus) onStatus("已打开 " + juce::String(n) + " 个 MIDI 输入设备");
            deviceText.moveCaretToEnd();
            refreshBtn.onClick(); // 刷新设备列表显示
        };
        openLpBtn.onClick = [this]
        {
            if (midi.getOpenInputCount() == 0) midi.openAllInputs();
            const int n = midi.openLaunchpadOutputs();
            openInputs = midi.getOpenInputCount();
            openOutputs = n;
            lpInputs = midi.getLaunchpadInputCount();
            if (onStatus) onStatus(n > 0 ? ("已连接 " + juce::String(n) + " 台 Launchpad（Live 双模式：Session 竖版 / LED 横版，可切换 Mixer）") : juce::String("未发现 Launchpad 输出设备"));
            refreshBtn.onClick();
            refreshPresetInfo();
        };
        resendBtn.onClick = [this]
        {
            midi.sendProgrammerModeAll();
            refreshPresetInfo();
            if (onStatus) onStatus("已重新向 Launchpad 发送模式初始化与 LED 模板");
        };
        learnBtn.onClick = [this]
        {
            const int idx = getSelectedTrack ? getSelectedTrack() : -1;
            if (idx < 0) { rawLabel.setText("请先在编曲视图选择一个轨道，再开始 MIDI 学习", juce::dontSendNotification); return; }
            const char* actions[] = { "setVolume", "setPan", "toggleMute", "toggleSolo", "toggleAiLock" };
            const int id = juce::jlimit(1, 5, learnCombo.getSelectedId());
            midi.startLearn(actions[id - 1], idx);
            if (onStatus) onStatus("MIDI 学习已启动：请拨动控制器或按下按键");
        };
        deviceText.setText("点击「刷新设备」查看本机 MIDI 设备。", false);
        refreshPresetInfo();
        startTimerHz(10);
    }

    void MidiPanel::refreshPresetInfo()
    {
        juce::String s;
        s << "当前预设：" << midi.getPresetNameForStatus() << "  ·  " << midi.getLaunchpadModeText() << "\n";
        const int sel = midi.getSelectedPresetIndex();
        if (sel >= 0 && sel < launchpadPresetCount())
            s << launchpadPresets()[(size_t)sel].summary;
        else
            s << "自动按设备名匹配；竖版现场=8×8 片段/场景触发+Mixer；横版编曲=LED 电平/AI 反馈；顶排与右侧键按 Live 语义。";
        presetInfoLabel.setText(s, juce::dontSendNotification);
    }

    MidiPanel::~MidiPanel()
    {
        stopTimer();
    }

    void MidiPanel::timerCallback()
    {
        const auto last = midi.getLastIncomingText();
        const int count = midi.getIncomingCount();
        juce::String t = "已接收 " + juce::String(count) + " 条 MIDI 消息";
        if (last.isNotEmpty()) t << "  ·  最近：" << last;
        if (midi.getLearnHint().isNotEmpty()) t << "  ·  " << midi.getLearnHint();
        rawLabel.setText(t, juce::dontSendNotification);
        static int infoTick = 0;
        if (++infoTick >= 10)
        {
            infoTick = 0;
            refreshPresetInfo();
        }
    }

    void MidiPanel::resized()
    {
        const int w = getWidth();
        presetCombo.setBounds(12, 62, 328, 28);
        openLpBtn.setBounds(348, 62, w - 360, 28);
        presetInfoLabel.setBounds(12, 96, w - 24, 40);
        const int bw = (w - 24 - 12) / 3;
        refreshBtn.setBounds(12, 142, bw, 28);
        openInputsBtn.setBounds(12 + (bw + 6), 142, bw, 28);
        resendBtn.setBounds(12 + (bw + 6) * 2, 142, bw, 28);
        learnCombo.setBounds(12, 178, 280, 28);
        learnBtn.setBounds(300, 178, 110, 28);
        deviceText.setBounds(12, 216, w - 24, getHeight() - 216 - 42);
        rawLabel.setBounds(12, getHeight() - 36, w - 24, 26);
    }

    void MidiPanel::paint(juce::Graphics& g)
    {
        g.fillAll(panel());
        g.setColour(text());
        g.setFont(font(16.0f, true));
        g.drawText("MIDI 设备与实体控台", 12, 6, getWidth() - 24, 32, juce::Justification::centredLeft, false);
        g.setColour(dim());
        g.setFont(font(10.5f));
        g.drawText("Launchpad 型号预设（选择你的实体型号后自动保存并初始化；所有型号均列在下方下拉框）", 12, 40, getWidth() - 24, 18, juce::Justification::centredLeft, true);
    }

// ============================================================================
    // GeneratorDialog
    // ============================================================================
    GeneratorDialog::GeneratorDialog() : alive(std::make_shared<std::atomic<bool>>(true))
    {
        setOpaque(true);
        promptEditor.setMultiLine(true, true);
        promptEditor.setFont(font(12.5f));
        promptEditor.setText("温暖的深夜 lo-fi 钢琴与鼓点，适合学习放松", false);
        promptEditor.setColour(juce::TextEditor::backgroundColourId, bg());
        promptEditor.setColour(juce::TextEditor::textColourId, text());
        promptEditor.setColour(juce::TextEditor::outlineColourId, stroke());
        addAndMakeVisible(promptEditor);

        styleCombo.addItem("Lo-fi 低保真", 1);
        styleCombo.addItem("Synthwave 合成器浪潮", 2);
        styleCombo.addItem("House 浩室", 3);
        styleCombo.addItem("Ambient 氛围", 4);
        styleCombo.addItem("Cinematic 电影感", 5);
        styleCombo.addItem("Pop 流行", 6);
        styleCombo.setSelectedId(1, juce::dontSendNotification);
        addAndMakeVisible(styleCombo);

        const char* keys[] = { "C minor", "A minor", "D minor", "G minor", "E minor", "F major", "C major", "G major", "D major", "A major", "Bb major", "F# minor" };
        for (int i = 0; i < (int)(sizeof(keys) / sizeof(keys[0])); ++i) keyCombo.addItem(keys[i], i + 1);
        keyCombo.setSelectedId(1, juce::dontSendNotification);
        addAndMakeVisible(keyCombo);

        barsCombo.addItem("4 小节", 4);
        barsCombo.addItem("8 小节", 8);
        barsCombo.addItem("16 小节", 16);
        barsCombo.addItem("32 小节", 32);
        barsCombo.setSelectedId(8, juce::dontSendNotification);
        addAndMakeVisible(barsCombo);

        qualityCombo.addItem("快速 · 约 0.7 秒", 1);
        qualityCombo.addItem("标准 · 约 1.8 秒", 2);
        qualityCombo.addItem("精修 · 约 3.5 秒", 3);
        qualityCombo.setSelectedId(2, juce::dontSendNotification);
        addAndMakeVisible(qualityCombo);

        bpmSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        bpmSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 54, 22);
        bpmSlider.setRange(70.0, 160.0, 1.0);
        bpmSlider.setValue(100.0, juce::dontSendNotification);
        bpmSlider.setColour(juce::Slider::trackColourId, accent());
        addAndMakeVisible(bpmSlider);

        seedSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        seedSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 72, 22);
        seedSlider.setRange(0.0, 99999.0, 1.0);
        seedSlider.setValue(0.0, juce::dontSendNotification);
        seedSlider.setColour(juce::Slider::trackColourId, accent());
        addAndMakeVisible(seedSlider);

        genBtn.setColour(juce::TextButton::buttonColourId, accent().withAlpha(0.6f));
        genBtn.setColour(juce::TextButton::textColourOffId, text());
        genBtn.onClick = [this] { startGenerate(); };
        addAndMakeVisible(genBtn);

        progressBar.setPercentageDisplay(true);
        addAndMakeVisible(progressBar);
        statusLabel.setColour(juce::Label::textColourId, dim());
        statusLabel.setFont(font(11.5f));
        addAndMakeVisible(statusLabel);
    }

    void GeneratorDialog::resized()
    {
        const int w = getWidth();
        promptEditor.setBounds(16, 80, w - 32, 70);
        styleCombo.setBounds(16, 180, 154, 28);
        keyCombo.setBounds(180, 180, 190, 28);
        barsCombo.setBounds(380, 180, 110, 28);
        bpmSlider.setBounds(16, 236, 154, 28);
        seedSlider.setBounds(184, 236, 146, 28);
        qualityCombo.setBounds(346, 236, 218, 28);
        genBtn.setBounds(16, 280, 184, 34);
        progressBar.setBounds(210, 286, w - 226, 22);
        statusLabel.setBounds(16, 324, w - 32, 72);
    }

    void GeneratorDialog::paint(juce::Graphics& g)
    {
        g.fillAll(panel());
        g.setColour(text());
        g.setFont(font(16.0f, true));
        g.drawText("AI 创作 · 本地五轨灵感生成", 16, 8, getWidth() - 32, 30, juce::Justification::centredLeft, false);
        g.setColour(dim());
        g.setFont(font(10.2f));
        g.drawFittedText("纯 C++ 本地合成引擎，无网络依赖：调式/和声约束、乐句动机、人性化律动与候选择优，一次生成 鼓组 / 贝斯 / 和声 / 主旋律 / 铺底 五条分轨", 16, 38, getWidth() - 32, 18, juce::Justification::centredLeft, 2);
        g.setColour(dim());
        g.setFont(font(10.5f));
        g.drawText("灵感描述（可留空）", 16, 62, 220, 16, juce::Justification::centredLeft, false);
        g.drawText("风格", 16, 162, 150, 16, juce::Justification::centredLeft, false);
        g.drawText("调性", 180, 162, 150, 16, juce::Justification::centredLeft, false);
        g.drawText("长度", 380, 162, 100, 16, juce::Justification::centredLeft, false);
        g.drawText("速度 BPM", 16, 218, 150, 16, juce::Justification::centredLeft, false);
        g.drawText("随机种子", 184, 218, 130, 16, juce::Justification::centredLeft, false);
        g.drawText("打磨时长（候选择优）", 346, 218, 210, 16, juce::Justification::centredLeft, false);
    }

    void GeneratorDialog::startGenerate()
    {
        if (busy) return;
        busy = true;
        genBtn.setEnabled(false);
        progress = 0.0;
        statusLabel.setText("正在生成五轨分轨…", juce::dontSendNotification);
        ComposeRequest req;
        req.prompt = promptEditor.getText();
        const char* styles[] = { "lofi", "synthwave", "house", "ambient", "cinematic", "pop" };
        req.style = styles[juce::jlimit(0, 5, styleCombo.getSelectedId() - 1)];
        req.key = keyCombo.getText();
        req.bpm = bpmSlider.getValue();
        req.bars = juce::jmax(4, barsCombo.getSelectedId());
        req.seed = (int)seedSlider.getValue();
        const int qid = qualityCombo.getSelectedId();
        req.budgetMs = qid == 1 ? 700 : (qid == 3 ? 3500 : 1800);
        if (req.seed == 0) req.seed = juce::Random::getSystemRandom().nextInt(90000) + 1;
        auto flag = alive;
        juce::Component::SafePointer<GeneratorDialog> safe(this);
        std::thread([req, flag, safe]() mutable
        {
            ComposeResult res = composeLocalMusic(req, 48000, [flag, safe](float p, const juce::String& msg)
            {
                if (!flag->load() || safe == nullptr) return;
                juce::MessageManager::callAsync([safe, p, msg]()
                {
                    if (safe == nullptr) return;
                    safe->progress = p;
                    safe->statusLabel.setText(msg, juce::dontSendNotification);
                });
            });
            if (!flag->load()) return;
            juce::MessageManager::callAsync([safe, res = std::move(res), flag]() mutable
            {
                if (!flag->load() || safe == nullptr) return;
                safe->busy = false;
                safe->genBtn.setEnabled(true);
                if (res.ok && !res.stems.empty())
                {
                    safe->progress = 1.0;
                    safe->statusLabel.setText("生成完成：《" + res.title + "》 · " + juce::String((int)res.stems.size()) + " 条分轨已加入工程", juce::dontSendNotification);
                    if (safe->onStatus) safe->onStatus("AI 创作完成：" + res.title);
                    if (safe->onDone) safe->onDone(std::move(res));
                    closeDialogFor(safe);
                }
                else
                {
                    safe->statusLabel.setText("生成失败：" + (res.message.isNotEmpty() ? res.message : "未知错误"), juce::dontSendNotification);
                }
            });
        }).detach();
    }

    // ============================================================================
    // SplitDialog
    // ============================================================================
    SplitDialog::SplitDialog(ProjectStore& s, NeuralProcessor& n, Project& p, int defaultTrack)
        : store(s), neural(n), project(p), alive(std::make_shared<std::atomic<bool>>(true))
    {
        setOpaque(true);
        for (int i = 0; i < (int)project.tracks.size(); ++i)
        {
            auto& t = project.tracks[(size_t)i];
            bool hasAudio = false;
            for (auto& c : t.clips) if (c.kind == "audio" && c.assetId.isNotEmpty()) hasAudio = true;
            if (!hasAudio) continue;
            trackIndices.push_back(i);
            trackCombo.addItem(t.name + "（" + roleLabel(t.role) + "）", i + 1);
            if (i == defaultTrack) trackCombo.setSelectedId(i + 1, juce::dontSendNotification);
        }
        if (trackCombo.getSelectedId() == 0 && trackCombo.getNumItems() > 0) trackCombo.setSelectedId(trackCombo.getItemId(0), juce::dontSendNotification);
        addAndMakeVisible(trackCombo);
        keepOriginalBtn.setToggleState(true, juce::dontSendNotification);
        addAndMakeVisible(keepOriginalBtn);
        runBtn.setColour(juce::TextButton::buttonColourId, accent2().withAlpha(0.6f));
        runBtn.setColour(juce::TextButton::textColourOffId, text());
        runBtn.onClick = [this] { startSplit(); };
        addAndMakeVisible(runBtn);
        progressBar.setPercentageDisplay(true);
        addAndMakeVisible(progressBar);
        statusLabel.setColour(juce::Label::textColourId, dim());
        statusLabel.setFont(font(11.5f));
        addAndMakeVisible(statusLabel);
        if (trackIndices.empty())
        {
            runBtn.setEnabled(false);
            statusLabel.setText("当前工程没有可拆轨的音频轨道 —— 请先导入音频，或用「AI 创作」生成分轨。", juce::dontSendNotification);
        }
        else if (!neural.hasDemucsModel())
        {
            runBtn.setEnabled(false);
            statusLabel.setText("未找到 HT-Demucs 模型（models/htdemucs_fp16weights.onnx）", juce::dontSendNotification);
        }
        else statusLabel.setText("模型已就绪：HT-Demucs（MIT）· 44.1kHz 立体声 · 25% overlap-add 长音频推理", juce::dontSendNotification);
    }

    void SplitDialog::resized()
    {
        const int w = getWidth();
        trackCombo.setBounds(16, 84, w - 32, 28);
        keepOriginalBtn.setBounds(16, 120, w - 32, 24);
        runBtn.setBounds(16, 216, 236, 34);
        progressBar.setBounds(16, 260, w - 32, 20);
        statusLabel.setBounds(16, 288, w - 32, 26);
    }

    void SplitDialog::paint(juce::Graphics& g)
    {
        g.fillAll(panel());
        g.setColour(text());
        g.setFont(font(16.0f, true));
        g.drawText("智能拆轨 · HT-Demucs 神经网络", 16, 10, getWidth() - 32, 28, juce::Justification::centredLeft, false);
        g.setColour(dim());
        g.setFont(font(11.0f));
        g.drawFittedText("原生 C++ / ONNX Runtime 本地推理，不依赖 Python 或浏览器。输出 4 条独立分轨：鼓组、贝斯、其他（和声/旋律）、人声。\n长音频自动按 7.8 秒窗口 + 25% 重叠三角窗拼接。", 16, 36, getWidth() - 32, 44, juce::Justification::topLeft, 2);
        g.setColour(dim());
        g.drawText("选择要拆分的源轨道（音频）", 16, 64, 300, 18, juce::Justification::centredLeft, false);
    }

    void SplitDialog::startSplit()
    {
        if (busy) return;
        const int trackId = trackCombo.getSelectedId();
        const int ti = trackIndices.empty() ? -1 : trackId - 1;
        if (ti < 0 || ti >= (int)project.tracks.size()) return;
        juce::String assetId;
        for (auto& c : project.tracks[(size_t)ti].clips)
            if (c.kind == "audio" && c.assetId.isNotEmpty() && store.getAssetFile(c.assetId).existsAsFile()) { assetId = c.assetId; break; }
        if (assetId.isEmpty()) { statusLabel.setText("该轨道没有可用的音频素材", juce::dontSendNotification); return; }
        const bool keep = keepOriginalBtn.getToggleState();
        busy = true;
        runBtn.setEnabled(false);
        progress = 0.0;
        statusLabel.setText("正在加载音频并启动 HT-Demucs 推理（长音频可能需要 1–3 分钟）…", juce::dontSendNotification);
        auto flag = alive;
        juce::Component::SafePointer<SplitDialog> safe(this);
        std::thread([storePtr = &store, neuralPtr = &neural, assetId, ti, keep, flag, safe]() mutable
        {
            juce::AudioBuffer<float> input;
            int sr = 44100;
            SplitResult result;
            result.sourceTrackIndex = ti;
            result.keepOriginal = keep;
            if (!loadAssetAudio(*storePtr, assetId, input, sr))
            {
                result.error = "无法读取源音频素材文件";
            }
            else
            {
                std::map<juce::String, juce::AudioBuffer<float>> stems;
                const bool ok = neuralPtr->separateStems(input, sr, stems, [flag, safe](float p, const juce::String& msg)
                {
                    if (!flag->load() || safe == nullptr) return;
                    juce::MessageManager::callAsync([safe, p, msg]()
                    {
                        if (safe == nullptr) return;
                        safe->progress = p;
                        safe->statusLabel.setText(msg, juce::dontSendNotification);
                    });
                }, result.error);
                if (ok)
                {
                    const std::pair<const char*, const char*> order[] = { { "drums", "鼓组" }, { "bass", "贝斯" }, { "other", "其他" }, { "vocals", "人声" } };
                    for (auto& kv : order)
                    {
                        auto it = stems.find(kv.first);
                        if (it == stems.end() || it->second.getNumSamples() <= 0) continue;
                        float mx = it->second.getMagnitude(0, it->second.getNumSamples());
                        if (mx < 1.0e-4f) continue;
                        StemOutput s;
                        s.role = kv.first;
                        s.name = kv.second;
                        s.buffer = std::move(it->second);
                        s.sampleRate = 44100;
                        result.stems.push_back(std::move(s));
                    }
                    result.ok = !result.stems.empty();
                    if (!result.ok) result.error = "分离结果为空或接近静音";
                }
            }
            if (!flag->load()) return;
            juce::MessageManager::callAsync([safe, result = std::move(result), flag]() mutable
            {
                if (!flag->load() || safe == nullptr) return;
                safe->busy = false;
                safe->runBtn.setEnabled(true);
                if (result.ok)
                {
                    safe->progress = 1.0;
                    safe->statusLabel.setText("拆轨完成：生成 " + juce::String((int)result.stems.size()) + " 条分轨", juce::dontSendNotification);
                    if (safe->onStatus) safe->onStatus("HT-Demucs 拆轨完成：" + juce::String((int)result.stems.size()) + " 条分轨");
                    if (safe->onFinished) safe->onFinished(std::move(result));
                    closeDialogFor(safe);
                }
                else
                {
                    safe->statusLabel.setText("拆轨失败：" + (result.error.isNotEmpty() ? result.error : "未知错误"), juce::dontSendNotification);
                }
            });
        }).detach();
    }

    // ============================================================================
    // TranscribeDialog
    // ============================================================================
    TranscribeDialog::TranscribeDialog(ProjectStore& s, NeuralProcessor& n, Project& p, int defaultTrack)
        : store(s), neural(n), project(p), alive(std::make_shared<std::atomic<bool>>(true))
    {
        setOpaque(true);
        for (int i = 0; i < (int)project.tracks.size(); ++i)
        {
            auto& t = project.tracks[(size_t)i];
            bool hasAudio = false;
            for (auto& c : t.clips) if (c.kind == "audio" && c.assetId.isNotEmpty()) hasAudio = true;
            if (!hasAudio) continue;
            trackIndices.push_back(i);
            const bool drums = roleGroupName(t.role) == "drums";
            trackCombo.addItem(t.name + "（" + roleLabel(t.role) + (drums ? " · 鼓组专用算法" : " · Basic Pitch") + "）", i + 1);
            if (i == defaultTrack) trackCombo.setSelectedId(i + 1, juce::dontSendNotification);
        }
        if (trackCombo.getSelectedId() == 0 && trackCombo.getNumItems() > 0) trackCombo.setSelectedId(trackCombo.getItemId(0), juce::dontSendNotification);
        addAndMakeVisible(trackCombo);
        quantizeBtn.setToggleState(true, juce::dontSendNotification);
        addAndMakeVisible(quantizeBtn);
        runBtn.setColour(juce::TextButton::buttonColourId, accent().withAlpha(0.6f));
        runBtn.setColour(juce::TextButton::textColourOffId, text());
        runBtn.onClick = [this] { startTranscribe(); };
        addAndMakeVisible(runBtn);
        progressBar.setPercentageDisplay(true);
        addAndMakeVisible(progressBar);
        statusLabel.setColour(juce::Label::textColourId, dim());
        statusLabel.setFont(font(11.5f));
        addAndMakeVisible(statusLabel);
        if (trackIndices.empty())
        {
            runBtn.setEnabled(false);
            statusLabel.setText("没有可转 MIDI 的音频轨道 —— 请先导入音频、AI 创作或先做智能拆轨。", juce::dontSendNotification);
        }
        else if (!neural.hasBasicPitchModel())
        {
            runBtn.setEnabled(false);
            statusLabel.setText("未找到 Basic Pitch 模型（models/nmp.onnx）", juce::dontSendNotification);
        }
        else statusLabel.setText("模型已就绪：Spotify Basic Pitch（Apache-2.0）· 复音音高识别；鼓组轨自动改用频段起音识别", juce::dontSendNotification);
    }

    void TranscribeDialog::resized()
    {
        const int w = getWidth();
        trackCombo.setBounds(16, 84, w - 32, 28);
        quantizeBtn.setBounds(16, 120, w - 32, 24);
        runBtn.setBounds(16, 196, 236, 34);
        progressBar.setBounds(16, 240, w - 32, 20);
        statusLabel.setBounds(16, 268, w - 32, 26);
    }

    void TranscribeDialog::paint(juce::Graphics& g)
    {
        g.fillAll(panel());
        g.setColour(text());
        g.setFont(font(16.0f, true));
        g.drawText("转 MIDI · 神经网络音高识别", 16, 10, getWidth() - 32, 28, juce::Justification::centredLeft, false);
        g.setColour(dim());
        g.setFont(font(11.0f));
        g.drawFittedText("选中分轨（或任意音频轨）后可单独转成 MIDI 轨，在钢琴卷帘里直接改音符。\n人声 / 贝斯 / 和声 / 旋律使用 Basic Pitch 复音转写；鼓组使用底鼓(36) / 军鼓(38) / 踩镲(42) 三通道起音识别。", 16, 36, getWidth() - 32, 44, juce::Justification::topLeft, 2);
        g.setColour(dim());
        g.drawText("选择要转 MIDI 的源轨道", 16, 64, 300, 18, juce::Justification::centredLeft, false);
    }

    void TranscribeDialog::startTranscribe()
    {
        if (busy) return;
        const int trackId = trackCombo.getSelectedId();
        const int ti = trackId > 0 ? trackId - 1 : -1;
        if (ti < 0 || ti >= (int)project.tracks.size()) return;
        const auto& t = project.tracks[(size_t)ti];
        juce::String assetId;
        double offsetSec = 0.0, durSec = 0.0;
        for (auto& c : t.clips)
            if (c.kind == "audio" && c.assetId.isNotEmpty() && store.getAssetFile(c.assetId).existsAsFile())
            {
                assetId = c.assetId; offsetSec = c.offsetSec; durSec = c.durationSec; break;
            }
        if (assetId.isEmpty()) { statusLabel.setText("该轨道没有可用音频素材", juce::dontSendNotification); return; }
        const bool drums = roleGroupName(t.role) == "drums";
        const bool quantize = quantizeBtn.getToggleState();
        const double bpm = project.bpm;
        const auto role = t.role;
        const auto trackName = t.name;
        busy = true;
        runBtn.setEnabled(false);
        progress = 0.0;
        statusLabel.setText("正在加载音频并运行推理…", juce::dontSendNotification);
        auto flag = alive;
        juce::Component::SafePointer<TranscribeDialog> safe(this);
        std::thread([storePtr = &store, neuralPtr = &neural, assetId, offsetSec, durSec, drums, quantize, bpm, role, trackName, ti, flag, safe]() mutable
        {
            TranscribeResult result;
            result.sourceTrackIndex = ti;
            result.trackName = trackName;
            result.role = role;
            result.bpm = bpm;
            result.quantize = quantize;
            result.drumsMode = drums;
            juce::AudioBuffer<float> input;
            int sr = 44100;
            if (!loadAssetAudio(*storePtr, assetId, input, sr))
            {
                result.error = "无法读取源音频素材";
            }
            else
            {
                // 根据片段 offset / duration 裁剪
                juce::AudioBuffer<float> slice;
                const int startS = (int)juce::jlimit(0.0, (double)juce::jmax(0, input.getNumSamples() - 1), offsetSec * sr);
                int lenS = durSec > 0.0 ? (int)(durSec * sr) : input.getNumSamples() - startS;
                lenS = juce::jlimit(1, input.getNumSamples() - startS, lenS);
                slice.setSize(input.getNumChannels(), lenS);
                for (int ch = 0; ch < input.getNumChannels(); ++ch)
                    slice.copyFrom(ch, 0, input, ch, startS, lenS);
                if (drums)
                {
                    if (flag->load() && safe != nullptr)
                        juce::MessageManager::callAsync([safe, flag]() { if (flag->load() && safe != nullptr) { safe->progress = 0.25; safe->statusLabel.setText("鼓组起音识别中（底鼓 / 军鼓 / 踩镲）…", juce::dontSendNotification); } });
                    neuralPtr->transcribeDrums(slice, sr, bpm, result.notes);
                    result.ok = true;
                }
                else
                {
                    juce::String err;
                    result.ok = neuralPtr->transcribeBasicPitch(slice, sr, bpm, result.notes, 36, 100, quantize,
                        [flag, safe](float p, const juce::String& msg)
                        {
                            if (!flag->load() || safe == nullptr) return;
                            juce::MessageManager::callAsync([safe, p, msg]()
                            {
                                if (safe == nullptr) return;
                                safe->progress = p;
                                safe->statusLabel.setText(msg, juce::dontSendNotification);
                            });
                        }, err);
                    if (!result.ok) result.error = err.isNotEmpty() ? err : "Basic Pitch 推理失败";
                }
                if (result.ok && result.notes.empty()) { result.ok = false; result.error = "没有识别到音符（该轨可能静音或缺乏清晰音高）"; }
            }
            if (!flag->load()) return;
            juce::MessageManager::callAsync([safe, result = std::move(result), flag]() mutable
            {
                if (!flag->load() || safe == nullptr) return;
                safe->busy = false;
                safe->runBtn.setEnabled(true);
                if (result.ok)
                {
                    safe->progress = 1.0;
                    safe->statusLabel.setText("转 MIDI 完成：" + juce::String((int)result.notes.size()) + " 个音符", juce::dontSendNotification);
                    if (safe->onStatus) safe->onStatus("转 MIDI 完成：" + result.trackName + " → " + juce::String((int)result.notes.size()) + " 音符");
                    if (safe->onFinished) safe->onFinished(std::move(result));
                    closeDialogFor(safe);
                }
                else
                {
                    safe->statusLabel.setText("转 MIDI 失败：" + (result.error.isNotEmpty() ? result.error : "未知错误"), juce::dontSendNotification);
                }
            });
        }).detach();
    }

    // ============================================================================
    // ExportDialog
    // ============================================================================
    ExportDialog::ExportDialog(ProjectStore& s, AudioEngine& e, Project& p) : store(s), engine(e), project(p), alive(std::make_shared<std::atomic<bool>>(true))
    {
        setOpaque(true);
        formatCombo.addItem("WAV · 24-bit PCM（无损）", 1);
        formatCombo.addItem("WAV · 16-bit PCM", 2);
        formatCombo.addItem("FLAC · 24-bit（无损压缩）", 3);
        formatCombo.setSelectedId(1, juce::dontSendNotification);
        addAndMakeVisible(formatCombo);
        stemsBtn.setToggleState(true, juce::dontSendNotification);
        addAndMakeVisible(stemsBtn);
        midiBtn.setToggleState(true, juce::dontSendNotification);
        addAndMakeVisible(midiBtn);
        exportBtn.setColour(juce::TextButton::buttonColourId, accent().withAlpha(0.6f));
        exportBtn.setColour(juce::TextButton::textColourOffId, text());
        exportBtn.onClick = [this] { startExport(); };
        addAndMakeVisible(exportBtn);
        openFolderBtn.setColour(juce::TextButton::buttonColourId, panel3());
        openFolderBtn.setColour(juce::TextButton::textColourOffId, text());
        openFolderBtn.setEnabled(false);
        openFolderBtn.onClick = [this] { if (outDir.exists()) outDir.startAsProcess(); };
        addAndMakeVisible(openFolderBtn);
        progressBar.setPercentageDisplay(true);
        addAndMakeVisible(progressBar);
        statusLabel.setColour(juce::Label::textColourId, dim());
        statusLabel.setFont(font(11.5f));
        addAndMakeVisible(statusLabel);
        statusLabel.setText("导出目录：" + store.exportsDir().getFullPathName(), juce::dontSendNotification);
    }

    void ExportDialog::resized()
    {
        const int w = getWidth();
        formatCombo.setBounds(16, 70, w - 32, 28);
        stemsBtn.setBounds(16, 112, w - 32, 24);
        midiBtn.setBounds(16, 142, w - 32, 24);
        exportBtn.setBounds(16, 194, 160, 34);
        openFolderBtn.setBounds(186, 194, 128, 34);
        progressBar.setBounds(16, 244, w - 32, 20);
        statusLabel.setBounds(16, 272, w - 32, 46);
    }

    void ExportDialog::paint(juce::Graphics& g)
    {
        g.fillAll(panel());
        g.setColour(text());
        g.setFont(font(16.0f, true));
        g.drawText("导出 · 母带 / 分轨 / MIDI", 16, 10, getWidth() - 32, 28, juce::Justification::centredLeft, false);
        g.setColour(dim());
        g.setFont(font(11.0f));
        g.drawFittedText("使用当前工程的实时引擎做离线渲染（包含实时效果器与 VST3 插件、发送混响/延迟、AI 偏移、主输出处理）。", 16, 36, getWidth() - 32, 30, juce::Justification::topLeft, 2);
        g.drawText("主输出格式", 16, 52, 200, 16, juce::Justification::centredLeft, false);
    }

    void ExportDialog::startExport()
    {
        if (busy) return;
        busy = true;
        exportBtn.setEnabled(false);
        openFolderBtn.setEnabled(false);
        progress = 0.0;
        const auto safeName = juce::File::createLegalFileName(project.name.isNotEmpty() ? project.name : "ShengLan");
        const auto stamp = juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S");
        outDir = store.exportsDir().getChildFile(safeName + "_" + stamp);
        outDir.createDirectory();
        const int fmt = formatCombo.getSelectedId();
        const bool flac = fmt == 3;
        const int bits = fmt == 2 ? 16 : 24;
        const bool doStems = stemsBtn.getToggleState();
        const bool doMidi = midiBtn.getToggleState();
        auto copy = std::make_shared<Project>(project);
        auto flag = alive;
        juce::Component::SafePointer<ExportDialog> safe(this);
        statusLabel.setText("正在离线导出 → " + outDir.getFullPathName(), juce::dontSendNotification);
        std::thread([enginePtr = &engine, copy, outDirLocal = outDir, flac, bits, doStems, doMidi, flag, safe]() mutable
        {
            juce::String err, summary;
            bool ok = true;
            const double endBeats = Exporter::projectEndBeats(*copy);
            if (flag->load() && safe != nullptr)
                juce::MessageManager::callAsync([safe, flag]() { if (flag->load() && safe != nullptr) { safe->progress = 0.02; safe->statusLabel.setText("正在离线渲染主输出…", juce::dontSendNotification); } });
            auto master = enginePtr->renderOffline(0.0, endBeats, false, -1, true, [flag, safe](float p)
            {
                if (!flag->load() || safe == nullptr) return;
                juce::MessageManager::callAsync([safe, p]() { if (safe != nullptr) safe->progress = 0.02 + (double)p * 0.5; });
            });
            if (master.getNumSamples() <= 0)
            {
                ok = false; err = "主输出离线渲染为空";
            }
            else
            {
                const auto masterFile = outDirLocal.getChildFile("master." + juce::String(flac ? "flac" : "wav"));
                if (!Exporter::writeAudioFile(masterFile, master, (int)enginePtr->currentSampleRate(), flac, bits, &err)) ok = false;
                else summary << "master." << (flac ? "flac" : "wav");
            }
            if (ok && doStems)
            {
                if (flag->load() && safe != nullptr)
                    juce::MessageManager::callAsync([safe, flag]() { if (flag->load() && safe != nullptr) { safe->statusLabel.setText("正在离线渲染分轨…", juce::dontSendNotification); } });
                const auto stemsDir = outDirLocal.getChildFile("stems");
                juce::String serr;
                const bool sok = Exporter::exportStemsToDirectory(stemsDir, *copy, *enginePtr, false, serr, [flag, safe](float p, const juce::String&)
                {
                    if (!flag->load() || safe == nullptr) return;
                    juce::MessageManager::callAsync([safe, p]() { if (safe != nullptr) safe->progress = 0.54 + (double)p * 0.36; });
                });
                if (sok) summary << " + 分轨";
                else { ok = false; err = serr; }
            }
            if (ok && doMidi)
            {
                const auto midiFile = outDirLocal.getChildFile("project.mid");
                juce::String merr;
                if (Exporter::writeMidiFile(midiFile, *copy, &merr)) summary << " + project.mid";
                else if (merr.containsIgnoreCase("没有可导出")) summary << "（无 MIDI 轨）";
                else { ok = false; err = merr; }
            }
            if (!flag->load()) return;
            juce::MessageManager::callAsync([safe, ok, err, summary, flag]()
            {
                if (!flag->load() || safe == nullptr) return;
                safe->busy = false;
                safe->exportBtn.setEnabled(true);
                safe->openFolderBtn.setEnabled(true);
                safe->progress = ok ? 1.0 : 0.0;
                if (ok)
                {
                    safe->statusLabel.setText("导出完成：" + summary + "\n" + safe->outDir.getFullPathName(), juce::dontSendNotification);
                    if (safe->onStatus) safe->onStatus("导出完成：" + summary);
                }
                else
                {
                    safe->statusLabel.setText("导出失败：" + err, juce::dontSendNotification);
                    if (safe->onStatus) safe->onStatus("导出失败：" + err);
                }
            });
        }).detach();
    }
}
