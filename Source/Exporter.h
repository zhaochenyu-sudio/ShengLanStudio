#pragma once
#include "AudioEngine.h"

namespace sl
{
    class Exporter
    {
    public:
        static bool writeAudioFile(const juce::File& file, const juce::AudioBuffer<float>& buffer, int sampleRate,
                                   bool flac = false, int bits = 24, juce::String* error = nullptr);
        static bool writeMidiFile(const juce::File& file, const Project& project, juce::String* error = nullptr);
        static double projectEndBeats(const Project& project);
        static bool exportStemsToDirectory(const juce::File& dir, Project& project, AudioEngine& engine,
                                           bool flac, juce::String& error,
                                           std::function<void(float, const juce::String&)> progress = {});
    };
}