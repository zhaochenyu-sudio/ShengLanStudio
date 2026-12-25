#pragma once
#include "AppModel.h"
#include "ProjectStore.h"

namespace sl
{
    struct AlsExportStats
    {
        int tracks = 0;
        int midiClips = 0;
        int audioClips = 0;
        int notes = 0;
        int devicesExported = 0;
        int devicesSkipped = 0;
        int warpedClips = 0;
        int samplesCopied = 0;
        juce::StringArray warnings;
    };

    // 将声澜 Studio 原生工程反向导出为 Ableton Live 12 工程（.als，gzip XML）。
    // 支持轨道/片段/音符/音频采样/Warp 标记/循环区间/工程速度拍号调性，
    // 并将声澜内置效果器映射回 Live 原生设备骨架。
    bool exportAlsFile(const juce::File& destFile,
                       const Project& project,
                       const ProjectStore& store,
                       const juce::File& resourceDir,
                       AlsExportStats& stats,
                       juce::String* error = nullptr);
}