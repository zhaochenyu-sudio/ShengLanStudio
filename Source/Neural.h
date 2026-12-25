#pragma once
#include "AppModel.h"
#include <functional>
#include <map>

namespace sl
{
    class NeuralProcessor
    {
    public:
        explicit NeuralProcessor(const juce::File& modelsDirectory);
        ~NeuralProcessor();

        // HT-Demucs：4 分轨（鼓/贝斯/其他/人声），返回 44.1kHz 立体声缓冲
        bool separateStems(const juce::AudioBuffer<float>& input, int inputSampleRate,
                           std::map<juce::String, juce::AudioBuffer<float>>& outStems,
                           std::function<void(float, const juce::String&)> progress,
                           juce::String& error, bool preferGpu = false);
        juce::String separationBackendInfo() const;

        // Basic Pitch：音频转 MIDI 音符（复音）
        bool transcribeBasicPitch(const juce::AudioBuffer<float>& input, int inputSampleRate,
                                  double bpm, std::vector<MidiNote>& outNotes,
                                  int minMidi, int maxMidi, bool quantize,
                                  std::function<void(float, const juce::String&)> progress,
                                  juce::String& error);

        // 鼓组专用转写（频段包络 + 起音检测，底鼓 36 / 军鼓 38 / 踩镲 42）
        void transcribeDrums(const juce::AudioBuffer<float>& input, int inputSampleRate,
                             double bpm, std::vector<MidiNote>& outNotes);

        bool hasDemucsModel() const;
        bool hasBasicPitchModel() const;
        juce::String lastError() const { return lastErr; }

        static juce::AudioBuffer<float> resampleBuffer(const juce::AudioBuffer<float>& in, int srcRate, int dstRate, int outChannels = 2);
        static juce::AudioBuffer<float> toMono(const juce::AudioBuffer<float>& in);

    private:
        struct Impl;
        std::unique_ptr<Impl> impl;
        juce::File modelsDir;
        juce::String lastErr;
    };
}