#pragma once
#include "AppModel.h"
#include <array>
#include <atomic>

namespace sl
{
    enum FxParam : int { P0 = 0, P1, P2, P3, P4, P5, P6, P7 };

    struct FxDefaults
    {
        static std::map<juce::String, double> forType(const juce::String& type);
        static juce::String displayName(const juce::String& type);
        static std::vector<juce::String> builtinTypes();
        static juce::StringArray paramNames(const juce::String& type);
        static juce::Array<double> paramRanges(const juce::String& type); // min,max pairs
    };

    class BuiltinFx
    {
    public:
        BuiltinFx(const juce::String& type, double sampleRate, int maxBlock);
        ~BuiltinFx();

        void setParams(const std::map<juce::String, double>& params);
        void setParam(int index, double value);
        void prepare(double sampleRate, int maxBlock);
        void reset();
        void process(juce::AudioBuffer<float>& buffer);
        juce::String getType() const { return type; }

    private:
        struct Biquad
        {
            float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
            float z1[2] { 0, 0 }, z2[2] { 0, 0 };
            void setPeaking(double sr, double freq, double q, double gainDb);
            void setLowShelf(double sr, double freq, double gainDb);
            void setHighShelf(double sr, double freq, double gainDb);
            void setLowPass(double sr, double freq, double q);
            void setHighPass(double sr, double freq, double q);
            void setBandPass(double sr, double freq, double q);
            float process(int ch, float x);
            void reset();
        };

        juce::String type;
        double sr = 48000.0;
        int block = 512;
        std::array<std::atomic<float>, 8> p;
        std::array<float, 8> lastP { -9999, -9999, -9999, -9999, -9999, -9999, -9999, -9999 };

        // biquad states
        Biquad eqLow, eqMid, eqHigh;
        Biquad filt;
        // dynamics
        std::array<float, 2> dynEnv { 0, 0 };
        float compGain = 1.0f;
        float gateGain = 0.0f;
        // delay
        juce::AudioBuffer<float> delayBuf;
        int delayWrite = 0;
        float delayLp[2] { 0, 0 };
        // reverb
        std::unique_ptr<juce::Reverb> reverb;
        // chorus
        juce::AudioBuffer<float> chorusBuf;
        int chorusWrite = 0;
        double chorusPhase = 0.0;
        // saturator
        float satLp[2] { 0, 0 };
        // limiter
        float limEnv = 0.0f;

        float param(int i) const { return p[(size_t)juce::jlimit(0, 7, i)].load(std::memory_order_relaxed); }
        void updateFilters();
        void processEq(juce::AudioBuffer<float>& b, int n);
        void processComp(juce::AudioBuffer<float>& b, int n);
        void processGate(juce::AudioBuffer<float>& b, int n);
        void processFilter(juce::AudioBuffer<float>& b, int n);
        void processSaturator(juce::AudioBuffer<float>& b, int n);
        void processDelay(juce::AudioBuffer<float>& b, int n);
        void processReverb(juce::AudioBuffer<float>& b, int n);
        void processChorus(juce::AudioBuffer<float>& b, int n);
        void processLimiter(juce::AudioBuffer<float>& b, int n);
    };
}