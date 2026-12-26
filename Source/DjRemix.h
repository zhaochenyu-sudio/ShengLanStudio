#pragma once
#include "AppModel.h"
#include "ProjectStore.h"
#include "Neural.h"
#include <atomic>
#include <functional>
#include <vector>

namespace sl
{
    // 一次 DJ Remix 任务在 UI「AI 操作台」中展示的步骤（共 7 步）
    struct RemixEvent
    {
        int step = 0;                  // 0..6
        int stepCount = 7;
        float stepProgress = 0.0f;     // 当前步骤 0..1
        float overallProgress = 0.0f;  // 整体 0..1
        juce::String title;            // 步骤名称（短）
        juce::String detail;           // 当前正在执行的细节
        juce::String logLine;          // 追加到操作台日志的新行（可为空）
        int level = 0;                 // 0 普通 / 1 完成 / 2 提示或警告
        double elapsedSec = 0.0;
    };

    struct RemixRequest
    {
        juce::AudioBuffer<float> source;   // 原曲（任意采样率，任意声道）
        int sampleRate = 44100;
        juce::String sourceName;
        juce::String preset = "standard";  // standard / ethereal / club
        bool keepReference = true;         // 生成静音的原始参考轨，方便 A/B
        bool addDrumLayer = true;          // 叠加 AI 电子鼓组层
        bool refineWhisper = false;        // 2.9.0-2：可选 Whisper 精修切点（默认关闭，结果按人声缓存）
        bool useGpu = false;               // 2.9.0-3：Demucs 可选 DirectML GPU 加速（失败/无显卡自动回退 CPU）
        bool useSpecialistModel = true;    // 3.0：使用内置专项大模型分析段落、情绪与转场（失败自动回退规则）
        bool useStemCache = true;          // 2.9.0-3：按音频哈希缓存 Demucs 四轨（默认开启）
        juce::File cacheDir;               // 持久化缓存目录（空则使用用户数据目录/remix_cache）
        juce::File outputDir;              // 空则使用 ProjectStore.projectsDir()
        juce::File logDir;                 // 空则使用 ProjectStore.dataDir()/remix_logs
        double maxSeconds = 0.0;           // >0 时仅取开头片段（测试用）
    };

    struct RemixSection
    {
        juce::String name;        // 中文段落名：开场 / 律动 / Build-up / Drop 1 / 空灵 Breakdown ...
        juce::String type;        // intro / groove / build / drop / ethereal / outro
        int startBar = 0;         // 在 Remix 时间线中的起始小节（4/4）
        int lengthBars = 4;
        int sourceStartBar = 0;   // 在原曲中的起始小节（4/4）
        int altSourceStartBar = -1; // Drop2 备选分层源小节（人声/伴奏；-1 表示未启用）
        int drop2DiffLayers = 0;    // Drop2 相对 Drop1 不同的素材层数（0..4）
        juce::String drop2AltLayers; // Drop2 分层差异说明
        double startBeats = 0.0;
        double lengthBeats = 16.0;
    };

    struct RemixResult
    {
        bool ok = false;
        bool cancelled = false;
        juce::String error;
        juce::String title;
        juce::String preset;
        juce::String summary;
        juce::String diagnostics;
        double bpm = 120.0;
        float bpmConfidence = 0.0f;
        double beatOffsetSec = 0.0;
        double durationSec = 0.0;
        double durationBeats = 0.0;
        int sampleRate = 44100;
        int trackCount = 0;
        int clipCount = 0;
        // 2.8.0 新增：节奏感判定 / 鼓组策略 / 母带评估摘要
        float rhythmScore = 0.0f;
        float rhythmBeatCoverage = 0.0f;
        float rhythmGridAlignment = 0.0f;
        float rhythmPulseClarity = 0.0f;
        bool drumsRewritten = false;
        float mixPeakDb = -120.0f;
        float mixLufs = -120.0f;
        float qualityScore = 0.0f;
        juce::String qualityReport;
        bool specialistUsed = false;
        juce::String specialistSummary;
        juce::File projectFile;
        juce::File logFile;
        juce::File planFile;
        std::vector<RemixSection> sections;
        std::vector<juce::String> logs;
    };

    juce::String remixPresetDisplayName(const juce::String& presetId);

    // 分析一首音频的 BPM / 节拍相位 / 小节能量（不依赖 Demucs，适合单独自检）
    struct RemixQuickAnalysis
    {
        bool ok = false;
        double bpm = 0.0;
        float confidence = 0.0f;
        double beatOffsetSec = 0.0;
        int bars = 0;
        float peakBarEnergy = 0.0f;
        int peakWindowStartBar = 0;
        double durationSec = 0.0;
    };
    RemixQuickAnalysis analyzeRemixBeats(const juce::AudioBuffer<float>& source, int sampleRate, double maxSeconds = 0.0);

    // 完整 DJ Remix：分析 → 分轨 → 手法库编排 → 多轨渲染 → 生成并保存 .aistudio 工程。
    // onEvent 可能从工作线程调用，UI 侧需自行 MessageManager::callAsync 回主线程。
    RemixResult runDjRemix(const RemixRequest& request, ProjectStore& store, NeuralProcessor& neural,
                           std::function<void(const RemixEvent&)> onEvent = {},
                           std::atomic<bool>* cancel = nullptr);
}