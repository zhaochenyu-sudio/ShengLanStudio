#pragma once
#include "AppModel.h"
#include "ProjectStore.h"

namespace sl
{
    struct AlsImportStats
    {
        int tracks = 0;
        int midiTracks = 0;
        int audioTracks = 0;
        int midiClips = 0;
        int audioClips = 0;
        int notes = 0;
        int audioAssets = 0;
        int missingSamples = 0;
        int skippedDisabled = 0;
        int sessionClips = 0;
        int loopedClipsExpanded = 0;
        int devicesMapped = 0;
        int devicesPlaceholder = 0;
        juce::StringArray warnings;
        juce::String sourceVersion;
    };

    // 将 Ableton Live 12 的 .als 工程导入为声澜 Studio 的原生 Project。
    // 支持：BPM/拍号/调式/循环区间、MIDI/音频轨道（音量/声像/静音/独奏/颜色）、
    // 编排视图与 Session 视图片段、MIDI 音符（含循环展开与切片内容窗口）、
    // 音频片段（自动查找相对路径采样并导入为工程素材）。
    // 音频片段的 Warp 映射会保留并在引擎内按映射拉伸；Live 原生设备会映射到声澜内置效果器，
    // 无法等价映射的设备/机架/乐器以占位设备保留在轨道设备链中（不参与声澜音频处理）。
    bool importAlsFile(const juce::File& alsFile,
                       const ProjectStore& store,
                       Project& outProject,
                       AlsImportStats& stats,
                       juce::String* error = nullptr);
}