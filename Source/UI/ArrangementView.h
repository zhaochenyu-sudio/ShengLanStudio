#pragma once
#include "../AppModel.h"
#include "../ProjectStore.h"
#include "Theme.h"
#include <map>

namespace sl::ui
{
    class ArrangementView : public juce::Component
    {
    public:
        explicit ArrangementView(ProjectStore& store);
        ~ArrangementView() override = default;

        void setProject(Project* p);
        Project* getProject() const { return project; }
        ProjectStore& getStore() { return store; }

        void setPlayhead(double beats, bool isPlayingNow);
        void advanceFollow(); // 30Hz 平滑跟随

        int getSelectedTrack() const { return selectedTrack; }
        void setSelectedTrack(int idx, bool notify = true);
        int getSelectedClipTrack() const { return selectedClipTrack; }
        const juce::String& getSelectedClipId() const { return selectedClipId; }
        void setSelectedClip(int trackIdx, const juce::String& clipId, bool notify = true);
        Clip* getSelectedClip();
        Track* getSelectedTrackPtr();

        void setAutoFollow(bool on);
        bool isAutoFollow() const { return autoFollow; }
        void setZoom(double pixelsPerBeatValue, double anchorBeat = -1.0);
        double getZoom() const { return pixelsPerBeat; }
        void zoomBy(double factor);
        double getSnapBeats() const;
        void refreshPeaks();

        std::function<void()> onProjectEdited;      // 需要重建引擎（片段改动）
        std::function<void()> onLiveParamChanged;   // 仅参数/静音/独奏/AI 锁定变化
        std::function<void(double)> onSeek;
        std::function<void()> onSelectionChanged;
        std::function<void(const juce::String&)> onStatus;

        void paint(juce::Graphics&) override;
        void resized() override;
        void mouseDown(const juce::MouseEvent&) override;
        void mouseDrag(const juce::MouseEvent&) override;
        void mouseUp(const juce::MouseEvent&) override;
        void mouseDoubleClick(const juce::MouseEvent&) override;
        void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
        bool keyPressed(const juce::KeyPress&) override;

    private:
        static constexpr int kToolbarH = 36;
        static constexpr int kRulerH = 26;
        static constexpr int kHeaderW = 218;
        static constexpr int kTrackH = 70;
        static constexpr int kScrollH = 12;

        ProjectStore& store;
        Project* project = nullptr;
        int selectedTrack = 0, selectedClipTrack = -1;
        juce::String selectedClipId;
        double pixelsPerBeat = 38.0;
        double viewStartBeats = 0.0;
        double followTarget = 0.0;
        double playheadBeats = 0.0;
        bool playingNow = false;
        bool autoFollow = true;
        double scrollY = 0.0;
        double snapBeats = 0.25;
        std::map<juce::String, std::vector<float>> peaks;
        juce::AudioFormatManager formatManager;

        enum class DragMode { None, MoveClip, ResizeClip, Scrub, ScrollH, ScrollV };
        DragMode dragMode = DragMode::None;
        double dragStartBeat = 0.0, dragInitialStart = 0.0, dragInitialLen = 0.0, dragInitialOffset = 0.0, dragInitialDur = 0.0;
        double dragInitialScrollY = 0.0, dragInitialViewStart = 0.0;
        int dragTrack = -1;
        juce::String dragClipId;
        bool dragChanged = false;

        juce::TextButton addMidiClipBtn { "＋ MIDI 片段" };
        juce::TextButton addAudioTrackBtn { "＋ 音频轨" };
        juce::TextButton addMidiTrackBtn { "＋ MIDI 轨" };
        juce::TextButton zoomOutBtn { "－" };
        juce::TextButton zoomInBtn { "＋" };
        juce::TextButton followBtn { "平滑跟随" };
        juce::ComboBox snapCombo;
        juce::ComboBox zoomCombo;

        juce::Rectangle<int> timelineArea() const;
        juce::Rectangle<int> lanesArea() const;
        juce::Rectangle<int> rulerArea() const;
        juce::Rectangle<int> scrollArea() const;
        int trackAtY(int y) const;
        int trackY(int idx) const;
        double xToBeat(int x) const;
        float beatToX(double beat) const;
        double snapBeat(double b) const;
        double clipLengthBeats(const Clip& c) const;
        Clip* findClip(int trackIdx, const juce::String& clipId);
        juce::Rectangle<float> clipRect(int trackIdx, const Clip& c) const;
        void drawTrackHeader(juce::Graphics&, int idx, juce::Rectangle<int> r);
        void drawRuler(juce::Graphics&);
        void drawClip(juce::Graphics&, int trackIdx, const Clip& c, juce::Rectangle<float> r, juce::Colour col);
        void drawScrollbarH(juce::Graphics&);
        double totalBeats() const;
        double visibleBeats() const;
        void clampScroll();
        void addMidiClip();
        void addTrack(const juce::String& kind);
        void deleteSelectedClip();
    };
}