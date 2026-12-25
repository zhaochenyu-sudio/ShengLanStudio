#pragma once
#include "../AppModel.h"
#include "../ProjectStore.h"
#include "Theme.h"

namespace sl::ui
{
    // 双模式 Clip 编辑器（对标 Ableton Live 下半屏的 Clip View）：
    //  - MIDI：多选/框选、绘制、拖动/缩放、力度轨、量化、人性化、移调、音阶高亮、
    //          复制/粘贴/再制、撤销/重做、缩放/滚动、音符试听、可变片段长度
    //  - Audio：全素材波形、片段起止手柄、选区裁剪、增益/淡入淡出、倒放、规范化、撤销/重做、缩放
    class ClipEditor : public juce::Component
    {
    public:
        explicit ClipEditor(ProjectStore& store);
        ~ClipEditor() override = default;

        void setTarget(Project* project, int trackIndex, const juce::String& clipId);
        void clearTarget();
        Clip* getClip() const;
        void refreshFromSelection();
        void setPlayheadBeats(double beats);
        // 无界面自检：直接走 Warp 标记添加/拖动计算/删除/撤销链路（与鼠标回调共用实现）
        juce::String runWarpInteractionSmoke();

        std::function<void()> onEdited;
        std::function<void(const juce::String&)> onStatus;
        std::function<void(int, int)> onAuditionNote; // pitch, velocity

        void paint(juce::Graphics&) override;
        void resized() override;
        void mouseDown(const juce::MouseEvent&) override;
        void mouseDrag(const juce::MouseEvent&) override;
        void mouseUp(const juce::MouseEvent&) override;
        void mouseDoubleClick(const juce::MouseEvent&) override;
        void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
        bool keyPressed(const juce::KeyPress&) override;

    private:
        static constexpr int kHeaderH = 66;
        static constexpr int kKeysW = 58;
        static constexpr int kRulerH = 22;
        static constexpr int kRowH = 12;
        static constexpr int kVelH = 56;

        ProjectStore& store;
        Project* project = nullptr;
        int trackIndex = -1;
        juce::String clipId;

        // 通用
        std::vector<Clip> undoStack, redoStack;
        std::vector<MidiNote> copiedNotes;
        double playheadBeat = 0.0;
        double lastPlayheadPaintMs = 0.0;

        // MIDI 状态
        std::vector<int> selectedNotes;
        bool selectTool = false;
        double snapBeats = 0.25;
        bool scaleHighlight = true;
        double pixelsPerBeat = 96.0;
        double viewStartBeat = 0.0;
        int lowPitch = 45;
        int pasteCount = 0;

        // 音频状态
        juce::String loadedAssetId;
        std::vector<float> waveMin, waveMax;
        double audioDurationSec = 0.0, audioSampleRate = 48000.0, audioFilePeak = 0.0;
        int audioChannels = 2;
        bool waveLoaded = false;
        double pixelsPerSec = 48.0, viewStartSec = 0.0;
        bool audioSelActive = false;
        double audioSelStartSec = 0.0, audioSelEndSec = 0.0;
        bool audioSliderDragging = false;
        double lastSliderUndoMs = -1.0e9;

        // 拖拽状态
        enum class DragMode { None, MoveNotes, ResizeNote, Marquee, Velocity, AudioSelect, AudioTrimStart, AudioTrimEnd, WarpMarker };
        DragMode dragMode = DragMode::None;
        int dragWarpIndex = -1;
        double dragWarpOrigBeat = 0.0;
        struct NoteSnap { int index = -1; MidiNote note; };
        std::vector<NoteSnap> dragOriginals;
        double dragStartBeat = 0.0, dragStartSec = 0.0;
        int dragStartY = 0, dragStartPitch = 60, resizeAnchor = -1;
        double dragOrigOffset = 0.0, dragOrigDur = 0.0;
        juce::Point<int> marqueeStart { 0, 0 }, marqueeEnd { 0, 0 };
        bool marqueeAdd = false;
        std::vector<int> marqueeBaseSelection;
        bool dragUndoPushed = false;
        bool dragChanged = false;
        bool dragCreatedNew = false;

        // 控件
        juce::Label titleLabel;
        juce::TextButton undoBtn { "撤销" }, redoBtn { "重做" };
        juce::TextButton zoomOutBtn { "－" }, zoomFitBtn { "适应" }, zoomInBtn { "＋" };

        // MIDI 控件
        juce::TextButton drawToolBtn { "绘制" }, selectToolBtn { "选择" };
        juce::TextButton copyBtn { "复制" }, pasteBtn { "粘贴" }, delBtn { "删除" };
        juce::ComboBox snapCombo;
        juce::TextButton scaleBtn { "音阶" }, quantBtn { "量化" }, humanBtn { "人性化" };
        juce::Label velLabel;
        juce::Slider velSlider;
        juce::TextButton transDownBtn { "− 半音" }, transUpBtn { "+ 半音" };
        juce::TextButton lenMinusBtn { "长度 −" }, lenPlusBtn { "长度 +" };
        juce::TextButton selectAllBtn { "全选" }, dupBtn { "再制" }, legatoBtn { "连奏" };

        // Audio 控件
        juce::TextButton normalizeBtn { "规范化" }, reverseBtn { "反转" };
        juce::TextButton cropBtn { "裁剪选区" }, clearSelBtn { "清除选区" }, resetClipBtn { "重置" };
        juce::TextButton warpBtn { "Warp" }, warpResetBtn { "重置映射" };
        juce::Label gainLabel, fadeInLabel, fadeOutLabel;
        juce::Slider gainSlider, fadeInSlider, fadeOutSlider;

        // 几何
        juce::Rectangle<int> midiGridArea() const;
        juce::Rectangle<int> velArea() const;
        juce::Rectangle<int> audioWaveArea() const;
        int midiRows() const;
        int yToPitch(int y) const;
        int pitchToY(int pitch) const;
        double xToBeat(int x) const;
        float beatToX(double beat) const;
        juce::Rectangle<float> noteRect(const MidiNote& n) const;
        double clipLen() const;
        double snapValue() const;
        double snapBeat(double b) const;
        int noteAt(int x, int y) const;
        int noteNearVelX(int x) const;
        double audioSecToX(double sec) const;
        double xToAudioSec(int x) const;
        double fitPixelsPerBeat() const;
        double fitPixelsPerSec() const;
        double audioVisibleSec() const;
        void clampMidiView();
        void clampAudioView();
        bool warpActive(const Clip& c) const { return c.kind == "audio" && c.warpEnabled && c.warpMarkers.size() >= 2; }
        double clipOutputDuration(const Clip& c) const;
        double audioTimelineExtent() const;
        double clipOutputEndBeat(const Clip& c) const;
        double warpOutputSecForMarker(const Clip& c, const WarpPoint& m) const;
        float warpMarkerX(const Clip& c, const WarpPoint& m) const;
        int warpMarkerAt(const Clip& c, int x) const;
        void toggleWarp();
        void resetWarpMap();
        int addWarpMarkerAtOutputSec(double outputSec);
        bool computeWarpMarkerDragBeat(int index, double visualOutputSec, bool bypassSnap, double& newBeat) const;
        void deleteWarpMarker(int index);
        void showWarpMenu(int screenX, int screenY, double outputSec);

        // 绘制
        void drawMidi(juce::Graphics& g, Clip& c);
        void drawAudio(juce::Graphics& g, Clip& c);
        void drawEmpty(juce::Graphics& g, const juce::String& msg);
        void drawAudioSliderLabels(juce::Graphics& g);
        void parseScale(bool inScale[12], int& root, bool& minor) const;
        static juce::String pitchName(int p);
        static bool isBlackKey(int p);

        // 选择与编辑
        bool isSelected(int idx) const;
        void setSingleSelection(int idx);
        void toggleSelection(int idx);
        void selectAll();
        void clearSelection();
        void syncSelectionUi();
        void pushUndo();
        void restoreClip(const Clip& snapshot);
        void finishEdit(const juce::String& statusMsg);
        void undo();
        void redo();
        void applyTool(bool select);
        void deleteSelected();
        void quantizeSelected();
        void humanizeSelected();
        void transposeSelected(int semis);
        void changeLength(int deltaBeats);
        void copySelected();
        void pasteNotes();
        void duplicateSelected();
        void legatoSelected();
        void nudgeSelected(double beats, int semis);
        void normalizeClip();
        void reverseClip();
        void cropToSelection();
        void resetAudioClip();
        void syncAudioSliders();
        void syncMidiControls();
        void updateTitleLabel();
        void updateControlState();
        void layoutHeader();
        void fitMidiZoom();
        void fitAudioZoom();
        void zoomMidiBy(double factor, double anchorBeat, int anchorX);
        void zoomAudioBy(double factor, double anchorSec);
        void ensureSliderUndo();
        void loadWaveForClip(const Clip& c);
        double nowMs() const;
    };
}