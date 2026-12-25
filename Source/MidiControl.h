#pragma once
#include "AudioEngine.h"
#include "LaunchpadPresets.h"
#include <map>

namespace sl
{
    struct MidiDeviceSummary
    {
        juce::String name, identifier;
        bool isLaunchpad = false;
        bool opened = false;
    };

    struct MidiMapping
    {
        juce::String action; // setVolume / setPan / toggleMute / toggleSolo / toggleAiLock / selectTrack / setSendA ...
        int index = 0;
    };

    class MidiControl : private juce::MidiInputCallback
    {
    public:
        explicit MidiControl(AudioEngine& engine);
        ~MidiControl() override;

        void refreshDevices();
        std::vector<MidiDeviceSummary> getInputDevices() const { return inputDevices; }
        std::vector<MidiDeviceSummary> getOutputDevices() const { return outputDevices; }
        int openAllInputs();
        void closeAll();
        int openLaunchpadOutputs();
        int getOpenInputCount() const { return openedInputs.size(); }
        int getOpenOutputCount() const { return launchpadOutputs.size(); }
        int getLaunchpadInputCount() const;
        bool isLaunchpadOpen() const { return !launchpadOutputs.empty(); }

        void sendProgrammerModeAll();
        // resolvedPresetIndex 可覆盖自动识别；MainComponent 传入当前视图和 AI 状态
        void updateLaunchpadLeds(const Project& project, const EngineTelemetry& telemetry, int selectedTrack,
                                 const juce::String& aiMode, bool aiRunning, bool liveViewActive);

        // 控制器型号预设（-1 = 自动按设备名称识别）
        int getSelectedPresetIndex() const { return selectedPresetIndex; }
        void setSelectedPresetIndex(int idx);
        juce::String getPresetNameForStatus() const;
        juce::String getLaunchpadModeText() const;
        bool isLedModeActive() const { return !liveViewActive || forceLedByButton; }
        bool isMixerModeActive() const { return liveViewActive && !forceLedByButton && mixerMode; }
        void setLiveViewActive(bool live) { liveViewActive = live; if (live) forceLedByButton = false; mixerMode = false; }
        void notifyLiveViewChanged(bool live) { setLiveViewActive(live); }
        int getTrackOffset() const { return trackOffset; }

        void startLearn(const juce::String& action, int index);
        void cancelLearn() { learningAction.clear(); }
        juce::String getLearnHint() const;
        bool hasMappingFor(const juce::String& action, int index) const;

        std::function<void(const juce::String& action, int index, double value)> onMappedAction;

        juce::String getLastIncomingText() const;
        int getIncomingCount() const { return incomingCount.load(); }

    private:
        AudioEngine& engine;
        std::vector<MidiDeviceSummary> inputDevices, outputDevices;
        std::vector<std::unique_ptr<juce::MidiInput>> openedInputs;
        struct LpOut
        {
            std::unique_ptr<juce::MidiOutput> out;
            juce::String name;
            int presetIndex = -1;
            std::map<int, juce::uint32> lastLed; // key = led index/cc，值 = mode+RGB，用于差分刷新
        };
        std::vector<LpOut> launchpadOutputs;
        std::map<juce::String, MidiMapping> ccMap; // key "cc:ch:num" or "note:ch:num"
        juce::String learningAction;
        int learningIndex = 0;
        std::atomic<bool> learningActive { false };
        std::atomic<int> incomingCount { 0 };
        mutable juce::CriticalSection lastMsgLock;
        juce::String lastMsgText;
        juce::String lastMsgSource;

        // Launchpad 运行状态
        int selectedPresetIndex = -1;
        bool liveViewActive = false;
        bool forceLedByButton = false;
        bool mixerMode = false;
        int mixerParam = 0; // 0 Volume / 1 Pan / 2 Send A / 3 Send B / 4 Stop Clip / 5 Mute / 6 Solo / 7 Arm
        int trackOffset = 0;
        int ledPage = 0;
        int lastTrackCount = 0;
        int lastSelectedTrack = 0;
        double lastLedDrawMs = 0.0;
        bool shiftHeld = false;

        void handleIncomingMidiMessage(juce::MidiInput* source, const juce::MidiMessage& message) override;
        void dispatchAction(const juce::String& action, int index, double value);
        int paletteForColour(juce::Colour c) const;
        int classicVelocityForColour(juce::Colour c, bool flash) const;
        int resolvePresetIndex(const juce::String& deviceName) const;
        const LaunchpadPreset& presetFor(const LpOut& o) const;
        void sendSysex(LpOut& out, const juce::uint8* data, int size);
        void configureLaunchpad(LpOut& out, bool clearAll);
        void sendLed(LpOut& out, int index, juce::Colour c, int mode = 0, bool isCc = false);
        void sendLedOff(LpOut& out, int index, bool isCc = false);
        void clearAllLeds(LpOut& out);
        void handleLaunchpadNote(const LaunchpadPreset& p, int note, int velocity);
        void handleLaunchpadCc(const LaunchpadPreset& p, int cc, int value);
        void loadPrefs();
        void savePrefs() const;
        juce::File prefsFile() const;
        juce::String modeLabel() const;
    };
}