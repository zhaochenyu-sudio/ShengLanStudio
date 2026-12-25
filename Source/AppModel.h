#pragma once
#include <JuceHeader.h>
#include <map>
#include <vector>

namespace sl
{
    static const char* kAppName = "声澜 Studio";
    static const char* kAppVersion = "2.9.0";
    static const char* kProjectExtension = "aistudio";

    struct MidiNote
    {
        int pitch = 60;
        double startBeats = 0.0;
        double durationBeats = 1.0;
        int velocity = 90;
    };

    struct Asset
    {
        juce::String id, name, kind = "audio", role = "import";
        double durationSec = 0.0;
        int sampleRate = 44100;
        int channels = 2;
    };

    struct WarpPoint
    {
        double beat = 0.0;
        double sec = 0.0;
    };

    // 按 Warp 标记把“内容拍”映射为素材秒；与引擎/导入器一致：两端按首尾线段外推。
    inline double warpSecAtBeat(const std::vector<WarpPoint>& markers, double beat)
    {
        if (markers.size() < 2) return 0.0;
        const int last = (int)markers.size() - 1;
        int k = 0;
        if (beat >= markers[(size_t)last].beat) k = last - 1;
        else if (beat > markers[0].beat)
        {
            int lo = 0, hi = last;
            while (lo + 1 < hi)
            {
                const int mid = (lo + hi) / 2;
                if (markers[(size_t)mid].beat <= beat) lo = mid; else hi = mid;
            }
            k = lo;
        }
        const double b0 = markers[(size_t)k].beat, s0 = markers[(size_t)k].sec;
        const double b1 = markers[(size_t)k + 1].beat, s1 = markers[(size_t)k + 1].sec;
        if (b1 <= b0 + 1.0e-12) return s0;
        return s0 + (beat - b0) * (s1 - s0) / (b1 - b0);
    }

    struct Clip
    {
        juce::String id, name, kind = "audio", assetId;
        double startBeats = 0.0;
        double offsetSec = 0.0;
        double durationSec = 0.0;   // 音频片段时长
        double lengthBeats = 8.0;   // MIDI 片段长度
        double gain = 1.0;
        double fadeInSec = 0.0;
        double fadeOutSec = 0.0;
        bool reversed = false;      // 音频片段倒放（Live 风格 Clip 编辑）
        // Warp 时间拉伸：warpMarkers 把 clip 内容拍映射到素材文件秒；warpContentStartBeats 是编排起点的内容拍
        bool warpEnabled = false;
        double warpContentStartBeats = 0.0;
        std::vector<WarpPoint> warpMarkers;
        std::vector<MidiNote> notes;

        double endBeats(double bpm) const
        {
            if (kind == "midi") return startBeats + juce::jmax(0.25, lengthBeats);
            const double secPerBeat = 60.0 / juce::jmax(20.0, bpm);
            return startBeats + durationSec / secPerBeat;
        }
    };

    struct EffectSlot
    {
        juce::String id, type = "eq";
        bool bypass = false;
        juce::String pluginId, pluginName, pluginFormat;
        juce::String sourceDevice;      // 原始 Live 设备标签（映射来源/占位显示）
        bool placeholder = false;       // 仅展示的未映射 Live 设备，不参与音频处理
        juce::MemoryBlock state;
        std::map<juce::String, double> params;
    };

    struct Track
    {
        juce::String id, name, kind = "audio", role = "other";
        juce::String color = "#7C6CFF";
        double volume = 0.8;
        double pan = 0.0;
        bool muted = false, solo = false, armed = false, locked = false;
        bool aiLocked = false;
        double aiTrimDb = 0.0;
        double sendA = 0.0, sendB = 0.0;
        std::vector<Clip> clips;
        std::vector<EffectSlot> inserts;
        std::vector<EffectSlot> instruments; // MIDI 轨的 VSTi 音色插件
    };

    struct Project
    {
        juce::String id, name = "未命名工程", key = "C minor";
        double bpm = 120.0;
        int timeSigNum = 4, timeSigDen = 4;
        double masterVolume = 0.85;
        bool loopEnabled = false;
        double loopStartBeats = 0.0, loopEndBeats = 16.0;
        double masterAiTrimDb = 0.0;
        std::vector<EffectSlot> masterFx;
        std::vector<Track> tracks;
        std::map<juce::String, Asset> assets;
        double createdAt = 0.0, updatedAt = 0.0;
        int schemaVersion = 3;
        // 保存工程时记住旧版格式引用
        juce::String legacySourceDir;

        Track* findTrack(const juce::String& trackId)
        {
            for (auto& t : tracks) if (t.id == trackId) return &t;
            return nullptr;
        }
        const Track* findTrack(const juce::String& trackId) const
        {
            for (auto& t : tracks) if (t.id == trackId) return &t;
            return nullptr;
        }
    };

    inline juce::String newId(const juce::String& prefix)
    {
        return prefix + "_" + juce::String::toHexString(juce::Random::getSystemRandom().nextInt64()).paddedLeft('0', 12).substring(0, 12);
    }

    inline juce::Colour colourFromHex(const juce::String& hex, juce::Colour fallback = juce::Colour(0xff7c6cff))
    {
        if (hex.isEmpty()) return fallback;
        return juce::Colour::fromString(hex.startsWithChar('#') ? hex : "#" + hex);
    }

    inline double dbToGain(double db) { return std::pow(10.0, db / 20.0); }
    inline double gainToDb(double g) { return g > 1.0e-6 ? 20.0 * std::log10(g) : -120.0; }
    inline double clampd(double v, double lo, double hi) { return juce::jlimit(lo, hi, v); }
    inline float clampf(float v, float lo, float hi) { return juce::jlimit(lo, hi, v); }

    // 角色中文名
    inline juce::String roleLabel(const juce::String& role)
    {
        const auto r = role.toLowerCase();
        if (r == "drums" || r == "percussion") return "鼓组";
        if (r == "bass") return "贝斯";
        if (r == "chords" || r == "harmony" || r == "keys") return "和声";
        if (r == "pad" || r == "atmos") return "铺底";
        if (r == "lead") return "主旋律";
        if (r == "vocal" || r == "vocals") return "人声";
        if (r == "other") return "其他";
        if (r == "import") return "音频";
        if (r == "midi") return "MIDI";
        return role;
    }

    inline juce::String roleGroupName(const juce::String& role)
    {
        const auto r = role.toLowerCase();
        if (r == "drums" || r == "percussion") return "drums";
        if (r == "bass") return "bass";
        if (r == "chords" || r == "harmony" || r == "pad" || r == "atmos" || r == "keys") return "harmony";
        if (r == "lead" || r == "vocal" || r == "vocals" || r == "melody") return "lead";
        return "other";
    }

    inline juce::String defaultColorForRole(const juce::String& role)
    {
        const auto r = role.toLowerCase();
        if (r == "drums" || r == "percussion") return "#F5A524";
        if (r == "bass") return "#22D3EE";
        if (r == "chords" || r == "harmony" || r == "keys") return "#A78BFA";
        if (r == "pad" || r == "atmos") return "#60A5FA";
        if (r == "lead" || r == "melody") return "#FB7185";
        if (r == "vocal" || r == "vocals") return "#FB923C";
        if (r == "other") return "#34D399";
        if (r == "import") return "#38BDF8";
        return "#7C6CFF";
    }
}
