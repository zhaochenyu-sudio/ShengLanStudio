#pragma once
#include <JuceHeader.h>
#include "../AppModel.h"
#include "../AudioEngine.h"
#include "../VstHost.h"
#include "../Dsp.h"
#include "Theme.h"

namespace sl::ui
{
    // 底部轨道设备链（仿 Ableton Live 设备栏）：
    // - 选中轨道后横向显示 乐器 + 插入效果 设备槽；
    // - 小界面插件/内置效果直接嵌入底部编辑区；
    // - 大界面插件（合成器/大型效果器）自动映射到独立插件窗口；
    // - 占位设备（Live 导入但无法等价映射的）只展示、不处理音频。
    class DeviceChainPanel : public juce::Component
    {
    public:
        DeviceChainPanel(AudioEngine& eng, VstHost& host);
        ~DeviceChainPanel() override;

        std::function<void(const juce::String&)> onStatus;
        std::function<void()> onProjectEdited;
        std::function<void()> onParamChanged; // 仅参数微调：无需重建引擎
        std::function<void()> onRequestAddEffect;
        std::function<void()> onRequestAddInstrument;

        void setProject(Project* p, int trackIndex);
        void setMasterMode(bool master);
        bool isMasterMode() const { return masterMode; }
        void refresh();
        void openSlot(const juce::String& slotId, bool isInstrument, bool forceWindow = false);
        void releaseEmbeddedEditor();
        // 在引擎重建前调用：安全释放底部内嵌的插件编辑器引用
        void prepareForEngineRebuild();
        void openActiveInWindow();
        bool isEditorEmbedded() const { return embeddedEditor != nullptr && editorViewport.isVisible(); }
        bool hasBuiltinEditor() const { return builtinEditor != nullptr; }
        juce::String getEditorHint() const { return editorHint; }

        void paint(juce::Graphics&) override;
        void resized() override;
        void mouseDown(const juce::MouseEvent&) override;

    private:
        struct SlotRef
        {
            juce::String id;
            bool isInstrument = false;
            int slotIndex = 0;
            bool placeholder = false;
            bool bypass = false;
            juce::String title, subtitle;
            juce::Rectangle<int> tile;
        };

        AudioEngine& engine;
        VstHost& vst;
        Project* project = nullptr;
        int selectedTrack = -1;
        bool masterMode = false;

        std::vector<SlotRef> slots;
        juce::String activeId;
        bool activeIsInstrument = false;
        juce::String activeTrackId;
        int activeMasterIndex = -1;

        juce::TextButton addEffectBtn { "＋ 效果" };
        juce::TextButton addInstBtn { "＋ 音色" };
        juce::TextButton masterBtn { "主输出" };
        juce::TextButton windowBtn { "独立窗口" };

        juce::Viewport editorViewport;
        juce::Component editorHolder;
        juce::AudioProcessorEditor* embeddedEditor = nullptr;
        std::unique_ptr<juce::Component> builtinEditor;
        juce::String editorHint;

        void rebuildSlotList();
        juce::AudioPluginInstance* resolvePlugin(const SlotRef& s) const;
        EffectSlot* resolveSlot(const SlotRef& s) const;
        void showForSlot(const SlotRef& s, bool forceWindow);
        void showBuiltinForSlot(const SlotRef& s);
        void showPlaceholderHint(const SlotRef& s);
        void popupSlotMenu(const SlotRef& s);
        void toggleBypass(const SlotRef& s);
        void removeSlot(const SlotRef& s);
        void moveSlot(const SlotRef& s, int delta);
        void notifyEdited();
        SlotRef* findSlot(const juce::String& id, bool isInst);
        SlotRef* activeSlot();
    };
}