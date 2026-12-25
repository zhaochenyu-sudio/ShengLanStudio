#include "DeviceChain.h"

namespace sl::ui
{
    namespace
    {
        class EmbeddedBuiltinEditor : public juce::Component
        {
        public:
            EmbeddedBuiltinEditor(const juce::String& type, const std::map<juce::String, double>& params,
                                  std::function<void(int, double)> onValue)
            {
                const auto names = FxDefaults::paramNames(type);
                const auto ranges = FxDefaults::paramRanges(type);
                const int n = names.size();
                const int cols = juce::jmax(1, juce::jmin(n, 4));
                for (int i = 0; i < n; ++i)
                {
                    auto* lab = new juce::Label();
                    lab->setText(names[(size_t)i], juce::dontSendNotification);
                    lab->setFont(font(10.5f));
                    lab->setColour(juce::Label::textColourId, dim());
                    lab->setJustificationType(juce::Justification::centredLeft);
                    addAndMakeVisible(lab);
                    labels.add(lab);

                    auto* sl = new juce::Slider(juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight);
                    if (i * 2 + 1 < ranges.size())
                    {
                        sl->setRange(ranges[i * 2], ranges[i * 2 + 1], 0.0);
                    }
                    else sl->setRange(0.0, 1.0, 0.0);
                    double v = 0.0;
                    auto it = params.find("p" + juce::String(i));
                    if (it != params.end()) v = it->second;
                    sl->setValue(v, juce::dontSendNotification);
                    sl->setTextBoxStyle(juce::Slider::TextBoxRight, false, 56, 18);
                    sl->setColour(juce::Slider::trackColourId, accent());
                    sl->setColour(juce::Slider::textBoxTextColourId, text());
                    sl->setColour(juce::Slider::textBoxBackgroundColourId, panel2());
                    sl->setColour(juce::Slider::textBoxOutlineColourId, stroke());
                    sl->onValueChange = [sl, i, onValue]() { if (onValue) onValue(i, sl->getValue()); };
                    addAndMakeVisible(sl);
                    sliders.add(sl);
                }
                juce::ignoreUnused(cols);
            }

            void resized() override
            {
                const int n = labels.size();
                auto area = getLocalBounds().reduced(8, 4);
                if (n == 0) return;
                const int rows = 2;
                const int perCol = (n + rows - 1) / rows;
                const int colW = juce::jmax(150, area.getWidth() / juce::jmin(4, juce::jmax(1, (n + 1) / 2)));
                int idx = 0;
                for (int c = 0; c < 4 && idx < n; ++c)
                {
                    for (int r = 0; r < rows && idx < n; ++r, ++idx)
                    {
                        auto cell = juce::Rectangle<int>(area.getX() + c * colW, area.getY() + r * (area.getHeight() / rows),
                                                         colW - 8, area.getHeight() / rows);
                        auto top = cell.removeFromTop(15);
                        labels[idx]->setBounds(top);
                        sliders[idx]->setBounds(cell.withTrimmedTop(1));
                    }
                }
            }

            juce::OwnedArray<juce::Label> labels;
            juce::OwnedArray<juce::Slider> sliders;
        };
    }

    DeviceChainPanel::DeviceChainPanel(AudioEngine& eng, VstHost& host) : engine(eng), vst(host)
    {
        setOpaque(true);
        auto styleBtn = [this](juce::TextButton& b, juce::Colour on = accent().withAlpha(0.4f))
        {
            b.setColour(juce::TextButton::buttonColourId, panel2());
            b.setColour(juce::TextButton::buttonOnColourId, on);
            b.setColour(juce::TextButton::textColourOffId, text());
            b.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
            addAndMakeVisible(b);
        };
        styleBtn(addEffectBtn);
        styleBtn(addInstBtn, accent2().withAlpha(0.45f));
        styleBtn(masterBtn);
        styleBtn(windowBtn);

        addEffectBtn.setTooltip("为当前轨道添加 VST3 效果器 / 内置效果器");
        addInstBtn.setTooltip("为当前 MIDI 轨添加 VST3 音色插件（合成器 / 采样器）");
        masterBtn.setTooltip("切换到主输出设备链");
        windowBtn.setTooltip("将当前设备映射到独立插件窗口");

        addEffectBtn.onClick = [this] { if (onRequestAddEffect) onRequestAddEffect(); };
        addInstBtn.onClick = [this] { if (onRequestAddInstrument) onRequestAddInstrument(); };
        masterBtn.onClick = [this] { setMasterMode(!masterMode); };
        windowBtn.onClick = [this] { openActiveInWindow(); };

        addAndMakeVisible(editorViewport);
        editorViewport.setScrollBarsShown(true, true);
        editorViewport.setViewedComponent(&editorHolder, false);
        editorViewport.setVisible(false);
    }

    DeviceChainPanel::~DeviceChainPanel()
    {
        releaseEmbeddedEditor();
    }

    void DeviceChainPanel::setProject(Project* p, int trackIndex)
    {
        project = p;
        selectedTrack = trackIndex;
        if (project == nullptr || selectedTrack < 0 || selectedTrack >= (int)project->tracks.size())
            if (!masterMode) selectedTrack = -1;
        addInstBtn.setEnabled(!masterMode && project != nullptr && selectedTrack >= 0 && selectedTrack < (int)project->tracks.size()
                              && project->tracks[(size_t)selectedTrack].kind == "midi");
        rebuildSlotList();
        activeTrackId = (project != nullptr && selectedTrack >= 0 && selectedTrack < (int)project->tracks.size())
                            ? project->tracks[(size_t)selectedTrack].id : juce::String();
        activeMasterIndex = -1;
        activeId.clear();
        activeIsInstrument = false;
        releaseEmbeddedEditor();
        if (!slots.empty())
        {
            SlotRef s = slots.front();
            activeId = s.id;
            activeIsInstrument = s.isInstrument;
            if (s.placeholder) showPlaceholderHint(s);
            else if (s.subtitle.startsWith("内置")) showBuiltinForSlot(s);
            else { editorHint = "点击设备块打开插件界面（小界面内嵌底部 · 大界面独立窗口）"; }
        }
        else editorHint = "此轨道还没有设备";
        resized();
        repaint();
    }

    void DeviceChainPanel::setMasterMode(bool master)
    {
        if (masterMode == master) return;
        masterMode = master;
        masterBtn.setToggleState(masterMode, juce::dontSendNotification);
        addInstBtn.setEnabled(!masterMode && project != nullptr && selectedTrack >= 0 && selectedTrack < (int)project->tracks.size()
                              && project->tracks[(size_t)selectedTrack].kind == "midi");
        rebuildSlotList();
        activeId.clear();
        activeIsInstrument = false;
        releaseEmbeddedEditor();
        if (!slots.empty())
        {
            SlotRef s = slots.front();
            activeId = s.id;
            activeIsInstrument = s.isInstrument;
            if (s.placeholder) showPlaceholderHint(s);
            else if (s.subtitle.startsWith("内置")) showBuiltinForSlot(s);
            else editorHint = "点击设备块打开插件界面（主输出链）";
        }
        else editorHint = master ? "主输出还没有效果器" : "此轨道还没有设备";
        resized();
        repaint();
    }

    void DeviceChainPanel::rebuildSlotList()
    {
        slots.clear();
        if (project == nullptr) return;
        auto makeInfo = [](const EffectSlot& s, bool inst, int idx, bool isMaster)
        {
            SlotRef r;
            r.id = s.id;
            r.isInstrument = inst;
            r.slotIndex = idx;
            r.placeholder = s.placeholder || s.type == "placeholder";
            r.bypass = s.bypass;
            if (r.placeholder)
            {
                r.title = s.pluginName.isNotEmpty() ? s.pluginName : juce::String("Live 占位设备");
                r.subtitle = "LIVE 占位 · 无音频处理";
            }
            else if (s.type.startsWithIgnoreCase("vst"))
            {
                r.title = s.pluginName.isNotEmpty() ? s.pluginName : s.type;
                r.subtitle = (inst ? "VST3 音色" : "VST3 效果");
            }
            else
            {
                r.title = FxDefaults::displayName(s.type);
                r.subtitle = "内置 · " + s.type;
            }
            if (isMaster) r.subtitle = "主输出 · " + r.subtitle;
            return r;
        };
        if (masterMode)
        {
            for (int i = 0; i < (int)project->masterFx.size(); ++i)
                slots.push_back(makeInfo(project->masterFx[(size_t)i], false, i, true));
            return;
        }
        if (selectedTrack < 0 || selectedTrack >= (int)project->tracks.size()) return;
        const auto& t = project->tracks[(size_t)selectedTrack];
        if (!t.instruments.empty())
            slots.push_back(makeInfo(t.instruments[0], true, 0, false));
        for (int i = 0; i < (int)t.inserts.size(); ++i)
            slots.push_back(makeInfo(t.inserts[(size_t)i], false, i, false));
    }

    void DeviceChainPanel::refresh()
    {
        rebuildSlotList();
        addInstBtn.setEnabled(!masterMode && selectedTrack >= 0 && selectedTrack < (int)(project ? project->tracks.size() : 0)
                              && project->tracks[(size_t)selectedTrack].kind == "midi");
        masterBtn.setToggleState(masterMode, juce::dontSendNotification);
        bool activeStillExists = false;
        for (auto& s : slots) if (s.id == activeId && s.isInstrument == activeIsInstrument) { activeStillExists = true; break; }
        if (!activeStillExists)
        {
            releaseEmbeddedEditor();
            activeId.clear();
            activeIsInstrument = false;
            if (!slots.empty())
            {
                activeId = slots.front().id;
                activeIsInstrument = slots.front().isInstrument;
                if (slots.front().placeholder) showPlaceholderHint(slots.front());
                else if (slots.front().subtitle.startsWith("内置")) showBuiltinForSlot(slots.front());
                else editorHint = "点击设备块打开插件界面";
            }
            else
            {
                editorHint = masterMode ? "主输出还没有效果器" : "此轨道还没有设备";
            }
        }
        resized();
        repaint();
    }

    DeviceChainPanel::SlotRef* DeviceChainPanel::findSlot(const juce::String& id, bool isInst)
    {
        for (auto& s : slots) if (s.id == id && s.isInstrument == isInst) return &s;
        return nullptr;
    }

    DeviceChainPanel::SlotRef* DeviceChainPanel::activeSlot()
    {
        return findSlot(activeId, activeIsInstrument);
    }

    EffectSlot* DeviceChainPanel::resolveSlot(const SlotRef& s) const
    {
        if (project == nullptr) return nullptr;
        if (masterMode)
        {
            if (s.slotIndex >= 0 && s.slotIndex < (int)project->masterFx.size()) return &project->masterFx[(size_t)s.slotIndex];
            return nullptr;
        }
        if (selectedTrack < 0 || selectedTrack >= (int)project->tracks.size()) return nullptr;
        auto& t = project->tracks[(size_t)selectedTrack];
        if (s.isInstrument) return t.instruments.empty() ? nullptr : &t.instruments[0];
        if (s.slotIndex >= 0 && s.slotIndex < (int)t.inserts.size()) return &t.inserts[(size_t)s.slotIndex];
        return nullptr;
    }

    juce::AudioPluginInstance* DeviceChainPanel::resolvePlugin(const SlotRef& s) const
    {
        if (masterMode) return engine.getFxPlugin("master", s.slotIndex, false);
        if (selectedTrack < 0 || selectedTrack >= (int)(project ? project->tracks.size() : 0)) return nullptr;
        return engine.getFxPlugin(project->tracks[(size_t)selectedTrack].id, s.slotIndex, s.isInstrument);
    }

    void DeviceChainPanel::releaseEmbeddedEditor()
    {
        // 嵌入的 VST 编辑器由插件实例持有；切回独立窗口/重建引擎前必须销毁，
        // 这样插件会收到 editorBeingDeleted 回调并清空 activeEditor，避免悬挂或双删。
        if (embeddedEditor != nullptr)
        {
            auto* ed = embeddedEditor;
            embeddedEditor = nullptr;
            if (ed->getParentComponent() != nullptr) ed->getParentComponent()->removeChildComponent(ed);
            delete ed;
        }
        editorHolder.removeAllChildren();
        builtinEditor.reset();
        editorViewport.setVisible(false);
    }

    void DeviceChainPanel::prepareForEngineRebuild()
    {
        releaseEmbeddedEditor();
        editorHint = "引擎正在重建设备链…";
        repaint();
    }

    void DeviceChainPanel::showPlaceholderHint(const SlotRef& s)
    {
        editorHint = "「" + s.title + "」是 Live 导入的占位设备，仅用于还原设备链结构，当前不参与声澜音频处理。";
    }

    void DeviceChainPanel::showBuiltinForSlot(const SlotRef& s)
    {
        auto* slot = resolveSlot(s);
        if (slot == nullptr) { editorHint = "效果槽不存在"; return; }
        releaseEmbeddedEditor();
        auto ed = std::make_unique<EmbeddedBuiltinEditor>(slot->type, slot->params,
            [this, id = s.id, isInst = s.isInstrument](int paramIndex, double value)
            {
                SlotRef* sr = findSlot(id, isInst);
                if (sr == nullptr) return;
                auto* sl = resolveSlot(*sr);
                if (sl == nullptr) return;
                sl->params["p" + juce::String(paramIndex)] = value;
                if (masterMode) engine.setMasterBuiltinParam(sr->slotIndex, paramIndex, value);
                else if (selectedTrack >= 0 && selectedTrack < (int)project->tracks.size())
                    engine.setBuiltinParam(project->tracks[(size_t)selectedTrack].id, sr->slotIndex, paramIndex, value, sr->isInstrument);
                if (onParamChanged) onParamChanged();
            });
        builtinEditor = std::move(ed);
        addAndMakeVisible(builtinEditor.get());
        editorHint.clear();
        resized();
        repaint();
    }

    void DeviceChainPanel::showForSlot(const SlotRef& s, bool forceWindow)
    {
        releaseEmbeddedEditor();
        editorHint.clear();
        if (s.placeholder) { showPlaceholderHint(s); repaint(); return; }
        auto* slot = resolveSlot(s);
        if (slot == nullptr) { editorHint = "设备槽不存在"; repaint(); return; }
        if (!slot->type.startsWithIgnoreCase("vst"))
        {
            showBuiltinForSlot(s);
            return;
        }
        auto* plugin = resolvePlugin(s);
        if (plugin == nullptr)
        {
            editorHint = "插件未加载或加载失败（不兼容 / 未授权 / 被隔离保护）：" + slot->pluginName;
            repaint();
            return;
        }
        const auto title = (slot->pluginName.isNotEmpty() ? slot->pluginName : juce::String("插件编辑器"))
                           + " — " + (masterMode ? juce::String("主输出") : project->tracks[(size_t)selectedTrack].name);
        if (vst.isEditorOpenExternally(plugin))
        {
            vst.openEditor(plugin, title);
            editorHint = "插件已在独立窗口中打开：" + slot->pluginName + "（关闭插件窗口后可再次点击设备块内嵌底部）";
            repaint();
            return;
        }
        auto* ed = plugin->createEditorIfNeeded();
        if (ed == nullptr)
        {
            editorHint = "此插件没有可用的图形界面（或仍在初始化）：" + slot->pluginName;
            repaint();
            return;
        }
        const int ew = juce::jmax(1, ed->getWidth());
        const int eh = juce::jmax(1, ed->getHeight());
        const bool small = (ew <= 760 && eh <= 520);
        if (!forceWindow && small)
        {
            if (ed->getParentComponent() != nullptr) ed->getParentComponent()->removeChildComponent(ed);
            editorHolder.removeAllChildren();
            editorHolder.addAndMakeVisible(ed);
            ed->setVisible(true);
            editorHolder.setSize(juce::jmax(ew, 100), juce::jmax(eh, 100));
            ed->setBounds(0, 0, ew, eh);
            embeddedEditor = ed;
            editorViewport.setVisible(true);
            editorViewport.setViewedComponent(&editorHolder, false);
            editorHint.clear();
        }
        else
        {
            if (forceWindow && ed->getParentComponent() != nullptr)
                ed->getParentComponent()->removeChildComponent(ed);
            vst.openEditorWith(plugin, ed, title);
            editorHint = "「" + slot->pluginName + "」界面为 " + juce::String(ew) + "×" + juce::String(eh)
                        + (forceWindow ? "，已映射到独立插件窗口" : "，尺寸较大，已自动映射到独立插件窗口");
        }
        resized();
        repaint();
    }

    void DeviceChainPanel::openSlot(const juce::String& slotId, bool isInstrument, bool forceWindow)
    {
        SlotRef* s = findSlot(slotId, isInstrument);
        if (s == nullptr) return;
        activeId = slotId;
        activeIsInstrument = isInstrument;
        showForSlot(*s, forceWindow);
    }

    void DeviceChainPanel::openActiveInWindow()
    {
        if (auto* s = activeSlot()) showForSlot(*s, true);
    }

    void DeviceChainPanel::notifyEdited()
    {
        refresh();
        if (onProjectEdited) onProjectEdited();
    }

    void DeviceChainPanel::toggleBypass(const SlotRef& s)
    {
        auto* sl = resolveSlot(s);
        if (sl == nullptr) return;
        sl->bypass = !sl->bypass;
        if (masterMode) engine.setFxBypass("master", s.slotIndex, sl->bypass, false);
        else if (selectedTrack >= 0 && selectedTrack < (int)project->tracks.size())
            engine.setFxBypass(project->tracks[(size_t)selectedTrack].id, s.slotIndex, sl->bypass, s.isInstrument);
        if (onStatus) onStatus(juce::String("已") + (sl->bypass ? "旁通" : "启用") + "「" + s.title + "」");
        refresh();
        if (onParamChanged) onParamChanged();
    }

    void DeviceChainPanel::removeSlot(const SlotRef& s)
    {
        if (project == nullptr) return;
        if (masterMode)
        {
            if (s.slotIndex >= 0 && s.slotIndex < (int)project->masterFx.size())
                project->masterFx.erase(project->masterFx.begin() + s.slotIndex);
        }
        else if (selectedTrack >= 0 && selectedTrack < (int)project->tracks.size())
        {
            auto& t = project->tracks[(size_t)selectedTrack];
            if (s.isInstrument) t.instruments.clear();
            else if (s.slotIndex >= 0 && s.slotIndex < (int)t.inserts.size()) t.inserts.erase(t.inserts.begin() + s.slotIndex);
        }
        releaseEmbeddedEditor();
        activeId.clear();
        activeIsInstrument = false;
        if (onStatus) onStatus("已移除设备：" + s.title);
        notifyEdited();
    }

    void DeviceChainPanel::moveSlot(const SlotRef& s, int delta)
    {
        if (project == nullptr || s.isInstrument) return;
        auto swapIn = [&](std::vector<EffectSlot>& v)
        {
            const int a = s.slotIndex, b = s.slotIndex + delta;
            if (a < 0 || a >= (int)v.size() || b < 0 || b >= (int)v.size()) return false;
            std::swap(v[(size_t)a], v[(size_t)b]);
            return true;
        };
        bool moved = false;
        if (masterMode) moved = swapIn(project->masterFx);
        else if (selectedTrack >= 0 && selectedTrack < (int)project->tracks.size()) moved = swapIn(project->tracks[(size_t)selectedTrack].inserts);
        if (moved && onStatus) onStatus("已调整设备顺序：" + s.title);
        if (moved) notifyEdited();
    }

    void DeviceChainPanel::popupSlotMenu(const SlotRef& s)
    {
        juce::PopupMenu m;
        m.addSectionHeader(s.title);
        m.addItem(1, s.placeholder ? "查看占位说明" : "在底部/插件窗口打开");
        m.addItem(2, "始终打开为独立窗口");
        m.addSeparator();
        m.addItem(3, s.bypass ? "启用设备" : "旁通设备");
        if (!s.isInstrument)
        {
            m.addItem(4, "向前移动");
            m.addItem(5, "向后移动");
        }
        m.addSeparator();
        m.addItem(6, "从设备链移除");
        juce::Component::SafePointer<DeviceChainPanel> safe(this);
        const auto id = s.id;
        const bool inst = s.isInstrument;
        const auto tileScreenPos = getScreenBounds().getTopLeft() + s.tile.getTopLeft();
        m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(juce::Rectangle<int>(tileScreenPos.x, tileScreenPos.y, s.tile.getWidth(), s.tile.getHeight())),
            [safe, id, inst](int result)
            {
                if (safe == nullptr || result == 0) return;
                auto* cur = safe->findSlot(id, inst);
                if (cur == nullptr) return;
                const auto copy = *cur;
                if (result == 1) safe->openSlot(id, inst, false);
                else if (result == 2) safe->openSlot(id, inst, true);
                else if (result == 3) safe->toggleBypass(copy);
                else if (result == 4) safe->moveSlot(copy, -1);
                else if (result == 5) safe->moveSlot(copy, 1);
                else if (result == 6) safe->removeSlot(copy);
            });
    }

    void DeviceChainPanel::resized()
    {
        auto r = getLocalBounds();
        auto header = r.removeFromTop(34);
        header.removeFromLeft(8);
        auto btnArea = header.reduced(8, 5);
        windowBtn.setBounds(btnArea.removeFromRight(70)); btnArea.removeFromRight(6);
        masterBtn.setBounds(btnArea.removeFromRight(60)); btnArea.removeFromRight(6);
        addEffectBtn.setBounds(btnArea.removeFromRight(66)); btnArea.removeFromRight(6);
        addInstBtn.setBounds(btnArea.removeFromRight(66));

        auto tileRow = r.removeFromTop(58);
        int x = 8;
        for (auto& s : slots)
        {
            const int tw = 156;
            s.tile = juce::Rectangle<int>(x, tileRow.getY() + 1, tw, 52);
            x += tw + 6;
        }
        auto editorArea = r.reduced(8, 4);
        if (editorViewport.isVisible())
        {
            editorViewport.setBounds(editorArea);
            const int vw = juce::jmax(100, editorArea.getWidth() - 14);
            const int vh = juce::jmax(80, editorArea.getHeight() - 14);
            editorHolder.setSize(juce::jmax(editorHolder.getWidth(), vw), juce::jmax(editorHolder.getHeight(), vh));
        }
        else if (builtinEditor != nullptr)
        {
            builtinEditor->setBounds(editorArea);
        }
    }

    void DeviceChainPanel::paint(juce::Graphics& g)
    {
        g.fillAll(panel());
        auto r = getLocalBounds();
        g.setColour(bg().brighter(0.04f));
        g.fillRect(r.removeFromTop(34));
        g.setColour(stroke());
        g.drawHorizontalLine(33, 0.0f, (float)getWidth());

        // 标题
        juce::String head = "设备链";
        if (project != nullptr)
        {
            if (masterMode) head += " · 主输出";
            else if (selectedTrack >= 0 && selectedTrack < (int)project->tracks.size())
                head += " · " + project->tracks[(size_t)selectedTrack].name;
        }
        g.setColour(text());
        g.setFont(font(12.0f, true));
        g.drawText(head, 10, 0, 220, 34, juce::Justification::centredLeft, true);

        // 设备槽
        if (slots.empty())
        {
            auto tileRow = juce::Rectangle<int>(0, 34, getWidth(), 58);
            g.setColour(dim());
            g.setFont(font(11.5f));
            g.drawText(masterMode ? "主输出还没有效果器 · 点击「＋ 效果」添加 VST3 或内置效果器"
                                  : "此轨道还没有设备 · 选中轨道后点击右上角「＋ 音色 / ＋ 效果」加载插件",
                       tileRow.reduced(14, 0), juce::Justification::centredLeft, true);
        }
        for (auto& s : slots)
        {
            const bool active = (s.id == activeId && s.isInstrument == activeIsInstrument);
            auto tr = s.tile.toFloat();
            g.setColour(active ? panel3().brighter(0.05f) : panel2());
            g.fillRoundedRectangle(tr, 4.0f);
            g.setColour(active ? accent() : stroke());
            g.drawRoundedRectangle(tr.reduced(0.5f), 4.0f, active ? 1.4f : 1.0f);
            // 左侧类型标识条
            const auto tagCol = s.placeholder ? dim2() : (s.isInstrument ? accent2() : accent());
            g.setColour(s.bypass ? tagCol.withAlpha(0.35f) : tagCol);
            g.fillRoundedRectangle(tr.getX() + 5.0f, tr.getY() + 7.0f, 3.0f, tr.getHeight() - 14.0f, 1.5f);
            // 电源状态点
            g.setColour(s.bypass ? dim2() : green());
            g.fillEllipse(tr.getRight() - 15.0f, tr.getY() + 10.0f, 6.0f, 6.0f);
            // 类型小标
            g.setColour(dim());
            g.setFont(font(8.8f, true));
            g.drawText(s.isInstrument ? "INSTRUMENT" : (s.placeholder ? "PLACEHOLDER" : "EFFECT"),
                       (int)tr.getX() + 14, (int)tr.getY() + 5, 110, 12, juce::Justification::centredLeft, false);
            // 名称
            g.setColour(s.bypass ? dim() : text());
            g.setFont(font(12.0f, true));
            g.drawText(s.title, (int)tr.getX() + 14, (int)tr.getY() + 17, (int)tr.getWidth() - 28, 18,
                       juce::Justification::centredLeft, true);
            // 副标题
            g.setColour(dim());
            g.setFont(font(9.5f));
            g.drawText(s.bypass ? (s.subtitle + " · 已旁通") : s.subtitle,
                       (int)tr.getX() + 14, (int)tr.getY() + 34, (int)tr.getWidth() - 24, 14,
                       juce::Justification::centredLeft, true);
        }

        // 编辑区
        auto editorArea = juce::Rectangle<int>(0, 92, getWidth(), juce::jmax(0, getHeight() - 92)).reduced(8, 4);
        if (editorHint.isNotEmpty() && !editorViewport.isVisible() && builtinEditor == nullptr)
        {
            g.setColour(panel2().withAlpha(0.55f));
            g.fillRoundedRectangle(editorArea.toFloat(), 4.0f);
            g.setColour(dim());
            g.setFont(font(11.5f));
            g.drawFittedText(editorHint, editorArea.reduced(14, 4), juce::Justification::centred, 2);
        }
        g.setColour(stroke());
        g.drawHorizontalLine(0, 0.0f, (float)getWidth());
    }

    void DeviceChainPanel::mouseDown(const juce::MouseEvent& e)
    {
        for (auto& s : slots)
        {
            if (s.tile.contains(e.getPosition()))
            {
                if (e.mods.isPopupMenu())
                {
                    popupSlotMenu(s);
                }
                else
                {
                    openSlot(s.id, s.isInstrument, e.mods.isAltDown());
                }
                return;
            }
        }
    }
}