#pragma once
#include "AppModel.h"
#include "Dsp.h"
#include "ProjectStore.h"
#include "VstHost.h"
#include <atomic>
#include <memory>

namespace sl
{
    struct TrackTelemetry
    {
        juce::String id, name, role;
        double levelDb = -90.0, peakDb = -90.0;
        float bands[3] { 0.33f, 0.33f, 0.34f };
        double centroidHz = 1000.0;
        double aiTrimDb = 0.0;
        bool muted = false, solo = false, aiLocked = false, active = false;
    };

    struct EngineTelemetry
    {
        std::vector<TrackTelemetry> tracks;
        double masterPeakDb = -90.0, masterLevelDb = -90.0;
        bool clipping = false, playing = false, recording = false;
        double positionBeats = 0.0;
        double cpuPercent = 0.0;
        int sampleRate = 48000;
        int blockSize = 512;
        juce::String midiNoteText;
    };

    class AudioEngine : public juce::AudioIODeviceCallback
    {
    public:
        AudioEngine(ProjectStore& store, VstHost& vst);
        ~AudioEngine() override;

        juce::AudioDeviceManager& getDeviceManager() { return deviceManager; }
        bool initialiseDevice();
        void shutdownDevice();
        void saveDeviceState() const;
        juce::String getCurrentDeviceTypeName() const;
        juce::String getCurrentDeviceName() const;
        juce::File audioStateFile() const;
        bool isUsingAsio() const;
        juce::String takePluginWarning();

        // 由工程重建播放快照（停止状态或播放中均可，会短暂加锁）
        void rebuild(const Project& project);
        void updateTrackParams(const Project& project);   // 只更新实时原子参数
        void updateMasterParams(const Project& project);

        // 传输控制
        void setPlaying(bool shouldPlay);
        void togglePlay();
        void stopPlayback();           // 停止并回到 0
        void seekBeats(double beat);
        double getPositionBeats() const;
        bool isPlaying() const { return playing.load(); }
        void setRecording(bool r) { recording.store(r); }
        bool isRecording() const { return recording.load(); }
        void setLoopEnabled(bool e) { loopEnabled.store(e); }
        void setLoopRange(double startBeats, double endBeats);
        void setBpm(double newBpm);
        void setMasterVolume(double v) { masterVolume.store((float)v); }
        void setMasterTrimDb(double db) { masterTrimDb.store((float)db); }

        // MIDI 输入
        // ===== Live 风格 Session 片段触发（每轨独立循环播放，不影响编排时间线数据） =====
        void launchSessionClip(int trackIndex, int clipIndex, bool loop = true);
        void stopSessionTrack(int trackIndex);
        void stopAllSessionClips();
        void resetSessionToArrangement();
        int getSessionClip(int trackIndex) const;
        bool getSessionClipLoop(int trackIndex) const;
        bool hasAnySessionClip() const;
        void handleIncomingMidiMessage(const juce::MidiMessage& message);
        void previewNote(int pitch, int velocity = 100); // 钢琴卷帘/键盘试听
        std::vector<MidiNote> takeRecordedNotes();
        void clearRecordedNotes();
        juce::String getLastMidiText() const;

        // 实时效果参数
        void setBuiltinParam(const juce::String& trackId, int slotIndex, int paramIndex, double value, bool isInstrument = false);
        void setMasterBuiltinParam(int slotIndex, int paramIndex, double value);
        void setFxBypass(const juce::String& trackId, int slotIndex, bool bypass, bool isInstrument = false);
        void capturePluginStates(Project& project);
        juce::AudioPluginInstance* getFxPlugin(const juce::String& trackId, int slotIndex, bool isInstrument = false);

        // 遥测
        EngineTelemetry getTelemetry() const;
        double getLastCpuUsage() const { return cpuUsage.load(); }
        float renderStoppedProbe(int numSamples); // 自检：停止状态下输出应完全静音

        // 离线渲染（离线导出/分段导出）
        juce::AudioBuffer<float> renderOffline(double startBeats, double endBeats, bool includeMuted,
                                               int onlyTrackIndex = -1, bool withMasterFx = true,
                                               std::function<void(float)> progress = {},
                                               std::atomic<bool>* cancel = nullptr);

        // AudioIODeviceCallback
        void audioDeviceIOCallbackWithContext(const float* const* inputChannelData, int numInputChannels,
                                              float* const* outputChannelData, int numOutputChannels,
                                              int numSamples, const juce::AudioIODeviceCallbackContext& context) override;
        void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
        void audioDeviceStopped() override;
        void audioDeviceError(const juce::String& errorMessage) override;

        double currentSampleRate() const { return sampleRate.load(); }
        int currentBlockSize() const { return blockSize.load(); }

    private:
        struct FxNode
        {
            EffectSlot slot;
            std::unique_ptr<BuiltinFx> builtin;
            std::unique_ptr<juce::AudioPluginInstance> plugin;
            std::atomic<bool> bypass { false };
            bool isInstrument = false;
        };
        class EnginePlayHead final : public juce::AudioPlayHead
        {
        public:
            explicit EnginePlayHead(AudioEngine& e) : engine(e) {}
            juce::Optional<PositionInfo> getPosition() const override;
        private:
            AudioEngine& engine;
        };
        EnginePlayHead playHead { *this };
        mutable juce::CriticalSection warningLock;
        juce::String pendingPluginWarning;
        struct ClipRender
        {
            juce::String clipId;
            double startBeats = 0.0;
            int lengthSamples = 0;
            int offsetSamples = 0;
            double gain = 1.0;
            double fadeInSec = 0.0, fadeOutSec = 0.0;
            bool reversed = false;
            bool isMidi = false;
            // Warp 时间拉伸映射：片段输出拍（warpStartBeat + localSec * warpBeatsPerSec）→ 源采样位置
            bool warp = false;
            double warpStartBeat = 0.0;
            double warpBeatsPerSec = 2.0;
            std::vector<std::pair<double, double>> warpMap;
            std::shared_ptr<juce::AudioBuffer<float>> buffer;
            // VSTi 轨 MIDI 片段（无预渲染 buffer 时使用）
            int midiEndSample = 0;
            struct NoteEv { int onSample = 0, offSample = 0, pitch = 60, velocity = 90; };
            std::vector<NoteEv> midiEvents;
        };
        struct TrackRender
        {
            juce::String id, name, role, kind, color;
            std::vector<ClipRender> clips;
            std::vector<std::unique_ptr<FxNode>> inserts;
            std::unique_ptr<FxNode> instrument;
            bool hasVstInstrument = false;
            std::atomic<float> volume { 0.8f }, pan { 0.0f }, trimDb { 0.0f }, sendA { 0.0f }, sendB { 0.0f };
            std::atomic<bool> muted { false }, solo { false }, aiLocked { false }, armed { false };
            // 音频线程状态
            juce::AudioBuffer<float> scratch;
            float smoothGainL = 1.0f, smoothGainR = 1.0f;
            float lpLow[2] { 0.0f, 0.0f }, lpHigh[2] { 0.0f, 0.0f };
            double rmsSmoothed = 0.0, peakSmoothed = 0.0;
            float bandSmoothed[3] { 0.33f, 0.33f, 0.34f };
            double centroidSmoothed = 1000.0;
            // VSTi 连续性
            int64_t lastBlockStart = std::numeric_limits<int64_t>::min();
            int lastNumSamples = 0;
            std::set<int> activeNotes;
            // Session 触发：-1 跟随编排时间线，-2 该轨停止，>=0 独立循环对应片段
            std::atomic<int> sessionClip { -1 };
            std::atomic<bool> sessionLoop { true };
            std::atomic<double> sessionPos { 0.0 };
            // 原子遥测
            std::atomic<float> meterLevelDb { -90.0f }, meterPeakDb { -90.0f };
            std::atomic<float> meterBands[3] = { {0.33f}, {0.33f}, {0.34f} };
            std::atomic<float> meterCentroid { 1000.0f };
            std::atomic<bool> meterActive { false };
        };

        ProjectStore& store;
        VstHost& vst;
        juce::AudioDeviceManager deviceManager;
        juce::CriticalSection structureLock; // 重建或离线与音频线程互斥
        std::vector<std::unique_ptr<TrackRender>> tracks;
        std::vector<std::unique_ptr<FxNode>> masterFx;
        std::map<juce::String, std::shared_ptr<juce::AudioBuffer<float>>> assetCache;
        std::map<juce::String, std::shared_ptr<juce::AudioBuffer<float>>> warpCache;
        juce::AudioFormatManager formatManager;

        std::atomic<bool> playing { false }, recording { false }, loopEnabled { false };
        std::atomic<double> positionSamples { 0.0 };
        std::atomic<double> bpm { 120.0 };
        std::atomic<int> loopStartSample { 0 }, loopEndSample { 0 };
        std::atomic<double> loopStartBeats { 0.0 }, loopEndBeats { 16.0 };
        std::atomic<float> masterVolume { 0.85f }, masterTrimDb { 0.0f };
        std::atomic<bool> anySolo { false };
        std::atomic<int> sampleRate { 48000 }, blockSize { 512 };
        std::atomic<double> cpuUsage { 0.0 };
        std::atomic<bool> offlineMode { false };
        std::atomic<int> offlineSoloTrack { -1 };
        std::atomic<bool> offlineApplyMaster { true };
        std::atomic<bool> offlineIncludeMuted { false };
        std::atomic<bool> seekReset { true };
        std::atomic<bool> sessionRunning { false };
        double sequenceEndSamples = 0.0;
        Project lastProjectCopy;
        juce::MidiBuffer offlineEmptyMidi;
        int maxBufferSamples = 4096;

        // master 处理
        juce::AudioBuffer<float> masterBuf, auxABuf, auxBBuf;
        float masterSmoothL = 0.85f, masterSmoothR = 0.85f;
        float masterLpLow[2] { 0, 0 }, masterLpHigh[2] { 0, 0 };
        double masterRmsSmoothed = 0.0, masterPeakSmoothed = 0.0;
        std::atomic<float> masterMeterPeak { -90.0f }, masterMeterLevel { -90.0f };
        std::atomic<bool> masterClipping { false };
        std::unique_ptr<BuiltinFx> masterAuxReverb, masterAuxDelay;

        // live synth
        juce::MidiMessageCollector midiCollector;
        struct Voice
        {
            bool active = false;
            int pitch = 60;
            double phase = 0.0, phaseInc = 0.0;
            float env = 0.0f;
            juce::ADSR adsr; juce::ADSR::Parameters adsrParams { 0.005f, 0.12f, 0.65f, 0.25f };
            float velocity = 0.8f;
        };
        std::array<Voice, 16> voices;
        juce::AudioBuffer<float> liveBuf;
        int liveTrackIndex = -1; // 受 armed 状态动态选择
        std::map<int, std::pair<double, int>> openRecordingNotes;
        std::vector<MidiNote> recordedNotes;
        mutable juce::CriticalSection recordLock;
        std::atomic<int> midiFlashTicks { 0 };
        std::atomic<int> previewPitch { -1 }, previewVelocity { 100 };
        int previewVoiceIdx = -1;
        int previewFramesLeft = 0;
        mutable juce::String midiLastText;
        mutable juce::CriticalSection midiTextLock;

        // 离线渲染状态保存在类成员中的临时参数
        double offlineStep = 0.0;

        void renderMixBlock(int numSamples, int64_t blockStartSample, float* const* outputs, int numOutputs, bool captureMaster, const juce::MidiBuffer& incomingMidi);
        void processTrackFx(TrackRender& tr, juce::AudioBuffer<float>& buf, juce::MidiBuffer* midi = nullptr);
        void processFxNode(FxNode& node, juce::AudioBuffer<float>& buf, juce::MidiBuffer* midi);
        void computeMeters(TrackRender& tr, const juce::AudioBuffer<float>& buf, int n);
        void renderLiveVoices(int numSamples, juce::AudioBuffer<float>& out);
        std::shared_ptr<juce::AudioBuffer<float>> loadAssetBuffer(const juce::String& assetId);
        std::shared_ptr<juce::AudioBuffer<float>> renderMidiClipBuffer(const Clip& clip, double projectBpm, const juce::String& role);
        void buildTrackFx(TrackRender& tr, const Track& t, double sr, int block);
        std::unique_ptr<FxNode> makeFxNode(const EffectSlot& slot, double sr, int block, bool isInstrument);
        void buildVstInstrumentEdges(TrackRender& tr, const Track& t, double sr, int block);
        void resetFxStates();
        void resetTransportStateForSeek();
        void updateAnySolo(const Project& p);
    };
}