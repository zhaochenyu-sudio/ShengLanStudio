#pragma once
#include "AppModel.h"
#include <functional>

namespace sl
{
    struct ComposeRequest
    {
        juce::String prompt;
        juce::String style = "lofi";
        juce::String key = "C minor";
        double bpm = 100.0;
        int bars = 8;
        int seed = 0;
        // 生成打磨时间预算（毫秒）：越大候选越多/精修越充分；单次生成有硬上限
        int budgetMs = 1800;
    };

    struct ComposeResult
    {
        bool ok = false;
        juce::String message;
        juce::String title;
        juce::String style;
        juce::String key;
        double bpm = 100.0;
        int bars = 8;
        int sampleRate = 48000;
        int selectedCandidate = 0;   // 1 起始，0 = 旧版单次生成
        double qualityScore = 0.0;   // 候选评分（0-100），便于日志/回归对比
        int candidatesEvaluated = 0; // 符号化候选池大小
        int candidatesRendered = 0;  // 实际渲染并参与音频级评分的候选数
        struct Stem { juce::String role; juce::String name; juce::AudioBuffer<float> buffer; };
        std::vector<Stem> stems;
    };

    ComposeResult composeLocalMusic(const ComposeRequest& req, int sampleRate = 48000,
                                    std::function<void(float, const juce::String&)> progress = {});
}