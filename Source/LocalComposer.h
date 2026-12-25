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
        struct Stem { juce::String role; juce::String name; juce::AudioBuffer<float> buffer; };
        std::vector<Stem> stems;
    };

    ComposeResult composeLocalMusic(const ComposeRequest& req, int sampleRate = 48000,
                                    std::function<void(float, const juce::String&)> progress = {});
}