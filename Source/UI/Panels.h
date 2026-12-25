#pragma once
#include "../AppModel.h"
#include "../ProjectStore.h"
#include "../AudioEngine.h"
#include "../VstHost.h"
#include "../MidiControl.h"
#include "../Neural.h"
#include "../LocalComposer.h"
#include "Theme.h"

namespace sl::ui
{
    void closeDialogFor(juce::Component* content);
    void showDialog(juce::Component* parent, const juce::String& title, juce::Component* content, int w, int h);
    bool loadAssetAudio(const ProjectStore& store, const juce::String& assetId, juce::AudioBuffer<float>& out, int& outSampleRate);

    // ===================== 右侧检查器 / 效果链 =====================
    class InspectorPanel : public juce::Component
    {
    public:
        InspectorPanel(AudioEngine& engine, VstHost& vst, ProjectStore& store);
        ~InspectorPanel() override = default;

        void setProject(Project* p);
        void setSelectedTrack(int idx);
        void refresh();
        bool isMasterMode() const { return masterMode; }

        std::function<void()> onProjectEdited;
        std::function<void()> onLiveParamChanged;
        std::function<void()> onRequestVstEffect;
        std::function<void()> onRequestVstInstrument;
        // 将设备打开请求路由到底部设备链（小界面内嵌 / 大界面独立窗口）
        std::function<void(bool isInstrument, const juce::String& slotId, bool master)> onOpenSlot;
        std::function<void(const juce::String&)> onStatus;

        void paint(juce::Graphics&) override;
        void resized() override;
        void mouseDown(const juce::MouseEvent&) override;
        void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    private:
        struct Row { bool isInstrument = false; int slotIndex = 0; juce::Rectangle<int> rect; };
        AudioEngine& engine;
        VstHost& vst;
        ProjectStore& store;
        Project* project = nullptr;
        int selectedTrack = -1;
        bool masterMode = false;
        int listScroll = 0;

        juce::TextButton targetBtn { "目标：选中轨" };
        juce::TextButton aiLockBtn { "AI 锁定" };
        juce::TextButton vstFxBtn { "＋ VST3 效果" };
        juce::TextButton vstInstBtn { "＋ VST3 音色" };
        juce::TextButton addBuiltinBtn { "＋" };
        juce::ComboBox builtinCombo;

        std::vector<EffectSlot>* targetList() const;
        std::vector<Row> buildRows();
        juce::Rectangle<int> listRect() const;
        void addBuiltin();
        void openSlot(bool isInstrument, int slotIndex);
    };

    // ===================== 音频设置 =====================
    class AudioSettingsPanel : public juce::Component
    {
    public:
        explicit AudioSettingsPanel(AudioEngine& engine);
        ~AudioSettingsPanel() override = default;

        std::function<void(const juce::String&)> onStatus;
        void paint(juce::Graphics&) override;
        void resized() override;

    private:
        AudioEngine& engine;
        juce::ComboBox typeCombo, outputCombo, inputCombo, rateCombo, bufferCombo;
        juce::TextButton refreshBtn { "刷新" };
        juce::TextButton applyBtn { "应用并重启音频设备" };
        juce::TextButton asioPanelBtn { "打开 ASIO 驱动控制面板" };
        juce::TextButton quickAsioBtn { "一键启用 ASIO 低延迟" };
        juce::Label statusLabel;
        bool filling = false;
        bool applying = false;
        juce::String appliedStatus;
        void fillFromDevice();
        void applySettings();
        void applyFromCombo();
        void openDriverPanel();
        void enableBestAsio();
    };

    // ===================== VST3 插件浏览器 =====================
    class PluginBrowserPanel : public juce::Component, private juce::ListBoxModel
    {
    public:
        explicit PluginBrowserPanel(VstHost& host);
        ~PluginBrowserPanel() override;

        std::function<void(const juce::PluginDescription&, bool asInstrument)> onAdd;
        std::function<void(const juce::String&)> onStatus;

        void paint(juce::Graphics&) override;
        void resized() override;

        int getNumRows() override;
        void paintListBoxItem(int row, juce::Graphics&, int width, int height, bool selected) override;
        void selectedRowsChanged(int lastRowSelected) override;
        void listBoxItemDoubleClicked(int row, const juce::MouseEvent&) override;

    private:
        VstHost& vst;
        juce::TextEditor searchBox;
        juce::ComboBox filterCombo;
        juce::TextButton scanBtn { "扫描本机 VST3" };
        juce::TextButton addFxBtn { "作为效果器加入选中轨" };
        juce::TextButton addInstBtn { "作为音色插件加入选中 MIDI 轨" };
        juce::Label statusLabel;
        juce::ListBox listBox;
        std::vector<juce::PluginDescription> filtered;
        std::shared_ptr<std::atomic<bool>> alive;
        bool scanningUi = false;

        void refilter();
        void startScan();
        void addSelected(bool asInstrument);
    };

    // ===================== MIDI 设备与控台 =====================
    class MidiPanel : public juce::Component, private juce::Timer
    {
    public:
        MidiPanel(MidiControl& midi, AudioEngine& engine, std::function<int()> getSelectedTrack);
        ~MidiPanel() override;

        std::function<void(const juce::String&)> onStatus;
        void paint(juce::Graphics&) override;
        void resized() override;
        void timerCallback() override;

    private:
        MidiControl& midi;
        AudioEngine& engine;
        std::function<int()> getSelectedTrack;
        juce::ComboBox presetCombo;
        juce::Label presetInfoLabel;
        juce::TextButton refreshBtn { "刷新设备" };
        juce::TextButton openInputsBtn { "打开全部 MIDI 输入" };
        juce::TextButton openLpBtn { "连接 Launchpad（Live 双模式）" };
        juce::TextButton resendBtn { "重发 LED 模板" };
        juce::TextButton learnBtn { "MIDI 学习" };
        juce::ComboBox learnCombo;
        juce::TextEditor deviceText;
        juce::Label rawLabel;
        int openInputs = 0, openOutputs = 0, lpInputs = 0;
        void refreshPresetInfo();
    };

    // ===================== AI 创作（本地五轨生成） =====================
    class GeneratorDialog : public juce::Component
    {
    public:
        GeneratorDialog();
        ~GeneratorDialog() override = default;

        std::function<void(ComposeResult)> onDone;
        std::function<void(const juce::String&)> onStatus;
        void paint(juce::Graphics&) override;
        void resized() override;

    private:
        juce::TextEditor promptEditor;
        juce::ComboBox styleCombo, keyCombo, barsCombo, qualityCombo;
        juce::Slider bpmSlider, seedSlider;
        juce::TextButton genBtn { "生成五轨分轨" };
        juce::Label statusLabel;
        double progress = 0.0;
        juce::ProgressBar progressBar { progress };
        bool busy = false;
        std::shared_ptr<std::atomic<bool>> alive;
        void startGenerate();
    };

    // ===================== 神经网络拆轨 =====================
    struct StemOutput
    {
        juce::String role, name;
        juce::AudioBuffer<float> buffer;
        int sampleRate = 44100;
    };
    struct SplitResult
    {
        bool ok = false;
        juce::String error;
        int sourceTrackIndex = -1;
        bool keepOriginal = true;
        std::vector<StemOutput> stems;
    };

    class SplitDialog : public juce::Component
    {
    public:
        SplitDialog(ProjectStore& store, NeuralProcessor& neural, Project& project, int defaultTrack);
        ~SplitDialog() override = default;

        std::function<void(SplitResult)> onFinished;
        std::function<void(const juce::String&)> onStatus;
        void paint(juce::Graphics&) override;
        void resized() override;

    private:
        ProjectStore& store;
        NeuralProcessor& neural;
        Project& project;
        juce::ComboBox trackCombo;
        juce::ToggleButton keepOriginalBtn { "保留原轨并静音（方便 A/B 对比）" };
        juce::TextButton runBtn { "开始 HT-Demucs 智能拆轨" };
        juce::Label statusLabel;
        double progress = 0.0;
        juce::ProgressBar progressBar { progress };
        bool busy = false;
        std::vector<int> trackIndices;
        std::shared_ptr<std::atomic<bool>> alive;
        void startSplit();
    };

    // ===================== Basic Pitch 转 MIDI =====================
    struct TranscribeResult
    {
        bool ok = false;
        juce::String error;
        int sourceTrackIndex = -1;
        juce::String trackName, role;
        double bpm = 120.0;
        bool quantize = true;
        bool drumsMode = false;
        std::vector<MidiNote> notes;
    };

    class TranscribeDialog : public juce::Component
    {
    public:
        TranscribeDialog(ProjectStore& store, NeuralProcessor& neural, Project& project, int defaultTrack);
        ~TranscribeDialog() override = default;

        std::function<void(TranscribeResult)> onFinished;
        std::function<void(const juce::String&)> onStatus;
        void paint(juce::Graphics&) override;
        void resized() override;

    private:
        ProjectStore& store;
        NeuralProcessor& neural;
        Project& project;
        juce::ComboBox trackCombo;
        juce::ToggleButton quantizeBtn { "量化到 1/16 网格" };
        juce::TextButton runBtn { "开始神经网络转 MIDI" };
        juce::Label statusLabel;
        double progress = 0.0;
        juce::ProgressBar progressBar { progress };
        bool busy = false;
        std::vector<int> trackIndices;
        std::shared_ptr<std::atomic<bool>> alive;
        void startTranscribe();
    };

    // ===================== 导出 =====================
    class ExportDialog : public juce::Component
    {
    public:
        ExportDialog(ProjectStore& store, AudioEngine& engine, Project& project);
        ~ExportDialog() override = default;

        std::function<void(const juce::String&)> onStatus;
        void paint(juce::Graphics&) override;
        void resized() override;

    private:
        ProjectStore& store;
        AudioEngine& engine;
        Project& project;
        juce::ComboBox formatCombo;
        juce::ToggleButton stemsBtn { "同时导出分轨（每个轨道单独 WAV 24-bit）" };
        juce::ToggleButton midiBtn { "同时导出 MIDI 文件（所有 MIDI 轨）" };
        juce::TextButton exportBtn { "开始导出" };
        juce::TextButton openFolderBtn { "打开导出目录" };
        juce::Label statusLabel;
        double progress = 0.0;
        juce::ProgressBar progressBar { progress };
        bool busy = false;
        juce::File outDir;
        std::shared_ptr<std::atomic<bool>> alive;
        void startExport();
    };
}