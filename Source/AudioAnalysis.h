#pragma once
#include <JuceHeader.h>
#include "AppModel.h"

namespace sl
{
    // 舞台/分析用：单条音频轨的一个片段来源（只保存文件与时间参数，可安全传入后台线程）。
    struct TrackClipRef
    {
        juce::File file;
        double startBeat = 0.0;
        double offsetSec = 0.0;
        double durationSec = 0.0;
        double gain = 1.0;
        double fadeInSec = 0.0;
        double fadeOutSec = 0.0;
    };

    // 轻量异步分析结果：不依赖 Demucs / 外部模型，用于舞台模式输入特征与 AI 规划。
    struct TrackAudioAnalysis
    {
        bool ok = false;
        double durationSec = 0.0;
        double bpm = 0.0;
        float bpmConfidence = 0.0f;
        float rmsDb = -60.0f;
        float peakDb = -60.0f;
        float energy = 0.0f;          // 0..1（综合响度归一化）
        float vocalActivity = 0.0f;   // 0..1（中频能量带估算，非 ASR）
        float brightness = 0.0f;      // 0..1（频谱质心归一化）
        juce::String summary;
        juce::String error;
    };

    // 把若干音频片段按工程节拍混成 44.1kHz 立体声预览，供后台线程分析；不访问 UI/Project。
    bool loadAndMixTrackAudio(const std::vector<TrackClipRef>& clips, double projectBpm,
                              juce::AudioBuffer<float>& out, int& outSampleRate,
                              double maxSeconds = 300.0);

    // 后台线程安全：解码 + 混音 + 特征分析（含节拍估计）。
    TrackAudioAnalysis analyzeTrackAudio(const std::vector<TrackClipRef>& clips, double projectBpm,
                                         bool estimateBpm = true);
}