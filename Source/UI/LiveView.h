#pragma once
#include "../AppModel.h"
#include "../AudioEngine.h"
#include "Theme.h"

namespace sl::ui
{
    class LiveView : public juce::Component
    {
    public:
        explicit LiveView(AudioEngine& engine);
        ~LiveView() override;

        void setProject(Project* p);
        void refreshFromProject();
        void updateTelemetry(const EngineTelemetry& te);
        void setAiState(bool running, const juce::String& mode, int intervalMs,
                        const juce::String& modelInfo, const juce::String& lastSummary);
        void appendAiLog(const juce::String& line);
        void clearAiLog();
        void setSelectedTrack(int idx) { if (selectedTrack != idx) { selectedTrack = idx; repaint(0, 38, kSessionW, 430); } }
        void setSessionTrackOffset(int off) { off = juce::jmax(0, off); if (sessionTrackOffset != off) { sessionTrackOffset = off; repaint(0, 38, kSessionW, 430); } }

        std::function<void()> onParamsChanged;                 // 推子/声像/发送/静音等实时参数
        std::function<void(int, int)> onSessionSlot;           // (trackIndex, rowTop 0..7)
        std::function<void(int)> onSessionScene;               // (rowTop 0..7)
        std::function<void()> onSessionStopAll;
        std::function<void(bool)> onAiToggle;
        std::function<void(const juce::String&)> onAiModeChanged;
        std::function<void(int)> onAiIntervalChanged;
        std::function<void()> onAiDecideNow;
        std::function<void()> onAiReset;
        std::function<void(const juce::String&)> onStatus;

        void paint(juce::Graphics&) override;
        void resized() override;
        void mouseDown(const juce::MouseEvent&) override;

        class ChannelStrip;
        class LogView;

    private:
        static constexpr int kAiPanelW = 364;
        static constexpr int kSessionW = 372;
        static constexpr int kStripW = 122;
        static constexpr int kMasterW = 132;

        AudioEngine& engine;
        Project* project = nullptr;
        int selectedTrack = 0;
        int sessionTrackOffset = 0;
        int sessionRepaintCounter = 0;
        juce::Viewport stripViewport;
        juce::Component stripHolder;
        std::vector<std::unique_ptr<ChannelStrip>> strips;
        std::unique_ptr<ChannelStrip> masterStrip;
        EngineTelemetry lastTelemetry;
        juce::TextButton sessionStopAllBtn { "停止全部" };

        // AI 面板控件
        juce::ComboBox modeCombo, intervalCombo;
        juce::TextButton aiToggleBtn { "开始 AI 监听" };
        juce::TextButton decideNowBtn { "立即决策" };
        juce::TextButton resetBtn { "清零 AI 偏移" };
        juce::TextButton clearLogBtn { "清空日志" };
        std::unique_ptr<LogView> logView;

        bool aiRunning = false;
        juce::String aiMode = "suggest", aiModelInfo, aiSummary;
        int aiIntervalMs = 1000;
        bool suppressComboEvents = false;

        juce::Rectangle<int> aiPanelArea() const { return { getWidth() - kAiPanelW, 0, kAiPanelW, getHeight() }; }
        juce::Rectangle<int> sessionCellRect(int col, int rowTop) const;
        juce::Rectangle<int> sessionSceneRect(int rowTop) const;
        void rebuildStrips();
        void applyParams();
        void layoutAiPanel();
        void drawSessionPanel(juce::Graphics& g);
    };
}