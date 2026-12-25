#pragma once
#include <JuceHeader.h>
#include <vector>

namespace sl
{
    enum class LaunchpadFamily
    {
        Modern,   // Launchpad X / Mini MK3 / Pro MK3：Programmer Mode，8x8 notes 11..88，Note On 颜色
        Mk2,      // Launchpad MK2：4x4 象限音符布局，RGB SysEx
        ProMk1,   // Launchpad Pro（MK1）：4x4 象限音符布局，RGB SysEx
        Classic   // Launchpad 初代 / S / Mini MK1：XY 布局 notes 0..119，三色速度调色板
    };

    struct LaunchpadPreset
    {
        const char* id;
        const char* name;
        const char* summary;
        LaunchpadFamily family;
        int sysexProductId;          // 0 表示无模式切换 SysEx（经典款）
        bool proMk3Extras;           // 底部 1..8 Track Control、左侧功能键、80/70 导航
    };

    inline const std::vector<LaunchpadPreset>& launchpadPresets()
    {
        static const std::vector<LaunchpadPreset> list = {
            { "pro_mk3",  "Launchpad Pro MK3",      "8x8 打击垫 + 右侧场景键 + 底排 8 轨控制键 · RGB Programmer", LaunchpadFamily::Modern, 0x0E, true },
            { "x",        "Launchpad X",            "8x8 打击垫 + 右侧 8 场景键 + 顶排 8 功能键 · RGB Programmer", LaunchpadFamily::Modern, 0x0C, false },
            { "mini_mk3", "Launchpad Mini MK3",     "8x8 打击垫 + 右侧 8 场景键 + 顶排 8 功能键 · RGB Programmer", LaunchpadFamily::Modern, 0x0D, false },
            { "mk2",      "Launchpad MK2",          "10 进制网格 11..88 · 顶排 CC 104-111 · 128 色 Note 调色板", LaunchpadFamily::Mk2, 0x18, false },
            { "pro_mk1",  "Launchpad Pro（MK1）",   "4x4 象限布局 · 右侧 8 场景键 + 顶排 8 功能键 · RGB SysEx", LaunchpadFamily::ProMk1, 0x10, false },
            { "s",        "Launchpad S",            "经典 XY 布局 · 三色灯 · 顶排 CC 104-111", LaunchpadFamily::Classic, 0, false },
            { "mini_mk1", "Launchpad Mini（MK1）",  "经典 XY 布局 · 三色灯 · 顶排 CC 104-111", LaunchpadFamily::Classic, 0, false },
            { "classic",  "Launchpad（初代 MK1）",   "经典 XY 布局 · 三色灯 · 顶排 CC 104-111", LaunchpadFamily::Classic, 0, false }
        };
        return list;
    }

    inline int launchpadPresetCount() { return (int)launchpadPresets().size(); }

    inline int findLaunchpadPresetById(const juce::String& id)
    {
        const auto& ps = launchpadPresets();
        for (int i = 0; i < (int)ps.size(); ++i)
            if (id.equalsIgnoreCase(ps[(size_t)i].id)) return i;
        return -1;
    }

    inline int autoDetectLaunchpadPreset(const juce::String& deviceName)
    {
        const auto s = deviceName.toLowerCase();
        if (s.contains("lppromk3") || s.contains("pro mk3") || s.contains("lpp mk3")) return findLaunchpadPresetById("pro_mk3");
        if (s.contains("lpx") || s.contains("launchpad x")) return findLaunchpadPresetById("x");
        if (s.contains("lppminimk3") || s.contains("mini mk3")) return findLaunchpadPresetById("mini_mk3");
        if (s.contains("mk2") || s.contains("lppmk2")) return findLaunchpadPresetById("mk2");
        if (s.contains("pro") || s.contains("lppmk") || s.contains("lppro")) return findLaunchpadPresetById("pro_mk1");
        if (s.contains("launchpad s")) return findLaunchpadPresetById("s");
        if (s.contains("mini")) return findLaunchpadPresetById("mini_mk1");
        if (s.contains("launchpad") || s.contains("novation lp")) return findLaunchpadPresetById("classic");
        return -1;
    }

    // rowFromBottom: 0 = 最下面一行，7 = 最上面一行；col: 0 = 最左列。
    inline int launchpadGridNote(const LaunchpadPreset& p, int rowFromBottom, int col)
    {
        rowFromBottom = juce::jlimit(0, 7, rowFromBottom);
        col = juce::jlimit(0, 7, col);
        switch (p.family)
        {
            case LaunchpadFamily::Modern:
            case LaunchpadFamily::Mk2:
                return 11 + rowFromBottom * 10 + col;
            case LaunchpadFamily::ProMk1:
                return 36 + rowFromBottom * 4 + (col / 4) * 32 + (col % 4);
            case LaunchpadFamily::Classic:
            default:
                return (7 - rowFromBottom) * 16 + col;
        }
    }

    // rowFromTop: 0 = 最上面的场景（Live 的第 1 个场景）。
    inline int launchpadSceneNote(const LaunchpadPreset& p, int rowFromTop)
    {
        rowFromTop = juce::jlimit(0, 7, rowFromTop);
        if (p.family == LaunchpadFamily::Classic) return 8 + rowFromTop * 16;
        return 89 - rowFromTop * 10;
    }

    // 把入站的打击垫/场景音符反解为逻辑坐标。找到返回 true。
    inline bool decodeLaunchpadGridNote(const LaunchpadPreset& p, int note, int& trackCol, int& sceneRow)
    {
        for (int r = 0; r < 8; ++r)
        {
            if (note == launchpadSceneNote(p, r)) { sceneRow = r; trackCol = -1; return true; }
            for (int c = 0; c < 8; ++c)
            {
                if (note == launchpadGridNote(p, 7 - r, c)) { sceneRow = r; trackCol = c; return true; }
            }
        }
        return false;
    }
}