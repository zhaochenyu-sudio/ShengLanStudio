#pragma once
#include "AppModel.h"
#include <map>

namespace sl
{
    struct AiTrackState
    {
        juce::String id, name, role;
        double levelDb = -90.0, peakDb = -90.0;
        float bands[3] { 0.33f, 0.33f, 0.34f };
        double centroidHz = 1000.0;
        double aiTrimDb = 0.0;
        bool muted = false, solo = false, locked = false, aiLocked = false, active = false;
    };

    struct AiMasterState
    {
        double peakDb = -90.0;
        double aiTrimDb = 0.0;
        bool clipping = false;
    };

    struct AiConfig
    {
        juce::String engine = "v0"; // v0 | rules
        int intervalMs = 1000;
        double confidenceMin = 0.55;
        double deadbandDb = 0.5;
        double stepDb = 1.5;
        double masterStepDb = 0.8;
        double maxTrimDb = 6.0;
        double maxMasterTrimDb = 2.0;
        double freezeSec = 5.0;
        double oscWindowSec = 3.0;
        double clipGuardPeakDb = -0.5;
        double silenceFloorDb = -60.0;
        juce::String mode = "suggest"; // suggest | control
    };

    struct AiAction
    {
        juce::String trackId, target, trackName, reason, status, source, choice;
        double requestedDb = 0.0, deltaDb = 0.0, newTrimDb = 0.0, confidence = 0.0;
        bool safety = false;
    };

    struct AiDecision
    {
        bool ok = false;
        juce::String engineUsed = "rules";
        bool fallback = false;
        juce::String modelError;
        double modelMs = 0.0;
        int eligibleCount = 0;
        std::vector<AiAction> actions;
    };

    class AiMixer
    {
    public:
        AiMixer();
        bool loadV0(const juce::File& jsonFile);
        bool v0Loaded() const { return loaded; }
        juce::String modelInfoText() const;
        AiDecision decide(const std::vector<AiTrackState>& tracks, const AiMasterState& master, const juce::String& modeOverride = {});
        void resetHistory() { history.clear(); }

        AiConfig config;

    private:
        struct Mlp
        {
            std::vector<std::vector<double>> W;
            std::vector<std::vector<double>> b;
            std::vector<int> dims;
        };
        bool loaded = false;
        std::vector<double> mean, stdv;
        std::vector<Mlp> models;
        double confBase = 0.92, confStdPenalty = 0.35, confMin = 0.55, confMax = 0.96;
        juce::String loadError, modelFileName;
        struct Hist { double lastSign = 0.0, lastTs = 0.0, freezeUntil = 0.0; };
        std::map<juce::String, Hist> history;
        std::vector<AiAction> decideRules(const std::vector<AiTrackState>& tracks);
        std::vector<std::pair<juce::String, double>> predictV0(const std::vector<AiTrackState>& eligible, std::vector<double>& confidenceOut);
    };
}