#pragma once
#include "../DjRemix.h"
#include "../AppModel.h"
#include "../ProjectStore.h"
#include "Theme.h"
#include <memory>

namespace sl::ui
{
    struct RemixConfig
    {
        int trackIndex = -1;            // -1 表示使用外部文件
        juce::File externalFile;
        juce::String preset = "standard";
        bool keepReference = true;
        bool addDrumLayer = true;
        bool refineWhisper = false;     // 2.9.0-2：可选 Whisper 整句边界精修（默认关）
        bool useGpu = false;            // 2.9.0-3：可选 DirectML GPU 分轨（默认关，失败自动回退 CPU）
        bool useSpecialistModel = true; // 3.0：内置专项大模型分析段落/情绪/转场（默认开）
    };

    struct RemixJobResult
    {
        bool ok = false;
        bool cancelled = false;
        juce::String error;
        juce::String title, summary, diagnostics, preset;
        double bpm = 0.0;
        double bpmConfidence = 0.0;
        double durationSec = 0.0;
        int trackCount = 0, clipCount = 0;
        bool specialistUsed = false;
        juce::String specialistSummary;
        juce::File projectFile, logFile, planFile;
    };

    // ===================== DJ Remix 配置对话框 =====================
    class RemixConfigDialog : public juce::Component
    {
    public:
        RemixConfigDialog(const ProjectStore& store, const Project& project, int selectedTrack);
        ~RemixConfigDialog() override = default;

        std::function<void(const RemixConfig&)> onStart;
        std::function<void(const juce::String&)> onStatus;

        void paint(juce::Graphics&) override;
        void resized() override;

    private:
        const ProjectStore& store;
        const Project& project;
        std::vector<int> trackIndices;
        int lastInternalId = 0;

        juce::ComboBox sourceCombo, presetCombo;
        juce::TextButton browseBtn { "选择外部文件…" };
        juce::Label externalLabel;
        juce::ToggleButton keepRefBtn { "保留原始参考轨（静音，方便 A/B 对比与人工微调）" };
        juce::ToggleButton drumLayerBtn { "节奏感弱时 AI 重写整套架子鼓（强节奏保留原曲）" };
        juce::ToggleButton whisperBtn { "精修切点：Whisper 识别整句边界（默认关，CPU 约 30–60 秒，结果缓存）" };
        juce::ToggleButton gpuBtn { "GPU 加速分轨：DirectML（默认关；无显卡或失败时自动回退 CPU）" };
        juce::ToggleButton specialistBtn { "内置专项大模型分析段落/情绪/转场（推荐，失败自动回退规则）" };
        juce::Label statusLabel;
        juce::TextButton startBtn { "开始 DJ Remix" };
        juce::TextButton cancelBtn { "取消" };
        juce::File externalFile;
        bool externalChosen = false;

        void chooseExternalFile();
        void startClicked();
        void refreshExternalLabel();
    };

    // ===================== AI 操作日志查看器 =====================
    class RemixLogDialog : public juce::Component, private juce::ListBoxModel
    {
    public:
        explicit RemixLogDialog(const ProjectStore& store);
        ~RemixLogDialog() override = default;

        void paint(juce::Graphics&) override;
        void resized() override;

        int getNumRows() override;
        void paintListBoxItem(int row, juce::Graphics&, int width, int height, bool selected) override;
        void selectedRowsChanged(int lastRowSelected) override;

    private:
        juce::File logDir;
        std::vector<juce::File> files;
        juce::ListBox listBox;
        juce::TextEditor viewer;
        juce::TextButton openDirBtn { "打开日志目录" };
        juce::TextButton closeBtn { "关闭" };
        void reload();
    };

    // 把 .log / .json 解析为逐行可读结构视图（供日志查看器与自检使用）
    juce::String formatRemixLogForDisplay(const juce::File& f);

    // ===================== DJ Remix 独立工作进程控制器 =====================
    // 弹出阻断式状态窗 → 独立子进程执行 → 取消时立即 kill 子进程并清理临时目录。
    class RemixController
    {
    public:
        RemixController();
        ~RemixController();

        std::function<void(const RemixJobResult&)> onCompleted;
        std::function<void(const juce::String&)> onStatus;
        std::function<void()> onCancelled;
        std::function<void(const juce::String&)> onFailed;

        bool start(const RemixConfig& cfg, const Project& project, const ProjectStore& store,
                   juce::Component* ownerComponent, int selectedTrack);
        void shutdown();
        bool isRunning() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> impl;
    };
}