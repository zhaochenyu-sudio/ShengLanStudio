#pragma once
#include <JuceHeader.h>
#include "../AppModel.h"
#include "../AudioEngine.h"
#include "../ProjectStore.h"
#include "../SpecialistRuntime.h"
#include "../AudioAnalysis.h"
#include <atomic>

namespace sl::ui
{
    // 傻瓜舞台模式：不绑定硬件、流程图式节目单 + 节目属性 + 场景/气氛 AI 建议 + 通道主演标注。
    class StageModePanel : public juce::Component, private juce::Timer
    {
    public:
        StageModePanel(ProjectStore& store, AudioEngine& engine, Project& project);
        ~StageModePanel() override;

        void paint(juce::Graphics&) override;
        void resized() override;
        void mouseDown(const juce::MouseEvent&) override;

    private:
        struct Program
        {
            juce::String id, title, trackId;
            juce::String kind = "vocal";                 // vocal / instrument
            juce::String instrumentSource = "mic_acoustic"; // mic_acoustic / line_di
            juce::String volumePreference = "normal";    // normal / push_to_top
            double gapSec = 8.0;
            double fader = 0.80;
            juce::String analysisState = "pending"; // pending / running / done / failed
            TrackAudioAnalysis analysis;
            juce::String analysisError;
        };

        void refreshFromProject();
        void rebuildChannels();
        void layoutChannelRows();
        void selectProgram(int idx);
        void playProgram(int idx);
        void playNext();
        void stopPlayback();
        void requestAiPlan();
        void markEdited();
        void startAsyncAnalysis();
        bool anyAnalysisPending() const;
        const TrackAudioAnalysis* analysisForTrack(const juce::String& trackId) const;

        juce::Rectangle<int> programListRect() const;
        juce::Rectangle<int> programRowRect(int idx) const;
        juce::Rectangle<int> editPanelRect() const;
        juce::Rectangle<int> aiPanelRect() const;
        juce::Rectangle<int> channelPanelRect() const;

        ProjectStore& store;
        AudioEngine& engine;
        Project& project;

        std::vector<Program> programs;
        int selectedProgram = 0;
        int activeProgram = -1;
        bool autoAdvance = true;
        bool playing = false;
        double activeStartMs = 0.0;
        double activeDurationSec = 0.0;
        juce::String stageStatus = "待机：从左侧选择节目，点击「下一首」开始";
        juce::String activeInfo;

        juce::TextButton prevBtn { "上一首" };
        juce::TextButton nextBtn { "下一首" };
        juce::TextButton stopBtn { "停止" };
        juce::TextButton autoBtn { "自动衔接：开" };
        juce::TextButton aiBtn { "AI 排演建议" };
        juce::TextButton allLeadBtn { "全部设为主演" };
        juce::TextButton clearLeadBtn { "取消全部主演" };

        juce::TextEditor sceneEdit, atmosphereEdit, resultEdit;
        std::vector<std::unique_ptr<juce::TextEditor>> remarkEdits;
        std::vector<std::unique_ptr<juce::TextButton>> leadBtns;
        struct Channel
        {
            juce::String id, name, remark, trackId;
            bool lead = false;
        };
        std::vector<Channel> channels;

        std::shared_ptr<std::atomic<bool>> analysisCancel;
        std::shared_ptr<SpecialistRuntime> runtime;
        bool aiBusy = false;
        juce::String aiStatus;
        juce::String aiResult;

        void buildAndSendAi();
        void timerCallback() override;
    };
}