#include "AlsImporter.h"
#include "Dsp.h"
#include "TimelineUnits.h"
#include <algorithm>
#include <functional>
#include <set>

namespace sl
{
namespace
{
    // Ableton Live 10-12 调色板（70 色）
    static const char* kLivePalette[70] = {
        "#FF94A6", "#FFA529", "#CC9927", "#F7F47C", "#BFFB00", "#1AFF2F", "#25FFA8", "#5CFFE8", "#8BC5FF", "#5480E4", "#92A7FF", "#D86CE4", "#E553A0", "#FFFFFF",
        "#FF3636", "#F66C03", "#99724B", "#FFF034", "#87FF67", "#3DC300", "#00BFAF", "#19E9FF", "#10A4EE", "#007DC0", "#886CE4", "#B677C6", "#FF39D4", "#D0D0D0",
        "#E2675A", "#FFA374", "#D3AD71", "#EDFFAE", "#D2E498", "#BAD074", "#9BC48D", "#D4FDE1", "#CDF1F8", "#B9C1E3", "#CDBBE4", "#AE98E5", "#E5DCE1", "#A9A9A9",
        "#C6928B", "#B78256", "#99836A", "#BFBA69", "#A6BE00", "#7DB04D", "#88C2BA", "#9BB3C4", "#85A5C2", "#8393CC", "#A595B5", "#BF9FBE", "#BC7196", "#7B7B7B",
        "#AF3333", "#A95131", "#724F41", "#DBC300", "#85961F", "#539F31", "#0A9C8E", "#236384", "#1A2F96", "#2F52A2", "#624BAD", "#A34BAD", "#CC2E6E", "#3C3C3C"
    };

    static juce::XmlElement* childEl(juce::XmlElement* parent, const char* tag)
    {
        return parent != nullptr ? parent->getChildByName(tag) : nullptr;
    }

    static juce::XmlElement* pathEl(juce::XmlElement* root, std::initializer_list<const char*> path)
    {
        auto* e = root;
        for (auto* name : path)
        {
            e = childEl(e, name);
            if (e == nullptr) return nullptr;
        }
        return e;
    }

    static juce::String valueStr(juce::XmlElement* e, const juce::String& def = {})
    {
        if (e == nullptr) return def;
        if (e->hasAttribute("Value")) return e->getStringAttribute("Value", def);
        return def;
    }

    static double valueNum(juce::XmlElement* e, double def)
    {
        if (e == nullptr) return def;
        if (!e->hasAttribute("Value")) return def;
        const auto s = e->getStringAttribute("Value").trim();
        if (s.isEmpty()) return def;
        if (s.equalsIgnoreCase("true")) return 1.0;
        if (s.equalsIgnoreCase("false")) return 0.0;
        if (!s.containsOnly("0123456789+-.eE")) return def;
        const double v = s.getDoubleValue();
        return std::isfinite(v) ? v : def;
    }

    static bool valueBool(juce::XmlElement* e, bool def)
    {
        if (e == nullptr) return def;
        const auto s = valueStr(e).trim().toLowerCase();
        if (s == "true" || s == "1") return true;
        if (s == "false" || s == "0") return false;
        return def;
    }

    static double childNum(juce::XmlElement* parent, const char* tag, double def)
    {
        return valueNum(childEl(parent, tag), def);
    }

    static juce::String childStr(juce::XmlElement* parent, const char* tag, const juce::String& def = {})
    {
        auto* c = childEl(parent, tag);
        if (c == nullptr) return def;
        const auto s = valueStr(c);
        return s.isNotEmpty() ? s : def;
    }

    static bool childBool(juce::XmlElement* parent, const char* tag, bool def)
    {
        return valueBool(childEl(parent, tag), def);
    }

    static double attrNum(juce::XmlElement* e, const char* name, double def)
    {
        if (e == nullptr || !e->hasAttribute(name)) return def;
        const auto s = e->getStringAttribute(name).trim();
        if (s.isEmpty() || !s.containsOnly("0123456789+-.eE")) return def;
        const double v = s.getDoubleValue();
        return std::isfinite(v) ? v : def;
    }

    static juce::String tagOf(juce::XmlElement* e)
    {
        return e != nullptr ? e->getTagName() : juce::String();
    }

    static juce::String paletteHex(int index, const juce::String& fallback)
    {
        if (index <= 0) return fallback;
        int i = -1;
        if (index >= 140 && index <= 199) i = index - 140;
        else if (index >= 278 && index <= 287) i = index - 218; // 278 -> 60
        else if (index > 0 && index < 70) i = index;             // Live 12 直接存 0..69
        else i = index % 70;
        if (i >= 0 && i < 70) return juce::String(kLivePalette[i]);
        return fallback;
    }

    static juce::String inferRole(const juce::String& name, bool isMidi)
    {
        const auto n = name.toLowerCase();
        auto has = [&n](std::initializer_list<const char*> words)
        {
            for (auto* w : words) if (n.contains(w)) return true;
            return false;
        };
        if (has({ "drum", "drumkit", "kit", "kick", "snare", "hat", "perc", "clap", "tom", "cymbal", "鼓" })) return "drums";
        if (has({ "bass", "sub", "808", "贝斯", "低音" })) return "bass";
        if (has({ "pad", "atmos", "铺底", "ambient" })) return "pad";
        if (has({ "vocal", "vox", "voice", "人声", "唱" })) return "vocal";
        if (has({ "lead", "melody", "主旋" })) return "lead";
        if (has({ "chord", "keys", "key ", "piano", "guitar", "gtr", "strum", "pluck", "arp", "harmony", "organ", "synth", "和声", "和弦", "吉他", "钢琴" })) return "chords";
        return isMidi ? "midi" : "import";
    }

    struct WarpMap
    {
        std::vector<std::pair<double, double>> beatToSec;

        void parse(juce::XmlElement* clip)
        {
            beatToSec.clear();
            auto* markers = childEl(clip, "WarpMarkers");
            if (markers == nullptr) return;
            for (auto* m = markers->getFirstChildElement(); m != nullptr; m = m->getNextElement())
            {
                if (!m->hasTagName("WarpMarker")) continue;
                const double sec = attrNum(m, "SecTime", 0.0);
                const double beat = attrNum(m, "BeatTime", 0.0);
                if (std::isfinite(sec) && std::isfinite(beat)) beatToSec.emplace_back(beat, sec);
            }
            std::sort(beatToSec.begin(), beatToSec.end(),
                      [](const auto& a, const auto& b) { return a.first < b.first; });
        }

        double toSec(double beat, double spb) const
        {
            if (beatToSec.size() >= 2)
            {
                auto interp = [&](size_t i, double b)
                {
                    const auto& a = beatToSec[i];
                    const auto& c = beatToSec[i + 1];
                    const double db = c.first - a.first;
                    if (std::abs(db) < 1.0e-9) return a.second;
                    return a.second + (b - a.first) * (c.second - a.second) / db;
                };
                if (beat <= beatToSec.front().first) return interp(0, beat);
                if (beat >= beatToSec.back().first) return interp(beatToSec.size() - 2, beat);
                for (size_t i = 0; i + 1 < beatToSec.size(); ++i)
                    if (beat >= beatToSec[i].first && beat <= beatToSec[i + 1].first)
                        return interp(i, beat);
            }
            return beat * spb;
        }
    };

    struct RawNote
    {
        int pitch = 60;
        double time = 0.0;
        double dur = 0.5;
        int vel = 90;
    };

    // 编排位置以 AudioClip/MidiClip 的 Time 属性为准（Live 10-12 均为 0 起始的拍）；
    // CurrentStart 是当前可见窗口起点（正常与 Time 相同），仅作为旧格式缺失 Time 时的兜底。
    // 绝不把该值当小节或 16 分音符：Live 中第 17 拍（1 起始）= 16.0 拍 = 4/4 第 5 小节第 1 拍。
    static double clipAttrStart(juce::XmlElement* clip)
    {
        if (clip != nullptr && clip->hasAttribute("Time"))
            return attrNum(clip, "Time", 0.0);
        if (auto* cs = childEl(clip, "CurrentStart"); cs && cs->hasAttribute("Value"))
            return valueNum(cs, 0.0);
        return 0.0;
    }

    // 音频片段长度（拍）：CurrentEnd - CurrentStart 是拍；
    // 只有缺失/无效时才回退到 Loop 区域，并按 IsWarped 区分单位：
    // Warp 片段的 LoopStart/LoopEnd 是内容拍，非 Warp 片段的 LoopStart/LoopEnd 是秒。
    static double audioClipLengthBeats(juce::XmlElement* clip, double secPerBeat, double fallbackBeats = 4.0)
    {
        const double cs = clipAttrStart(clip);
        auto* ceEl = childEl(clip, "CurrentEnd");
        if (ceEl != nullptr && ceEl->hasAttribute("Value"))
        {
            const double len = valueNum(ceEl, cs + fallbackBeats) - cs;
            if (len > 0.002) return len;
        }
        auto* loop = childEl(clip, "Loop");
        const double ls = childNum(loop, "LoopStart", 0.0);
        const double le = childNum(loop, "LoopEnd", 0.0);
        if (le > ls + 1.0e-5)
        {
            const bool warped = childBool(clip, "IsWarped", false);
            const double len = warped ? (le - ls) : ((le - ls) / juce::jmax(0.05, secPerBeat));
            if (len > 0.002) return len;
        }
        return fallbackBeats;
    }

    static double childAttrOr(juce::XmlElement* parent, const char* tag, double def)
    {
        auto* c = childEl(parent, tag);
        if (c == nullptr) return def;
        if (c->hasAttribute("Value")) return valueNum(c, def);
        return def;
    }

    static double midiContentLenBeats(juce::XmlElement* clip)
    {
        auto* loop = childEl(clip, "Loop");
        const double ls = childNum(loop, "LoopStart", 0.0);
        const double le = childNum(loop, "LoopEnd", 0.0);
        if (le > ls + 1.0e-6) return le - ls;
        const double cs = childAttrOr(clip, "CurrentStart", attrNum(clip, "Time", 0.0));
        const double ce = childNum(clip, "CurrentEnd", cs + 4.0);
        if (ce > cs + 1.0e-6) return ce - cs;
        return 4.0;
    }

    static void collectMidiNotes(juce::XmlElement* clip, std::vector<RawNote>& out)
    {
        out.clear();
        auto* keyTracks = childEl(clip, "Notes");
        keyTracks = keyTracks != nullptr ? childEl(keyTracks, "KeyTracks") : nullptr;
        if (keyTracks == nullptr) return;
        for (auto* kt = keyTracks->getFirstChildElement(); kt != nullptr; kt = kt->getNextElement())
        {
            if (!kt->hasTagName("KeyTrack")) continue;
            int pitch = (int)std::llround(childNum(kt, "MidiKey", 60.0));
            pitch = juce::jlimit(0, 127, pitch);
            auto* notesRoot = childEl(kt, "Notes");
            if (notesRoot == nullptr) continue;
            for (auto* ne = notesRoot->getFirstChildElement(); ne != nullptr; ne = ne->getNextElement())
            {
                if (!ne->hasTagName("MidiNoteEvent")) continue;
                RawNote n;
                n.pitch = pitch;
                n.time = attrNum(ne, "Time", 0.0);
                n.dur = juce::jmax(0.03, attrNum(ne, "Duration", 0.5));
                n.vel = juce::jlimit(1, 127, (int)std::llround(attrNum(ne, "Velocity", 90.0)));
                out.push_back(n);
            }
        }
    }

    static double midiClipLengthBeats(juce::XmlElement* clip, bool sessionOnly)
    {
        const double loopLen = midiContentLenBeats(clip);
        if (sessionOnly) return loopLen;
        const double cs = clipAttrStart(clip);
        const double ce = childNum(clip, "CurrentEnd", cs + loopLen);
        if (ce > cs + 1.0e-5) return ce - cs;
        return loopLen;
    }

    static void fillMidiClip(juce::XmlElement* el, double startBeat, double clipLen,
                             Track& track, AlsImportStats& stats, bool sessionClip)
    {
        if (clipLen <= 0.01) return;
        std::vector<RawNote> raw;
        collectMidiNotes(el, raw);
        if (raw.empty() && sessionClip) return; // 跳过空 Session 槽位

        auto* loop = childEl(el, "Loop");
        double loopStart = childNum(loop, "LoopStart", 0.0);
        double loopEnd = childNum(loop, "LoopEnd", loopStart + clipLen);
        if (loopEnd <= loopStart + 1.0e-5)
        {
            loopStart = 0.0;
            loopEnd = clipLen;
        }
        const double loopLen = loopEnd - loopStart;
        const bool loopOn = childBool(loop, "LoopOn", false);

        std::vector<MidiNote> mapped;
        mapped.reserve(raw.size());
        const int maxNotesPerClip = 30000;
        const int reps = (loopOn && loopLen > 0.05) ? juce::jlimit(1, 64, (int)std::ceil(clipLen / loopLen - 1.0e-6)) : 1;
        bool expanded = reps > 1;

        auto pushMapped = [&](double localStart, double dur, int pitch, int vel)
        {
            if ((int)mapped.size() >= maxNotesPerClip) return;
            if (localStart < -1.0e-4 || localStart >= clipLen - 1.0e-4) return;
            MidiNote n;
            n.pitch = juce::jlimit(0, 127, pitch);
            n.startBeats = juce::jmax(0.0, localStart);
            n.durationBeats = juce::jmax(0.03, juce::jmin(dur, clipLen - n.startBeats));
            n.velocity = juce::jlimit(1, 127, vel);
            mapped.push_back(n);
        };

        // Live 的 MIDI 片段音符坐标是内容坐标，循环窗 [LoopStart, LoopEnd) 决定实际播放区域；
        // 当片段被切片（如鼓组 8 段）时，原始音符会保留在窗口之外。
        for (const auto& r : raw)
        {
            const double noteEnd = r.time + r.dur;
            if (noteEnd <= loopStart + 1.0e-5 || r.time >= loopEnd - 1.0e-5) continue;
            double local = r.time - loopStart;
            double dur = r.dur;
            if (local < 0.0)
            {
                dur += local;
                local = 0.0;
            }
            dur = juce::jmin(dur, loopLen - local);
            if (dur < 0.02) continue;
            for (int k = 0; k < reps; ++k)
            {
                const double s = k * loopLen + local;
                if (s >= clipLen - 1.0e-4) break;
                pushMapped(s, dur, r.pitch, r.vel);
            }
        }

        // 容错：若内容窗口没有命中，但音符本身以 0 为起点，则按局部坐标直接导入
        if (mapped.empty() && !raw.empty())
        {
            for (const auto& r : raw)
            {
                if (r.time < 0.0 || r.time >= clipLen - 1.0e-4) continue;
                pushMapped(r.time, r.dur, r.pitch, r.vel);
            }
        }

        Clip c;
        c.id = newId("clip");
        c.name = childStr(el, "Name", sessionClip ? "Session MIDI" : "MIDI 片段");
        if (c.name.isEmpty()) c.name = "MIDI 片段";
        c.kind = "midi";
        c.startBeats = juce::jmax(0.0, startBeat);
        c.lengthBeats = juce::jmax(0.05, clipLen);
        c.notes = std::move(mapped);
        stats.notes += (int)c.notes.size();
        stats.midiClips++;
        if (sessionClip) stats.sessionClips++;
        if (expanded) stats.loopedClipsExpanded++;
        track.clips.push_back(std::move(c));
    }

    static juce::File boundedFindFile(const juce::File& root, const juce::String& fileName, int maxDepth)
    {
        if (!root.isDirectory() || fileName.isEmpty()) return {};
        int visited = 0;
        std::function<juce::File(const juce::File&, int)> rec = [&](const juce::File& dir, int depth) -> juce::File
        {
            if (depth < 0 || visited > 4000) return {};
            juce::Array<juce::File> files, dirs;
            dir.findChildFiles(files, juce::File::findFiles, false);
            for (auto& f : files)
            {
                ++visited;
                if (f.getFileName().equalsIgnoreCase(fileName)) return f;
                if (visited > 4000) return {};
            }
            dir.findChildFiles(dirs, juce::File::findDirectories, false);
            for (auto& d : dirs)
            {
                ++visited;
                if (d.getFileName().startsWith(".")) continue;
                auto hit = rec(d, depth - 1);
                if (hit.existsAsFile()) return hit;
                if (visited > 4000) return {};
            }
            return {};
        };
        return rec(root, maxDepth);
    }

    static juce::File resolveSampleFile(const juce::File& alsFile, const juce::String& pathStr, const juce::String& relStr)
    {
        const auto alsDir = alsFile.getParentDirectory();
        juce::String fileName;
        if (relStr.isNotEmpty())
            fileName = juce::File(relStr.replaceCharacter('\\', '/')).getFileName();
        if (fileName.isEmpty() && pathStr.isNotEmpty())
            fileName = juce::File(pathStr.replaceCharacter('\\', '/')).getFileName();

        std::vector<juce::File> candidates;
        if (pathStr.isNotEmpty())
        {
            const auto p = juce::File(pathStr.replaceCharacter('\\', '/'));
            candidates.push_back(p);
        }
        if (relStr.isNotEmpty())
        {
            const auto r = relStr.replaceCharacter('\\', '/');
            auto anc = alsDir;
            for (int up = 0; up < 5; ++up)
            {
                candidates.push_back(anc.getChildFile(r));
                anc = anc.getParentDirectory();
                if (!anc.isDirectory()) break;
            }
        }
        if (fileName.isNotEmpty())
        {
            candidates.push_back(alsDir.getChildFile(fileName));
            candidates.push_back(alsDir.getChildFile("Samples").getChildFile(fileName));
            candidates.push_back(alsDir.getChildFile("Samples").getChildFile("Imported").getChildFile(fileName));
            candidates.push_back(alsDir.getChildFile("Samples").getChildFile("Recorded").getChildFile(fileName));
        }
        for (auto& f : candidates)
        {
            if (f.existsAsFile()) return f;
            // 处理 /Volumes/... 这类旧路径的末尾片段
            if (fileName.isNotEmpty())
            {
                auto alt = juce::File(f.getFullPathName());
                if (alt.getFileName().equalsIgnoreCase(fileName) && alt.existsAsFile()) return alt;
            }
        }
        if (fileName.isNotEmpty())
        {
            auto hit = boundedFindFile(alsDir, fileName, 4);
            if (hit.existsAsFile()) return hit;
        }
        return {};
    }

    static juce::String noteName(int pitchClass)
    {
        static const char* names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        return names[((pitchClass % 12) + 12) % 12];
    }

    static juce::String scaleName(int idx)
    {
        switch (idx)
        {
            case 0: return "major";
            case 1: return "minor";
            case 2: return "dorian";
            case 3: return "phrygian";
            case 4: return "lydian";
            case 5: return "mixolydian";
            case 6: return "locrian";
            case 7: return "whole tone";
            case 8: return "half-whole diminished";
            case 9: return "whole-half diminished";
            case 10: return "minor blues";
            case 11: return "minor pentatonic";
            case 12: return "major pentatonic";
            case 13: return "major blues";
            case 14: return "spanish";
            case 15: return "hungarian minor";
            case 16: return "japanese sen";
            case 17: return "hungarian major";
            case 18: return "okinawan";
            case 19: return "ryukyu";
            default: return idx < 0 ? "minor" : "minor";
        }
    }

    struct TrackTemp
    {
        juce::XmlElement* el = nullptr;
        bool isMidi = false;
        juce::String kind;
        juce::String name;
        juce::String role;
        juce::String color;
        double volume = 0.8;
        double pan = 0.0;
        bool muted = false;
        bool solo = false;
        std::vector<juce::XmlElement*> arrangerClips;
        std::vector<std::pair<int, juce::XmlElement*>> sessionClips;
        double sessionMaxLen = 0.0;
    };

    static bool readAlsXml(const juce::File& file, juce::String& outXml, juce::String& error)
    {
        juce::FileInputStream fis(file);
        if (!fis.openedOk())
        {
            error = "无法打开文件：" + file.getFullPathName();
            return false;
        }
        unsigned char magic[2] = { 0, 0 };
        const int got = fis.read(magic, 2);
        fis.setPosition(0);
        if (got == 2 && magic[0] == 0x1f && magic[1] == 0x8b)
        {
            juce::GZIPDecompressorInputStream gz(&fis, false, juce::GZIPDecompressorInputStream::gzipFormat);
            juce::MemoryOutputStream mo(1024 * 1024);
            char buf[65536];
            for (;;)
            {
                const int n = gz.read(buf, (int)sizeof(buf));
                if (n <= 0) break;
                mo.write(buf, (size_t)n);
                if (mo.getDataSize() > 200ll * 1024ll * 1024ll)
                {
                    error = "工程 XML 解压后超过 200MB，已中止";
                    return false;
                }
            }
            if (mo.getDataSize() == 0)
            {
                error = "gzip 解压失败：文件为空或已损坏";
                return false;
            }
            outXml = juce::String::fromUTF8((const char*)mo.getData(), (int)mo.getDataSize());
            return outXml.isNotEmpty();
        }
        outXml = file.loadFileAsString();
        if (outXml.isEmpty())
        {
            error = "工程文件为空";
            return false;
        }
        return true;
    }
}

// ===================== Live 设备链映射 =====================
    static juce::String liveDeviceLabel(const juce::String& tag)
    {
        static const std::map<juce::String, juce::String> names = {
            { "Eq8", "EQ Eight" }, { "Eq3", "EQ Three" }, { "ChannelEq", "Channel EQ" },
            { "Compressor2", "Compressor" }, { "GlueCompressor", "Glue Compressor" },
            { "MultibandDynamics", "Multiband Dynamics" }, { "Gate", "Gate" },
            { "AutoFilter", "Auto Filter" }, { "Saturator", "Saturator" }, { "Roar", "Roar" },
            { "Delay", "Delay" }, { "Echo", "Echo" }, { "GrainDelay", "Grain Delay" },
            { "Reverb", "Reverb" }, { "Chorus", "Chorus" }, { "Chorus2", "Chorus" },
            { "Limiter", "Limiter" }, { "StereoGain", "Utility" }, { "AutoPan", "Auto Pan" },
            { "Vinyl", "Vinyl Distortion" }, { "Erosion", "Erosion" }, { "Vocoder", "Vocoder" },
            { "BeatRepeat", "Beat Repeat" }, { "Cabinet", "Cabinet" },
            { "Drift", "Drift" }, { "Operator", "Operator" }, { "Wavetable", "Wavetable" },
            { "Analog", "Analog" }, { "InstrumentMeld", "Meld" }, { "Hybrid", "Hybrid Reverb" },
            { "OriginalSimpler", "Simpler" }, { "MultiSampler", "Sampler" },
            { "InstrumentGroupDevice", "乐器机架 Instrument Rack" }, { "DrumGroupDevice", "鼓机架 Drum Rack" },
            { "AudioEffectGroupDevice", "效果机架 Audio Effect Rack" }, { "MidiEffectGroupDevice", "MIDI 效果机架" },
            { "MidiArpeggiator", "Arpeggiator" }, { "MidiScale", "Scale" }, { "MidiVelocity", "Velocity" },
            { "MidiNoteLength", "Note Length" }, { "MxDeviceMidiEffect", "MIDI 效果" }, { "MxDeviceAudioEffect", "Max 音频效果" }
        };
        auto it = names.find(tag);
        return it != names.end() ? it->second : tag;
    }

    static bool isLiveInstrumentTag(const juce::String& tag)
    {
        static const std::set<juce::String> inst = {
            "Drift", "Operator", "Wavetable", "Analog", "InstrumentMeld", "OriginalSimpler", "MultiSampler",
            "Hybrid", "Impulse", "Electric", "Collision", "Tension", "Sampler", "Simpler", "ExternalInstrument",
            "InstrumentGroupDevice", "DrumGroupDevice"
        };
        return inst.count(tag) > 0;
    }

    static bool isLiveMidiFxTag(const juce::String& tag)
    {
        return tag.startsWith("Midi") || tag.startsWith("MxDeviceMidi") || tag == "NoteLength" || tag == "Scale" || tag == "Arpeggiator";
    }

    // 读取设备字段：Live 连续参数有 [0,1] 归一化值和真实区间两种存法，这里统一折算为真实值
    static double liveDevParam(juce::XmlElement* dev, const char* field, double def)
    {
        auto* n = childEl(dev, field);
        if (n == nullptr) return def;
        double raw = valueNum(childEl(n, "Manual"), def);
        if (auto* range = childEl(n, "MidiControllerRange"))
        {
            const double lo = childNum(range, "Min", raw);
            const double hi = childNum(range, "Max", raw);
            if (hi > lo && raw >= -0.0001 && raw <= 1.0001 && (lo < 0.0 || hi > 1.0001))
                return lo + raw * (hi - lo);
        }
        return raw;
    }

    static bool liveDevOn(juce::XmlElement* dev)
    {
        auto* on = childEl(dev, "On");
        if (on == nullptr) return true;
        return valueBool(childEl(on, "Manual"), true);
    }

    // 将单个 Live 原生效果器映射到声澜内置效果器；返回 false 表示只能占位保留
    static bool mapLiveAudioEffect(juce::XmlElement* dev, const juce::String& tag, EffectSlot& s)
    {
        juce::String type;
        if (tag == "Eq8" || tag == "Eq3" || tag == "ChannelEq") type = "eq";
        else if (tag == "Compressor2" || tag == "GlueCompressor") type = "comp";
        else if (tag == "Gate") type = "gate";
        else if (tag == "AutoFilter") type = "filter";
        else if (tag == "Saturator" || tag == "Roar") type = "saturator";
        else if (tag == "Delay" || tag == "Echo" || tag == "GrainDelay") type = "delay";
        else if (tag == "Reverb") type = "reverb";
        else if (tag == "Chorus" || tag == "Chorus2") type = "chorus";
        else if (tag == "Limiter") type = "limiter";
        if (type.isEmpty()) return false;

        s.type = type;
        s.placeholder = false;
        s.sourceDevice = tag;
        s.params = FxDefaults::forType(type);
        auto setP = [&s](int i, double v, double lo, double hi) { s.params["p" + juce::String(i)] = clampd(v, lo, hi); };

        if (type == "eq")
        {
            const double g = liveDevParam(dev, "GlobalGain", 0.0);
            setP(0, 0.0, -18.0, 18.0); setP(1, 0.0, -18.0, 18.0); setP(2, 0.0, -18.0, 18.0);
            setP(3, 1200.0, 200.0, 8000.0);
            juce::ignoreUnused(g);
        }
        else if (type == "comp")
        {
            setP(0, liveDevParam(dev, "Threshold", -18.0), -60.0, 0.0);
            setP(1, liveDevParam(dev, "Ratio", 4.0), 1.0, 20.0);
            setP(2, liveDevParam(dev, "Attack", 8.0), 0.5, 100.0);
            setP(3, liveDevParam(dev, "Release", 120.0), 10.0, 1000.0);
            setP(4, liveDevParam(dev, "Gain", 0.0), 0.0, 24.0);
        }
        else if (type == "filter")
        {
            double cut = liveDevParam(dev, "Cutoff", 1200.0);
            if (cut > 0.0 && cut < 3.0) cut *= 4000.0;
            setP(0, cut, 20.0, 20000.0);
            setP(1, liveDevParam(dev, "Resonance", 0.2) * 4.0, 0.2, 12.0);
            const double ft = liveDevParam(dev, "FilterType", 0.0);
            setP(2, (ft >= 0.5 && ft < 1.5) ? 1.0 : (ft >= 1.5 && ft < 2.5 ? 2.0 : 0.0), 0.0, 2.0);
        }
        else if (type == "saturator")
        {
            setP(0, liveDevParam(dev, "BaseDrive", 2.0), 0.0, 10.0);
            setP(1, liveDevParam(dev, "DryWet", 1.0), 0.0, 1.0);
            setP(2, liveDevParam(dev, "PostDrive", 0.0), -12.0, 12.0);
        }
        else if (type == "delay")
        {
            double t = liveDevParam(dev, "DelayLine_SimpleDelayTimeL", 320.0);
            if (t > 0.0 && t < 2.0) t *= 1000.0;
            setP(0, t, 20.0, 2000.0);
            setP(1, liveDevParam(dev, "Feedback", 0.35), 0.0, 0.95);
            setP(2, liveDevParam(dev, "DryWet", 0.25), 0.0, 1.0);
            setP(3, liveDevParam(dev, "Filter_Frequency", 6000.0), 300.0, 18000.0);
        }
        else if (type == "reverb")
        {
            const double decayMs = liveDevParam(dev, "DecayTime", 2000.0);
            setP(0, decayMs / 12000.0, 0.05, 1.0);
            setP(1, 0.45, 0.0, 1.0);
            const double mix = liveDevParam(dev, "DryWet", liveDevParam(dev, "MixReflect", 0.25));
            setP(2, mix > 2.0 ? mix / 2.0 : mix, 0.0, 1.0);
            setP(3, liveDevParam(dev, "StereoSeparation", 1.0), 0.0, 1.5);
        }
        else if (type == "chorus")
        {
            setP(0, liveDevParam(dev, "Rate", 0.6), 0.05, 8.0);
            setP(1, liveDevParam(dev, "Amount", 0.3) * 10.0, 0.1, 20.0);
            setP(2, liveDevParam(dev, "DryWet", 0.3), 0.0, 1.0);
        }
        s.bypass = !liveDevOn(dev);
        return true;
    }

    static EffectSlot makeLivePlaceholder(juce::XmlElement* dev, const juce::String& tag)
    {
        EffectSlot s;
        s.id = newId("dev");
        s.type = "placeholder";
        s.placeholder = true;
        s.sourceDevice = tag;
        s.pluginName = liveDeviceLabel(tag);
        s.pluginFormat = "Live";
        s.bypass = !liveDevOn(dev);
        return s;
    }

    // 收集效果机架内的叶子设备（递归展开 AudioEffectGroupDevice 的 Branches 内设备）
    static void collectRackAudioDevices(juce::XmlElement* dev, std::vector<juce::XmlElement*>& out)
    {
        for (auto* c = dev->getFirstChildElement(); c != nullptr; c = c->getNextElement())
        {
            if (c->hasTagName("Devices"))
            {
                for (auto* d = c->getFirstChildElement(); d != nullptr; d = d->getNextElement())
                {
                    if (d->hasTagName("AudioEffectGroupDevice")) collectRackAudioDevices(d, out);
                    else if (!isLiveInstrumentTag(d->getTagName()) && !isLiveMidiFxTag(d->getTagName())) out.push_back(d);
                }
            }
            else collectRackAudioDevices(c, out);
        }
    }

    static void mapLiveDevicesForTrack(juce::XmlElement* trackEl, Track& t, AlsImportStats& stats)
    {
        auto* devices = pathEl(trackEl, { "DeviceChain", "DeviceChain", "Devices" });
        if (devices == nullptr) return;
        bool gotInstrument = false;
        for (auto* dev = devices->getFirstChildElement(); dev != nullptr; dev = dev->getNextElement())
        {
            const auto tag = dev->getTagName();
            if (tag == "AudioEffectGroupDevice")
            {
                std::vector<juce::XmlElement*> leafs;
                collectRackAudioDevices(dev, leafs);
                for (auto* leaf : leafs)
                {
                    EffectSlot s;
                    if (mapLiveAudioEffect(leaf, leaf->getTagName(), s))
                    {
                        t.inserts.push_back(std::move(s));
                        stats.devicesMapped++;
                    }
                    else
                    {
                        t.inserts.push_back(makeLivePlaceholder(leaf, leaf->getTagName()));
                        stats.devicesPlaceholder++;
                    }
                }
                continue;
            }
            if (t.kind == "midi" && isLiveInstrumentTag(tag))
            {
                if (!gotInstrument)
                {
                    EffectSlot s = makeLivePlaceholder(dev, tag);
                    s.id = newId("inst");
                    t.instruments.push_back(std::move(s));
                    stats.devicesPlaceholder++;
                    gotInstrument = true;
                }
                continue;
            }
            if (isLiveMidiFxTag(tag))
            {
                t.inserts.push_back(makeLivePlaceholder(dev, tag));
                stats.devicesPlaceholder++;
                continue;
            }
            EffectSlot s;
            if (mapLiveAudioEffect(dev, tag, s))
            {
                t.inserts.push_back(std::move(s));
                stats.devicesMapped++;
            }
            else
            {
                t.inserts.push_back(makeLivePlaceholder(dev, tag));
                stats.devicesPlaceholder++;
            }
        }
    }

    static void mapLiveMasterDevices(juce::XmlElement* mainTrackEl, std::vector<EffectSlot>& out, AlsImportStats& stats)
    {
        auto* devices = pathEl(mainTrackEl, { "DeviceChain", "DeviceChain", "Devices" });
        if (devices == nullptr) return;
        for (auto* dev = devices->getFirstChildElement(); dev != nullptr; dev = dev->getNextElement())
        {
            const auto tag = dev->getTagName();
            if (tag == "AudioEffectGroupDevice")
            {
                std::vector<juce::XmlElement*> leafs;
                collectRackAudioDevices(dev, leafs);
                for (auto* leaf : leafs)
                {
                    EffectSlot s;
                    if (mapLiveAudioEffect(leaf, leaf->getTagName(), s)) { out.push_back(std::move(s)); stats.devicesMapped++; }
                    else { out.push_back(makeLivePlaceholder(leaf, leaf->getTagName())); stats.devicesPlaceholder++; }
                }
                continue;
            }
            EffectSlot s;
            if (mapLiveAudioEffect(dev, tag, s)) { out.push_back(std::move(s)); stats.devicesMapped++; }
            else { out.push_back(makeLivePlaceholder(dev, tag)); stats.devicesPlaceholder++; }
        }
    }

    bool importAlsFile(const juce::File& alsFile, const ProjectStore& store, Project& outProject,
                   AlsImportStats& stats, juce::String* errorOut)
{
    auto fail = [&](const juce::String& msg) -> bool
    {
        if (errorOut != nullptr) *errorOut = msg;
        return false;
    };
    if (!alsFile.existsAsFile()) return fail("文件不存在：" + alsFile.getFullPathName());

    juce::String xmlText, readErr;
    if (!readAlsXml(alsFile, xmlText, readErr)) return fail(readErr);
    auto xml = juce::parseXML(xmlText);
    if (xml == nullptr) return fail("XML 解析失败：文件不是有效的 Ableton Live 工程");
    if (!xml->hasTagName("Ableton")) return fail("不是 Ableton Live 工程：根节点为 <" + xml->getTagName() + ">");
    auto* liveSet = childEl(xml.get(), "LiveSet");
    if (liveSet == nullptr) return fail("工程缺少 LiveSet 节点");

    stats = AlsImportStats{};
    stats.sourceVersion = "Live " + xml->getStringAttribute("MinorVersion", "?") +
                          " / " + xml->getStringAttribute("Creator", "unknown");

    Project p;
    p.id = newId("p");
    p.name = alsFile.getFileNameWithoutExtension();
    if (p.name.isEmpty()) p.name = "导入的 Live 工程";
    const double nowSec = juce::Time::getCurrentTime().toMilliseconds() / 1000.0;
    p.createdAt = nowSec;
    p.updatedAt = nowSec;
    p.schemaVersion = 3;

    auto* mainTrack = childEl(liveSet, "MainTrack");
    if (mainTrack == nullptr) mainTrack = childEl(liveSet, "MasterTrack"); // Live 12.0 基线使用 MasterTrack
    auto* mainMixer = pathEl(mainTrack, { "DeviceChain", "Mixer" });

    // 工程速度 / 拍号 / 主音量
    p.bpm = juce::jlimit(20.0, 300.0, valueNum(pathEl(mainMixer, { "Tempo", "Manual" }), 120.0));
    const int tsId = (int)std::llround(valueNum(pathEl(mainMixer, { "TimeSignature", "Manual" }), 201.0));
    int tsNum = (tsId % 99) + 1;
    int tsDenPow = tsId >= 0 ? (tsId / 99) : 2;
    tsDenPow = juce::jlimit(0, 4, tsDenPow);
    int tsDen = 1 << tsDenPow;
    if (tsNum < 1 || tsNum > 16 || tsDen < 1 || tsDen > 16 || tsId < 0) { tsNum = 4; tsDen = 4; }
    p.timeSigNum = tsNum;
    p.timeSigDen = tsDen;
    const double projectSpb = 60.0 / juce::jmax(20.0, p.bpm);
    p.masterVolume = clampd(valueNum(pathEl(mainMixer, { "Volume", "Manual" }), 0.85), 0.0, 2.5);
    if (p.masterVolume <= 0.0001 && pathEl(mainMixer, { "Volume", "Manual" }) == nullptr) p.masterVolume = 0.85;
    mapLiveMasterDevices(mainTrack, p.masterFx, stats);

    // 调式
    if (auto* si = childEl(liveSet, "ScaleInformation"))
    {
        // Live 12.0 叫 RootNote，12.1+ 改名为 Root
        const double rootRaw = childEl(si, "Root") != nullptr ? childNum(si, "Root", 0.0) : childNum(si, "RootNote", 0.0);
        const int root = juce::jlimit(0, 11, (int)std::llround(rootRaw));
        const int sName = (int)std::llround(childNum(si, "Name", 1.0));
        p.key = noteName(root) + " " + scaleName(sName);
    }

    // 轨道扫描
    std::vector<TrackTemp> temps;
    int midiOrdinal = 0, audioOrdinal = 0;
    if (auto* tracksEl = childEl(liveSet, "Tracks"))
    {
        for (auto* te = tracksEl->getFirstChildElement(); te != nullptr; te = te->getNextElement())
        {
            const bool isMidi = te->hasTagName("MidiTrack");
            const bool isAudio = te->hasTagName("AudioTrack");
            if (!isMidi && !isAudio) continue; // 跳过 ReturnTrack / GroupTrack

            TrackTemp tt;
            tt.el = te;
            tt.isMidi = isMidi;
            tt.kind = isMidi ? "midi" : "audio";
            auto* nameEl = pathEl(te, { "Name", "EffectiveName" });
            juce::String name = valueStr(nameEl);
            if (name.isEmpty()) name = childStr(te, "Name", {});
            if (name.isEmpty()) name = isMidi ? ("MIDI " + juce::String(++midiOrdinal)) : ("Audio " + juce::String(++audioOrdinal));
            tt.name = name;
            tt.role = inferRole(name, isMidi);
            const auto fallbackColor = defaultColorForRole(tt.role);
            const int colorIdx = (int)std::llround(valueNum(childEl(te, "Color"), 0.0));
            tt.color = paletteHex(colorIdx, fallbackColor);

            auto* mixer = pathEl(te, { "DeviceChain", "Mixer" });
            tt.volume = clampd(valueNum(pathEl(mixer, { "Volume", "Manual" }), 0.8), 0.0, 2.5);
            tt.pan = clampd(valueNum(pathEl(mixer, { "Pan", "Manual" }), 0.0), -1.0, 1.0);
            tt.muted = !valueBool(pathEl(mixer, { "On", "Manual" }), true);
            tt.solo = valueBool(pathEl(mixer, { "Solo", "Manual" }), false);
            if (!tt.solo)
            {
                if (auto* soloSink = pathEl(mixer, { "SoloSink" }))
                    tt.solo = soloSink->getStringAttribute("Value") == "true";
            }

            auto* mainSeq = pathEl(te, { "DeviceChain", "MainSequencer" });
            auto collectEvents = [&](juce::XmlElement* events)
            {
                if (events == nullptr) return;
                for (auto* ce = events->getFirstChildElement(); ce != nullptr; ce = ce->getNextElement())
                {
                    if (!ce->hasTagName("MidiClip") && !ce->hasTagName("AudioClip")) continue;
                    if (std::find(tt.arrangerClips.begin(), tt.arrangerClips.end(), ce) == tt.arrangerClips.end())
                        tt.arrangerClips.push_back(ce);
                }
            };
            collectEvents(pathEl(mainSeq, { "ClipTimeable", "ArrangerAutomation", "Events" }));
            collectEvents(pathEl(mainSeq, { "Sample", "ArrangerAutomation", "Events" }));
            if (auto* slots = pathEl(mainSeq, { "ClipSlotList" }))
            {
                int slotIndex = -1;
                for (auto* slot = slots->getFirstChildElement(); slot != nullptr; slot = slot->getNextElement())
                {
                    if (!slot->hasTagName("ClipSlot")) continue;
                    ++slotIndex;
                    auto* value = pathEl(slot, { "ClipSlot", "Value" });
                    if (value == nullptr) continue;
                    for (auto* ce = value->getFirstChildElement(); ce != nullptr; ce = ce->getNextElement())
                    {
                        if (!ce->hasTagName("MidiClip") && !ce->hasTagName("AudioClip")) continue;
                        if (childBool(ce, "Disabled", false)) { stats.skippedDisabled++; continue; }
                        tt.sessionClips.emplace_back(slotIndex, ce);
                        double len = 4.0;
                        if (ce->hasTagName("MidiClip")) len = midiContentLenBeats(ce);
                        else len = audioClipLengthBeats(ce, projectSpb, 4.0);
                        tt.sessionMaxLen = juce::jmax(tt.sessionMaxLen, len);
                    }
                }
            }
            temps.push_back(std::move(tt));
        }
    }

    // 若整首工程没有编排片段，则把 Session 片段按场景槽位横向铺到编排视图
    bool anyArrangement = false;
    for (auto& tt : temps) if (!tt.arrangerClips.empty()) { anyArrangement = true; break; }
    std::map<int, double> slotStart;
    std::map<int, double> slotMaxLen;
    bool useSessionLayout = false;
    if (!anyArrangement)
    {
        for (auto& tt : temps)
        {
            if (!tt.arrangerClips.empty()) continue;
            for (auto& sc : tt.sessionClips)
            {
                double len = 4.0;
                if (sc.second->hasTagName("MidiClip")) len = midiContentLenBeats(sc.second);
                else len = audioClipLengthBeats(sc.second, projectSpb, 4.0);
                auto it = slotMaxLen.find(sc.first);
                if (it == slotMaxLen.end()) slotMaxLen[sc.first] = len;
                else it->second = juce::jmax(it->second, len);
            }
        }
        if (!slotMaxLen.empty())
        {
            useSessionLayout = true;
            double cur = 0.0;
            for (auto& kv : slotMaxLen)
            {
                slotStart[kv.first] = cur;
                cur += juce::jmax(1.0, kv.second);
            }
        }
    }

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::map<std::string, Asset> importedSampleCache;
    std::set<std::string> missingSampleCache;
    juce::StringArray missingNames;

    auto ensureAudioAsset = [&](juce::XmlElement* clip, Asset& outAsset) -> bool
    {
        auto* sampleRef = childEl(clip, "SampleRef");
        auto* fileRef = childEl(sampleRef, "FileRef");
        if (fileRef == nullptr) return false;
        const auto rel = childStr(fileRef, "RelativePath", {});
        const auto path = childStr(fileRef, "Path", {});
        const std::string refKey = (path + "|" + rel).toStdString();
        if (missingSampleCache.count(refKey) > 0) return false;
        auto file = resolveSampleFile(alsFile, path, rel);
        if (!file.existsAsFile())
        {
            missingSampleCache.insert(refKey);
            stats.missingSamples++;
            const auto label = rel.isNotEmpty() ? rel : (path.isNotEmpty() ? juce::File(path).getFileName() : juce::String("未知采样"));
            if (missingNames.size() < 12 && !missingNames.contains(label)) missingNames.add(label);
            return false;
        }
        const auto key = file.getFullPathName().toStdString();
        auto it = importedSampleCache.find(key);
        if (it != importedSampleCache.end())
        {
            outAsset = it->second;
            return true;
        }
        Asset a;
        if (!store.importAudioFile(file, a, formats))
        {
            missingSampleCache.insert(refKey);
            if (missingSampleCache.insert(key).second)
            {
                stats.missingSamples++;
                const auto label = file.getFileName();
                if (missingNames.size() < 12 && !missingNames.contains(label)) missingNames.add(label);
            }
            return false;
        }
        stats.audioAssets++;
        importedSampleCache[key] = a;
        outAsset = a;
        return true;
    };

    for (auto& tt : temps)
    {
        Track t;
        t.id = newId("track");
        t.name = tt.name;
        t.kind = tt.kind;
        t.role = tt.role;
        t.color = tt.color;
        t.volume = tt.volume;
        t.pan = tt.pan;
        t.muted = tt.muted;
        t.solo = tt.solo;
        stats.tracks++;
        if (tt.isMidi) stats.midiTracks++; else stats.audioTracks++;
        mapLiveDevicesForTrack(tt.el, t, stats);

        const double spb = 60.0 / juce::jmax(20.0, p.bpm);

        auto importAudioClip = [&](juce::XmlElement* clip, double startBeat, double clipLenBeats, bool isSession)
        {
            if (clipLenBeats <= 0.002) return;
            if (childBool(clip, "Disabled", false)) { stats.skippedDisabled++; return; }
            Asset asset;
            if (!ensureAudioAsset(clip, asset)) return;
            p.assets[asset.id] = asset;

            const bool warped = childBool(clip, "IsWarped", false);
            auto* loop = childEl(clip, "Loop");
            double loopStart = childNum(loop, "LoopStart", 0.0);
            double loopEnd = childNum(loop, "LoopEnd", 0.0);
            const double startRelative = childNum(loop, "StartRelative", 0.0);
            const double contentStart = loopStart + startRelative; // 片段在素材内容中的起播位置
            double offsetSec = 0.0;
            std::vector<WarpPoint> warpPoints;
            bool hasWarpMap = false;
            if (warped)
            {
                WarpMap wm;
                wm.parse(clip);
                offsetSec = wm.toSec(contentStart, spb);
                if (wm.beatToSec.size() >= 2)
                {
                    hasWarpMap = true;
                    for (auto& kv : wm.beatToSec) warpPoints.push_back({ kv.first, kv.second });
                }
            }
            else
            {
                offsetSec = contentStart; // 未 Warp 时 Live 的 LoopStart/StartRelative 以秒计
            }
            if (loopEnd <= loopStart + 1.0e-6 && warped) loopEnd = loopStart + clipLenBeats;
            offsetSec = juce::jmax(0.0, offsetSec);
            if (offsetSec >= asset.durationSec - 0.01) offsetSec = 0.0;

            const juce::String clipName = childStr(clip, "Name", isSession ? "Session 音频" : "音频片段");
            const double gain = clampd(childNum(clip, "SampleVolume", 1.0), 0.0, 2.0);
            const double fadeIn = juce::jmax(0.0, valueNum(pathEl(clip, { "Fades", "FadeInLength" }), 0.0));
            const double fadeOut = juce::jmax(0.0, valueNum(pathEl(clip, { "Fades", "FadeOutLength" }), 0.0));

            auto pushSegment = [&](double segStartBeat, double segLenBeats, double firstFadeIn, double lastFadeOut, double warpContentStart)
            {
                if (segLenBeats <= 0.02) return;
                Clip c;
                c.id = newId("clip");
                c.name = clipName;
                if (c.name.isEmpty()) c.name = "音频片段";
                c.kind = "audio";
                c.assetId = asset.id;
                c.startBeats = juce::jmax(0.0, segStartBeat);
                c.offsetSec = offsetSec;
                c.durationSec = juce::jmax(0.02, segLenBeats * spb);
                c.lengthBeats = juce::jmax(0.05, segLenBeats);
                c.gain = gain;
                c.fadeInSec = juce::jlimit(0.0, c.durationSec * 0.5, firstFadeIn);
                c.fadeOutSec = juce::jlimit(0.0, c.durationSec * 0.5, lastFadeOut);
                c.warpEnabled = hasWarpMap;
                // warpContentStartBeats 仅在 Warp 启用时表示内容拍；非 Warp 片段的起播位置只存 offsetSec（秒）
                c.warpContentStartBeats = hasWarpMap ? warpContentStart : 0.0;
                c.warpMarkers = warpPoints;
                stats.audioClips++;
                if (isSession) stats.sessionClips++;
                t.clips.push_back(std::move(c));
            };

            // Live 的音频循环片段：当编排中的片段长度超过循环窗时，按循环窗拆成连续片段重复播放。
            const bool loopOn = childBool(loop, "LoopOn", false);
            double loopBeats = 0.0;
            if (loopEnd > loopStart + 1.0e-5)
                loopBeats = warped ? (loopEnd - loopStart) : ((loopEnd - loopStart) / spb);
            if (loopOn && std::abs(startRelative) < 1.0e-4 && loopBeats > 0.05 && clipLenBeats > loopBeats + 0.05)
            {
                const int reps = juce::jlimit(1, 64, (int)std::ceil(clipLenBeats / loopBeats - 1.0e-6));
                for (int k = 0; k < reps; ++k)
                {
                    const double remaining = clipLenBeats - k * loopBeats;
                    if (remaining <= 0.02) break;
                    const double segLen = juce::jmin(loopBeats, remaining);
                    const bool isFirst = (k == 0);
                    const bool isLast = (k == reps - 1) || (remaining <= loopBeats + 0.02);
                    pushSegment(startBeat + k * loopBeats, segLen, isFirst ? fadeIn : 0.0, isLast ? fadeOut : 0.0,
                                contentStart + k * loopBeats);
                }
                if (reps > 1) stats.loopedClipsExpanded++;
                return;
            }

            pushSegment(startBeat, clipLenBeats, fadeIn, fadeOut, contentStart);
        };

        for (auto* clip : tt.arrangerClips)
        {
            if (childBool(clip, "Disabled", false)) { stats.skippedDisabled++; continue; }
            const double start = clipAttrStart(clip);
            if (clip->hasTagName("MidiClip"))
            {
                const double len = midiClipLengthBeats(clip, false);
                fillMidiClip(clip, start, len, t, stats, false);
            }
            else if (clip->hasTagName("AudioClip"))
            {
                const double len = audioClipLengthBeats(clip, spb, 4.0);
                importAudioClip(clip, start, len, false);
            }
        }

        if (tt.arrangerClips.empty() && useSessionLayout)
        {
            for (auto& sc : tt.sessionClips)
            {
                auto* clip = sc.second;
                if (childBool(clip, "Disabled", false)) { stats.skippedDisabled++; continue; }
                const double start = slotStart.count(sc.first) ? slotStart[sc.first] : 0.0;
                if (clip->hasTagName("MidiClip"))
                {
                    fillMidiClip(clip, start, midiContentLenBeats(clip), t, stats, true);
                }
                else if (clip->hasTagName("AudioClip"))
                {
                    const double len = audioClipLengthBeats(clip, spb, 4.0);
                    importAudioClip(clip, start, len, true);
                }
            }
        }

        std::sort(t.clips.begin(), t.clips.end(), [](const Clip& a, const Clip& b) { return a.startBeats < b.startBeats; });
        p.tracks.push_back(std::move(t));
    }

    // 循环区间与工程长度（Transport 的 LoopStart / LoopLength 均为拍）
    double maxEnd = 0.0;
    for (auto& t : p.tracks)
        for (auto& c : t.clips)
            maxEnd = juce::jmax(maxEnd, c.endBeats(p.bpm));
    auto* transport = childEl(liveSet, "Transport");
    const bool loopOn = valueBool(pathEl(transport, { "LoopOn" }), false);
    const double loopStart = juce::jmax(0.0, valueNum(pathEl(transport, { "LoopStart" }), 0.0));
    const double loopLength = valueNum(pathEl(transport, { "LoopLength" }), 0.0);
    p.loopEnabled = loopOn;
    if (loopOn && loopLength > 0.05)
    {
        p.loopStartBeats = loopStart;
        p.loopEndBeats = loopStart + loopLength;
    }
    else
    {
        p.loopStartBeats = 0.0;
        const double barLen = sl::barLengthBeats(p.timeSigNum, p.timeSigDen);
        const double rounded = std::ceil(juce::jmax(16.0, maxEnd) / barLen) * barLen;
        p.loopEndBeats = rounded;
    }

    if (useSessionLayout)
        stats.warnings.add("检测到 Session 视图工程：片段已按场景顺序横向排入编排视图");
    if (stats.audioClips > 0)
        stats.warnings.add("音频片段已导入；Warp 片段会按 Warp 标记在声澜引擎中拉伸播放，未 Warp 片段按原始速度播放");
    if (stats.devicesMapped > 0)
        stats.warnings.add("Live 设备链已映射 " + juce::String(stats.devicesMapped) + " 个效果器到声澜内置效果（参数为近似映射，可继续调节）");
    if (stats.devicesPlaceholder > 0)
        stats.warnings.add("有 " + juce::String(stats.devicesPlaceholder) + " 个 Live 原生乐器/设备/机架无法等价映射，已在设备链中以占位设备保留（不参与声澜发声）");
    if (stats.loopedClipsExpanded > 0)
        stats.warnings.add("已展开 " + juce::String(stats.loopedClipsExpanded) + " 个循环片段（MIDI 按循环窗复制音符，音频按循环窗重复切片）");
    if (stats.missingSamples > 0)
    {
        juce::String detail = "缺失或无法读取采样 " + juce::String(stats.missingSamples) + " 个";
        if (!missingNames.isEmpty()) detail += "：" + missingNames.joinIntoString("、");
        stats.warnings.add(detail);
    }

    outProject = std::move(p);
    return true;
}

} // namespace sl