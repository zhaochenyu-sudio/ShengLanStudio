#pragma once
#include <cmath>
#include <algorithm>

// 时间线统一单位约定（全工程共享）：
//   - Project/Clip/MidiNote 所有位置与长度字段均为「拍」（beat，0 起始，4/4 下第 1 小节起点为 0）
//   - 用户界面/口述的「第 N 拍」为 1 起始：第 17 拍 => 内部 16.0 拍 => 4/4 第 5 小节第 1 拍
//   - Ableton Live .als 的 Time / CurrentStart / CurrentEnd 以及 Warp 标记 BeatTime 同样是「拍」
//   - 非 Warp 音频片段在 Live 里的 Loop/LoopStart、LoopEnd、StartRelative 是「秒」
// 该文件集中放置拍↔小节换算，避免导入、导出、界面各自重复实现出现倍率偏差。
namespace sl
{
    inline double barLengthBeats(int timeSigNum, int timeSigDen)
    {
        return std::max(0.25, (double)timeSigNum * 4.0 / (double)std::max(1, timeSigDen));
    }

    // 1 起始的「第 N 拍」→ 内部 0 起始拍位置。例：第 17 拍 => 16.0（4/4 第 5 小节第 1 拍）
    inline double beatOrdinal1BasedToIndex(int ordinal1Based)
    {
        return (double)(ordinal1Based - 1);
    }

    // 0 起始拍位置 → 1 起始小节号（4/4：16.0 => 第 5 小节）
    inline int beatToBar1Based(double beatIndex, double barLen)
    {
        const double b = std::max(0.0, beatIndex);
        return (int)std::floor(b / barLen + 1.0e-9) + 1;
    }

    // 0 起始拍位置 → 小节内 1 起始拍号（4/4：16.0 => 第 1 拍，17.0 => 第 2 拍）
    inline int beatToBeatInBar1Based(double beatIndex, double barLen)
    {
        const double b = std::max(0.0, beatIndex);
        const double bar = std::floor(b / barLen + 1.0e-9);
        const double inBar = std::max(0.0, b - bar * barLen);
        return (int)std::floor(inBar + 1.0e-9) + 1;
    }

    inline double barStartBeat(double beatIndex, double barLen)
    {
        const double b = std::max(0.0, beatIndex);
        return std::floor(b / barLen + 1.0e-9) * barLen;
    }

    // Ableton Live MIDI 片段的内容坐标以「片段所在小节的起点」为 0：
    // LoopStart = 片段起点在当前小节内的偏移，MidiNoteEvent.Time = 该偏移 + 片段内局部拍。
    inline double liveMidiLoopOffset(double clipStartBeats, double barLen)
    {
        const double s = std::max(0.0, clipStartBeats);
        double off = s - barStartBeat(s, barLen);
        if (off < 1.0e-7) off = 0.0;
        return off;
    }
}