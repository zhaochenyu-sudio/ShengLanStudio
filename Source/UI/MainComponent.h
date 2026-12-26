#pragma once
#include "../AppModel.h"
#include "../ProjectStore.h"
#include "../VstHost.h"
#include "../AudioEngine.h"
#include "../Neural.h"
#include "../AiMixer.h"
#include "../MidiControl.h"
#include "Theme.h"
#include "ArrangementView.h"
#include "ClipEditor.h"
#include "LiveView.h"
#include "Panels.h"
#include "DeviceChain.h"
#include "RemixUi.h"
#include "StageMode.h"

namespace sl::ui
{
    // 新建工程 / 启动时的居中分步加载遮罩
    class LoadingOverlay : public juce::Component
    {
    public:
        LoadingOverlay();
        void paint(juce::Graphics&) override;
        void setState(const juce::String& title, const juce::String& subtitle, const juce::StringArray& steps, int currentStep);
        juce::String title, subtitle;
        juce::StringArray steps;
        int current = 0;
    };

    class MainComponent : public juce::Component, private juce::Timer
    {
    public:
        MainComponent();
        ~MainComponent() override;

        void shutdown();
        // 无界面冒烟自检：走与菜单导入完全相同的 doImportAls 路径
        bool runAlsImportSmoke(const juce::File& file, juce::String& report);
        // 无界面冒烟自检：导入含 Warp 音频片段的工程、选中并验证 Warp 标记交互/撤销/重置/保存重开
        bool runWarpUiSmoke(const juce::File& file, const juce::File& saveDir, juce::String& report);
        bool selectFirstWarpClipForSmoke();
        // 无界面冒烟自检：新建工程分步加载 → .aistudio 另存为 → 再次保存 → 重新打开
        bool runProjectFlowSmoke(const juce::File& dir, juce::String& report);
        void showLiveViewForSmoke() { setView(true); }
        // 设备链冒烟：小界面插件自动嵌入底部，大界面插件自动进入独立窗口，并可强制切换窗口
        bool runDeviceChainSmoke(const juce::String& smallPluginName, const juce::String& largePluginName, juce::String& report);
        void paint(juce::Graphics&) override;
        void resized() override;
        bool keyPressed(const juce::KeyPress&) override;

    private:
        static constexpr int kTopH = 104;
        static constexpr int kStatusH = 28;
        static constexpr int kInspectorW = 274;
        static constexpr int kClipEditorH = 348;

        StudioLookAndFeel lnf;
        ProjectStore store;
        VstHost vst;
        NeuralProcessor neural;
        AudioEngine engine;
        AiMixer aiMixer;
        MidiControl midi;

        Project project;
        bool loaded = false;
        bool liveMode = false;
        int selectedTrack = 0;
        bool projectDirty = false;
        bool suppressImportAlerts = false;
        juce::String statusText = "就绪";
        juce::String statusDetail;
        double rebuildDueMs = -1.0;
        EngineTelemetry lastTelemetry;

        // AI 状态
        bool aiRunning = false;
        juce::String aiMode = "suggest";
        double lastAiMs = 0.0;
        juce::String aiLastSummary;
        double lastLedMs = 0.0;
        bool midiLearnHintShown = false;

        // 插件添加目标
        bool pluginTargetMaster = false;

        // 当前工程文件（.aistudio，空表示尚未保存到任意位置）
        juce::File projectFile;

        // 控件
        juce::TextButton projectBtn { "文件 ▾" };
        juce::TextButton saveBtn { "保存" };
        juce::TextButton arrViewBtn { "编曲视图" };
        juce::TextButton liveViewBtn { "现场混音" };
        juce::TextButton playBtn { "播放" };
        juce::TextButton stopBtn { "停止" };
        juce::TextButton recBtn { "录制" };
        juce::TextButton loopBtn { "循环" };
        juce::Label bpmLabel;
        juce::TextButton importBtn { "导入音频" };
        juce::TextButton generateBtn { "AI 创作" };
        juce::TextButton splitBtn { "智能拆轨" };
        juce::TextButton transcribeBtn { "转 MIDI" };
        juce::TextButton pluginsBtn { "VST3 插件" };
        juce::TextButton midiBtn { "MIDI 控台" };
        juce::TextButton exportBtn { "导出" };
        juce::TextButton audioBtn { "音频设置" };
        juce::TextButton djRemixBtn { "DJ Remix" };
        juce::TextButton aiLogBtn { "AI 日志" };
        juce::TextButton stageModeBtn { "傻瓜舞台" };

        ArrangementView arrangement;
        ClipEditor clipEditor;
        LiveView live;
        InspectorPanel inspector;
        DeviceChainPanel deviceChain;

        // 加载遮罩状态
        LoadingOverlay loadingOverlay;
        std::unique_ptr<RemixController> remixController;
        bool loadingActive = false;
        bool loadingStartup = false;
        double loadingNextMs = 0.0;
        std::unique_ptr<Project> pendingNewProject;

        // 初始化与工程
        void initControls();
        void loadInitialProject();
        Project makeEmptyProject();
        void applyLoadedProject(const Project& p, const juce::String& projectId, const juce::String& statusMsg);
        bool loadProjectFile(const juce::File& file);
        bool saveProject(bool userInitiated);
        bool saveProjectToFile(const juce::File& file, bool userInitiated);
        void saveProjectAs();
        void openProjectChooser();
        void exportAls();
        void startNewProjectLoad();
        void beginStartupOverlay();
        void performLoadingStep(int stepIndex);
        void advanceLoading();
        void rebuildEngineSafe();
        void markDirty();
        void showProjectMenu();
        void updateWindowTitle();
        void syncTransportUi();
        void refreshAllAfterTrackListChange();
        void setView(bool goLive);

        // 操作
        void setStatus(const juce::String& s);
        void scheduleEngineRebuild();
        void rebuildEngineNow();
        void togglePlay();
        void stopTransport();
        void toggleRecord();
        void toggleLoop();
        void captureRecording();
        void doImportAudio(const juce::File& file);
        void doImportAls(const juce::File& file);
        void openGenerator();
        void openSplitDialog();
        void openTranscribeDialog();
        void openPluginBrowser(bool instrumentMode);
        void openMidiPanel();
        void openExportDialog();
        void openAudioSettings();
        void openDjRemixDialog();
        void openAiLogs();
        void openStageMode();
        void addVstPlugin(const juce::PluginDescription& desc, bool asInstrument);
        void applyGenerated(ComposeResult res);
        void applySplitResult(SplitResult res);
        void applyTranscribeResult(TranscribeResult res);

        // AI
        void setAiRunning(bool run);
        void setAiMode(const juce::String& mode);
        void setAiInterval(int ms);
        void runAiDecision(bool manual);
        void resetAiTrims();
        void refreshAiState(const juce::String& summary = {});

        // MIDI 控台动作
        void handleMidiAction(const juce::String& action, int index, double value);

        void timerCallback() override;
    };
}