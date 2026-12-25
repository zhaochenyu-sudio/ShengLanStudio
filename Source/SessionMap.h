#pragma once
#include "AppModel.h"
#include <algorithm>
#include <vector>

namespace sl
{
    // Session 视图的 8x8 槽位映射：每轨把自身片段按编排起点排序后依次放入第 0..7 个场景槽。
    // 返回的是 track.clips 中的原始下标，引擎 Session 触发接口也用这个下标。
    inline std::vector<int> sessionClipOrder(const Track& t)
    {
        std::vector<int> order;
        order.reserve(t.clips.size());
        for (int i = 0; i < (int)t.clips.size(); ++i) order.push_back(i);
        std::stable_sort(order.begin(), order.end(), [&t](int a, int b)
        {
            const auto& ca = t.clips[(size_t)a];
            const auto& cb = t.clips[(size_t)b];
            if (std::abs(ca.startBeats - cb.startBeats) > 1.0e-6) return ca.startBeats < cb.startBeats;
            return ca.name < cb.name;
        });
        return order;
    }

    inline int sessionClipForRow(const Track& t, int row, int maxScenes = 8)
    {
        if (row < 0 || row >= maxScenes) return -1;
        auto order = sessionClipOrder(t);
        if (row >= (int)order.size()) return -1;
        return order[(size_t)row];
    }

    inline int sessionRowForClip(const Track& t, int clipIndex, int maxScenes = 8)
    {
        if (clipIndex < 0) return -1;
        auto order = sessionClipOrder(t);
        for (int r = 0; r < juce::jmin(maxScenes, (int)order.size()); ++r)
            if (order[(size_t)r] == clipIndex) return r;
        return -1;
    }

    inline juce::Colour sessionClipColour(const Track& t, const Clip& c)
    {
        juce::Colour base = colourFromHex(t.color);
        if (c.kind == "audio") base = base.interpolatedWith(juce::Colour(0xff38bdf8), 0.25f);
        return base;
    }
}