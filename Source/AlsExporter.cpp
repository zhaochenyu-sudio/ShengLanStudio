#include "AlsExporter.h"
#include "TimelineUnits.h"
#include <set>
#include <map>
#include <functional>

namespace sl
{
    namespace
    {
        static juce::XmlElement* xmlChild(juce::XmlElement* parent, const char* tag)
        {
            if (parent == nullptr) return nullptr;
            auto* c = parent->getFirstChildElement();
            while (c != nullptr)
            {
                if (c->hasTagName(tag)) return c;
                c = c->getNextElement();
            }
            return nullptr;
        }

        static juce::XmlElement* xmlEnsure(juce::XmlElement* parent, const char* tag)
        {
            if (auto* c = xmlChild(parent, tag)) return c;
            auto* c = new juce::XmlElement(tag);
            parent->addChildElement(c);
            return c;
        }

        static juce::XmlElement* xmlPath(juce::XmlElement* parent, std::initializer_list<const char*> path)
        {
            auto* cur = parent;
            for (auto* tag : path) { if (cur == nullptr) return nullptr; cur = xmlChild(cur, tag); }
            return cur;
        }

        static juce::XmlElement* xmlEnsurePath(juce::XmlElement* parent, std::initializer_list<const char*> path)
        {
            auto* cur = parent;
            for (auto* tag : path) cur = xmlEnsure(cur, tag);
            return cur;
        }

        static void setVal(juce::XmlElement* parent, std::initializer_list<const char*> path, const juce::String& value)
        {
            auto* n = xmlEnsurePath(parent, path);
            if (n != nullptr) n->setAttribute("Value", value);
        }

        static juce::String numStr(double v)
        {
            auto s = juce::String(v, 9);
            if (s.containsChar('.'))
            {
                s = s.trimCharactersAtEnd("0");
                s = s.trimCharactersAtEnd(".");
            }
            return s.isEmpty() ? juce::String("0") : s;
        }

        static juce::String scaleIndexName(int idx)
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
                default: return "minor";
            }
        }

        static int roleColorIndex(const juce::String& role)
        {
            if (role == "drums") return 20;
            if (role == "bass") return 22;
            if (role == "chords") return 5;
            if (role == "lead") return 10;
            if (role == "vocal") return 15;
            if (role == "pad") return 25;
            if (role == "midi") return 12;
            return 8;
        }

        static juce::String liveTagForBuiltin(const juce::String& type)
        {
            if (type == "eq") return "Eq8";
            if (type == "comp") return "Compressor2";
            if (type == "filter") return "AutoFilter";
            if (type == "saturator") return "Saturator";
            if (type == "delay") return "Delay";
            if (type == "reverb") return "Reverb";
            if (type == "chorus") return "Chorus2";
            return {};
        }

        // 重新编号克隆轨道内部的 Live 对象 Id（大于 50 的对象 id 才重编号，保留 ClipSlot/Send 的索引式小 id）
        static void remapTrackIds(juce::XmlElement* root, int& nextId)
        {
            std::map<int, int> idMap;
            std::function<void(juce::XmlElement*, bool)> pass1 = [&](juce::XmlElement* e, bool isRoot)
            {
                if (e == nullptr) return;
                const auto tag = e->getTagName();
                const bool skip = !isRoot && (tag == "Pointee" || tag == "KeyTrack" || tag == "WarpMarker" || tag == "RemoteableTimeSignature");
                if (!skip && e->hasAttribute("Id"))
                {
                    const auto s = e->getStringAttribute("Id");
                    const int oldId = s.getIntValue();
                    const bool numeric = s.isNotEmpty() && oldId > 0 && s == juce::String(oldId);
                    if (isRoot)
                    {
                        e->setAttribute("Id", nextId++);
                    }
                    else if (numeric && oldId > 50)
                    {
                        auto it = idMap.find(oldId);
                        if (it == idMap.end())
                        {
                            const int nid = nextId++;
                            idMap[oldId] = nid;
                            e->setAttribute("Id", nid);
                        }
                        else e->setAttribute("Id", it->second);
                    }
                }
                for (auto* c = e->getFirstChildElement(); c != nullptr; c = c->getNextElement()) pass1(c, false);
            };
            pass1(root, true);
            std::function<void(juce::XmlElement*)> pass2 = [&](juce::XmlElement* e)
            {
                if (e == nullptr) return;
                if (e->getTagName() == "Pointee" && e->hasAttribute("Id"))
                {
                    const int oldId = e->getStringAttribute("Id").getIntValue();
                    auto it = idMap.find(oldId);
                    if (it != idMap.end()) e->setAttribute("Id", it->second);
                }
                for (auto* c = e->getFirstChildElement(); c != nullptr; c = c->getNextElement()) pass2(c);
            };
            pass2(root);
        }

        static juce::XmlElement* buildDeviceFromTemplate(juce::XmlElement* devicesRoot, const juce::String& tag)
        {
            if (devicesRoot == nullptr || tag.isEmpty()) return nullptr;
            for (auto* d = devicesRoot->getFirstChildElement(); d != nullptr; d = d->getNextElement())
                if (d->hasTagName(tag)) return new juce::XmlElement(*d);
            return nullptr;
        }
    }

    bool exportAlsFile(const juce::File& destFile,
                       const Project& project,
                       const ProjectStore& store,
                       const juce::File& resourceDir,
                       AlsExportStats& stats,
                       juce::String* error)
    {
        auto fail = [&](const juce::String& msg) { if (error) *error = msg; return false; };
        if (destFile.getFullPathName().isEmpty()) return fail("导出路径为空");
        const auto templateFile = resourceDir.getChildFile("als_template.xml");
        const auto clipsFile = resourceDir.getChildFile("als_clips.xml");
        const auto devicesFile = resourceDir.getChildFile("als_devices.xml");
        auto templateRoot = juce::XmlDocument::parse(templateFile);
        auto clipsRoot = juce::XmlDocument::parse(clipsFile);
        auto devicesRoot = juce::XmlDocument::parse(devicesFile);
        if (templateRoot == nullptr) return fail("缺少 Live 导出模板：" + templateFile.getFullPathName());
        if (clipsRoot == nullptr) return fail("缺少片段模板：" + clipsFile.getFullPathName());
        if (devicesRoot == nullptr) return fail("缺少设备模板：" + devicesFile.getFullPathName());

        // 统一以 Live 12.0 基线（Translator 12000）写出，确保 Live 12.0 及以后所有版本的 12 系列都能打开
        templateRoot->setAttribute("MajorVersion", "5");
        templateRoot->setAttribute("MinorVersion", "12.0_12000");
        templateRoot->setAttribute("SchemaChangeCount", "16");
        templateRoot->setAttribute("Creator", "Ableton Live 12.0");

        auto* liveSet = xmlChild(templateRoot.get(), "LiveSet");
        auto* tracksEl = liveSet != nullptr ? xmlChild(liveSet, "Tracks") : nullptr;
        if (liveSet == nullptr || tracksEl == nullptr) return fail("Live 模板结构无效");

        // 先取出 MIDI / 音频轨道骨架
        std::unique_ptr<juce::XmlElement> protoMidi, protoAudio;
        {
            for (auto* t = tracksEl->getFirstChildElement(); t != nullptr; t = t->getNextElement())
            {
                if (t->hasTagName("MidiTrack") && protoMidi == nullptr) protoMidi = std::make_unique<juce::XmlElement>(*t);
                if (t->hasTagName("AudioTrack") && protoAudio == nullptr) protoAudio = std::make_unique<juce::XmlElement>(*t);
            }
        }
        if (protoMidi == nullptr || protoAudio == nullptr) return fail("Live 模板缺少 MIDI/音频轨道骨架");

        // 清理模板轨道，保留返回轨
        {
            std::vector<juce::XmlElement*> removeList;
            for (auto* t = tracksEl->getFirstChildElement(); t != nullptr; t = t->getNextElement())
                if (t->hasTagName("MidiTrack") || t->hasTagName("AudioTrack")) removeList.push_back(t);
            for (auto* t : removeList) tracksEl->removeChildElement(t, true);
        }

        auto* clipMidiProto = xmlChild(clipsRoot.get(), "MidiClip");
        auto* clipAudioProto = xmlChild(clipsRoot.get(), "AudioClip");
        if (clipMidiProto == nullptr || clipAudioProto == nullptr) return fail("片段模板结构无效");

        // 工程全局设置（所有位置/长度统一按拍写入 Live 的 Time / CurrentStart / CurrentEnd）
        const double barLen = sl::barLengthBeats(project.timeSigNum, project.timeSigDen);
        double maxEndBeats = 16.0;
        for (auto& t : project.tracks)
            for (auto& c : t.clips)
            {
                const bool warped = c.kind == "audio" && c.warpEnabled && c.warpMarkers.size() >= 2 && c.lengthBeats > 0.01;
                const double endB = c.kind == "midi" ? (c.startBeats + c.lengthBeats)
                                                     : (warped ? (c.startBeats + c.lengthBeats)
                                                               : (c.startBeats + c.durationSec * project.bpm / 60.0));
                maxEndBeats = juce::jmax(maxEndBeats, endB);
            }
        {
            auto* mainTrack = xmlChild(liveSet, "MasterTrack");
            if (mainTrack == nullptr) mainTrack = xmlChild(liveSet, "MainTrack");
            if (mainTrack != nullptr)
            {
                setVal(mainTrack, { "DeviceChain", "Mixer", "Tempo", "Manual" }, numStr(project.bpm));
                const int den = juce::jlimit(1, 16, project.timeSigDen);
                int pow = 0; int d = den; while (d > 1) { d /= 2; ++pow; }
                const int tsId = (juce::jlimit(1, 16, project.timeSigNum) - 1) + 99 * pow;
                setVal(mainTrack, { "DeviceChain", "Mixer", "TimeSignature", "Manual" }, juce::String(tsId));
                setVal(mainTrack, { "DeviceChain", "Mixer", "Volume", "Manual" }, numStr(juce::jlimit(0.0, 2.0, project.masterVolume)));

                // 主输出设备链映射
                auto* mainDevices = xmlPath(mainTrack, { "DeviceChain", "DeviceChain", "Devices" });
                if (mainDevices != nullptr)
                {
                    mainDevices->deleteAllChildElements();
                    for (auto& s : project.masterFx)
                    {
                        if (s.placeholder || s.type.startsWithIgnoreCase("vst")) { stats.devicesSkipped++; continue; }
                        const auto tag = liveTagForBuiltin(s.type);
                        if (tag.isEmpty()) { stats.devicesSkipped++; continue; }
                        if (auto* d = buildDeviceFromTemplate(devicesRoot.get(), tag))
                        {
                            setVal(d, { "On", "Manual" }, s.bypass ? "false" : "true");
                            mainDevices->addChildElement(d);
                            stats.devicesExported++;
                        }
                        else stats.devicesSkipped++;
                    }
                }
            }
            auto* transport = xmlChild(liveSet, "Transport");
            if (transport != nullptr)
            {
                const bool loop = project.loopEnabled && project.loopEndBeats > project.loopStartBeats + 0.05;
                setVal(transport, { "LoopOn" }, loop ? "true" : "false");
                setVal(transport, { "LoopStart" }, numStr(project.loopStartBeats));
                setVal(transport, { "LoopLength" }, numStr(loop ? project.loopEndBeats - project.loopStartBeats : maxEndBeats));
                setVal(transport, { "LoopIsSongStart" }, project.loopStartBeats <= 0.001 ? "true" : "false");
            }
            auto* scale = xmlChild(liveSet, "ScaleInformation");
            if (scale != nullptr)
            {
                static const char* notes[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
                const auto key = project.key.trim();
                int root = 0;
                for (int i = 0; i < 12; ++i) if (key.startsWithIgnoreCase(notes[i])) root = i;
                int scaleIdx = 1;
                const auto kLow = key.toLowerCase();
                for (int i = 0; i < 20; ++i)
                {
                    if (kLow.endsWith(scaleIndexName(i))) { scaleIdx = i; break; }
                }
                const bool legacyScale = (xmlChild(scale, "RootNote") != nullptr);
                setVal(scale, { legacyScale ? "RootNote" : "Root" }, juce::String(root));
                setVal(scale, { "Name" }, juce::String(scaleIdx));
            }
        }

        int nextId = 200000;
        int nextClipId = 0;
        const auto destDir = destFile.getParentDirectory();
        const auto baseName = juce::File::createLegalFileName(project.name.isNotEmpty() ? project.name : destFile.getFileNameWithoutExtension());
        const auto sampleDir = destDir.getChildFile("Samples").getChildFile(baseName.isNotEmpty() ? baseName : "ShengLan");
        std::map<juce::String, juce::String> copiedAssets; // assetId -> relative path

        auto ensureSampleCopied = [&](const juce::String& assetId, juce::String& relPathOut, juce::String& absPathOut) -> bool
        {
            auto it = copiedAssets.find(assetId);
            if (it != copiedAssets.end())
            {
                relPathOut = it->second;
                absPathOut = destDir.getChildFile(relPathOut).getFullPathName().replaceCharacter('\\', '/');
                return true;
            }
            const auto src = store.getAssetFile(assetId);
            if (!src.existsAsFile()) return false;
            sampleDir.createDirectory();
            const auto dstName = juce::File::createLegalFileName(src.getFileName());
            const auto dst = sampleDir.getChildFile(dstName);
            if (!dst.existsAsFile() || dst.getSize() != src.getSize())
            {
                if (dst.existsAsFile()) dst.deleteFile();
                if (!src.copyFileTo(dst)) return false;
                stats.samplesCopied++;
            }
            const auto rel = "Samples/" + sampleDir.getFileName() + "/" + dstName;
            copiedAssets[assetId] = rel;
            relPathOut = rel;
            absPathOut = dst.getFullPathName().replaceCharacter('\\', '/');
            return true;
        };

        int insertIndex = 0;
        for (auto& t : project.tracks)
        {
            const bool isMidi = (t.kind == "midi");
            auto track = std::make_unique<juce::XmlElement>(isMidi ? *protoMidi : *protoAudio);
            const int colorIdx = roleColorIndex(t.role);

            // 名称与颜色
            auto* nameNode = xmlEnsure(track.get(), "Name");
            setVal(nameNode, { "EffectiveName" }, t.name);
            setVal(nameNode, { "UserName" }, t.name);
            setVal(nameNode, { "Annotation" }, "");
            setVal(nameNode, { "MemorizedFirstClipName" }, "");
            setVal(track.get(), { "Color" }, juce::String(colorIdx));

            // 混音参数
            setVal(track.get(), { "DeviceChain", "Mixer", "Volume", "Manual" }, numStr(juce::jlimit(0.0, 2.0, t.volume)));
            setVal(track.get(), { "DeviceChain", "Mixer", "Pan", "Manual" }, numStr(juce::jlimit(-1.0, 1.0, t.pan)));
            setVal(track.get(), { "DeviceChain", "Mixer", "On", "Manual" }, t.muted ? "false" : "true");
            // Live 12.0 使用 SoloSink(RemoteableBool)；12.1+ 增加了 Solo(TimeableBool)，按模板实际字段写入，避免生成 12.0 不识别的节点
            if (auto* mixer = xmlPath(track.get(), { "DeviceChain", "Mixer" }))
            {
                if (auto* soloNode = xmlChild(mixer, "Solo"))
                    setVal(soloNode, { "Manual" }, t.solo ? "true" : "false");
                else if (auto* soloSink = xmlChild(mixer, "SoloSink"))
                    soloSink->setAttribute("Value", t.solo ? "true" : "false");
            }

            // 设备链映射
            auto* devices = xmlPath(track.get(), { "DeviceChain", "DeviceChain", "Devices" });
            if (devices != nullptr)
            {
                devices->deleteAllChildElements();
                auto addSlots = [&](const std::vector<EffectSlot>& slots)
                {
                    for (auto& s : slots)
                    {
                        if (s.placeholder || s.type.startsWithIgnoreCase("vst")) { stats.devicesSkipped++; continue; }
                        const auto tag = liveTagForBuiltin(s.type);
                        if (tag.isEmpty()) { stats.devicesSkipped++; continue; }
                        if (auto* d = buildDeviceFromTemplate(devicesRoot.get(), tag))
                        {
                            setVal(d, { "On", "Manual" }, s.bypass ? "false" : "true");
                            devices->addChildElement(d);
                            stats.devicesExported++;
                        }
                        else stats.devicesSkipped++;
                    }
                };
                if (!t.instruments.empty()) addSlots(t.instruments);
                addSlots(t.inserts);
            }

            // 片段
            if (isMidi)
            {
                auto* events = xmlPath(track.get(), { "DeviceChain", "MainSequencer", "ClipTimeable", "ArrangerAutomation", "Events" });
                if (events == nullptr)
                {
                    auto* arr = xmlEnsurePath(track.get(), { "DeviceChain", "MainSequencer", "ClipTimeable", "ArrangerAutomation" });
                    events = xmlEnsure(arr, "Events");
                }
                events->deleteAllChildElements();
                for (auto& c : t.clips)
                {
                    if (c.kind != "midi") continue;
                    // Live 的 MIDI 内容坐标以片段所在小节的起点为 0：
                    // LoopStart = 片段在所在小节内的偏移；音符 Time = 该偏移 + 片段内局部拍。
                    // 例如 120BPM 4/4 第 17 拍（start=16）落在小节起点，LoopStart=0；
                    // 若片段起点为 17 拍（第 5 小节第 2 拍），则 LoopStart=1，音符 Time 也要整体 +1，
                    // 否则 Live 会把局部拍直接贴到小节线，造成整段音符提前/裁切。
                    const double loopOffset = sl::liveMidiLoopOffset(c.startBeats, barLen);
                    const double clipLen = juce::jmax(0.05, c.lengthBeats);
                    const double loopEnd = loopOffset + clipLen;
                    auto clip = std::make_unique<juce::XmlElement>(*clipMidiProto);
                    clip->setAttribute("Id", nextClipId++);
                    clip->setAttribute("Time", numStr(c.startBeats));
                    setVal(clip.get(), { "CurrentStart" }, numStr(c.startBeats));
                    setVal(clip.get(), { "CurrentEnd" }, numStr(c.startBeats + clipLen));
                    setVal(clip.get(), { "Loop", "LoopStart" }, numStr(loopOffset));
                    setVal(clip.get(), { "Loop", "LoopEnd" }, numStr(loopEnd));
                    setVal(clip.get(), { "Loop", "StartRelative" }, "0");
                    setVal(clip.get(), { "Loop", "LoopOn" }, "true");
                    setVal(clip.get(), { "Loop", "OutMarker" }, numStr(loopEnd));
                    setVal(clip.get(), { "Loop", "HiddenLoopStart" }, numStr(loopOffset));
                    setVal(clip.get(), { "Loop", "HiddenLoopEnd" }, numStr(loopEnd));
                    setVal(clip.get(), { "Name" }, c.name.isNotEmpty() ? c.name : juce::String("MIDI Clip"));
                    setVal(clip.get(), { "Color" }, juce::String(colorIdx));
                    setVal(clip.get(), { "Disabled" }, "false");

                    auto* notesEl = xmlEnsure(clip.get(), "Notes");
                    auto* keyTracks = xmlEnsure(notesEl, "KeyTracks");
                    keyTracks->deleteAllChildElements();
                    std::map<int, std::vector<const MidiNote*>> byPitch;
                    for (auto& n : c.notes) byPitch[juce::jlimit(0, 127, n.pitch)].push_back(&n);
                    int noteId = 1;
                    for (auto& kv : byPitch)
                    {
                        auto* kt = new juce::XmlElement("KeyTrack");
                        kt->setAttribute("Id", kv.first);
                        auto* kn = kt->createNewChildElement("Notes");
                        for (auto* n : kv.second)
                        {
                            auto* ev = kn->createNewChildElement("MidiNoteEvent");
                            ev->setAttribute("Time", numStr(loopOffset + n->startBeats));
                            ev->setAttribute("Duration", numStr(juce::jmax(0.01, n->durationBeats)));
                            ev->setAttribute("Velocity", juce::String(juce::jlimit(1, 127, n->velocity)));
                            ev->setAttribute("OffVelocity", "64");
                            ev->setAttribute("NoteId", juce::String(noteId++));
                            stats.notes++;
                        }
                        auto* mk = kt->createNewChildElement("MidiKey");
                        mk->setAttribute("Value", juce::String(kv.first));
                        keyTracks->addChildElement(kt);
                    }
                    if (auto* nep = xmlPath(notesEl, { "PerNoteEventStore", "EventLists" })) nep->deleteAllChildElements();
                    // 12.0 模板没有 ProbabilityGroupIdGenerator/NoteProbabilityGroups；仅在字段存在时更新，绝不追加未知节点
                    if (auto* npg = xmlChild(notesEl, "NoteProbabilityGroups")) npg->deleteAllChildElements();
                    if (auto* pgGen = xmlChild(notesEl, "ProbabilityGroupIdGenerator"))
                        setVal(pgGen, { "NextId" }, "1");
                    if (auto* noteIdGen = xmlChild(notesEl, "NoteIdGenerator"))
                        setVal(noteIdGen, { "NextId" }, juce::String(noteId));
                    events->addChildElement(clip.release());
                    stats.midiClips++;
                }
            }
            else
            {
                auto* events = xmlPath(track.get(), { "DeviceChain", "MainSequencer", "Sample", "ArrangerAutomation", "Events" });
                if (events == nullptr)
                {
                    auto* arr = xmlEnsurePath(track.get(), { "DeviceChain", "MainSequencer", "Sample", "ArrangerAutomation" });
                    events = xmlEnsure(arr, "Events");
                }
                events->deleteAllChildElements();
                for (auto& c : t.clips)
                {
                    if (c.kind != "audio") continue;
                    juce::String rel, abs;
                    if (!ensureSampleCopied(c.assetId, rel, abs))
                    {
                        stats.warnings.add("片段「" + c.name + "」对应的音频素材缺失，未写入 .als");
                        continue;
                    }
                    auto clip = std::make_unique<juce::XmlElement>(*clipAudioProto);
                    clip->setAttribute("Id", nextClipId++);
                    clip->setAttribute("Time", numStr(c.startBeats));
                    const bool warped = c.warpEnabled && c.warpMarkers.size() >= 2;
                    const double start = c.startBeats;
                    const double warpOutBeats = juce::jmax(0.05, c.lengthBeats > 0.01 ? c.lengthBeats : c.durationSec * project.bpm / 60.0);
                    // CurrentStart / CurrentEnd 始终是编排拍；Loop 区域在 Warp 时是内容拍，非 Warp 时是素材秒
                    const double end = warped ? (start + warpOutBeats)
                                              : (start + juce::jmax(0.05, c.durationSec * project.bpm / 60.0));
                    setVal(clip.get(), { "CurrentStart" }, numStr(start));
                    setVal(clip.get(), { "CurrentEnd" }, numStr(end));
                    setVal(clip.get(), { "Loop", "StartRelative" }, "0");
                    setVal(clip.get(), { "Loop", "LoopOn" }, "false");
                    double loopStartVal = 0.0, loopEndVal = 0.0;
                    if (warped)
                    {
                        setVal(clip.get(), { "IsWarped" }, "true");
                        loopStartVal = c.warpContentStartBeats;
                        loopEndVal = c.warpContentStartBeats + warpOutBeats;
                        setVal(clip.get(), { "Loop", "LoopStart" }, numStr(loopStartVal));
                        setVal(clip.get(), { "Loop", "LoopEnd" }, numStr(loopEndVal));
                        auto* wm = xmlEnsure(clip.get(), "WarpMarkers");
                        wm->deleteAllChildElements();
                        int idx = 0;
                        auto markers = c.warpMarkers;
                        std::sort(markers.begin(), markers.end(), [](const WarpPoint& a, const WarpPoint& b) { return a.beat < b.beat; });
                        for (auto& m : markers)
                        {
                            auto* wn = wm->createNewChildElement("WarpMarker");
                            wn->setAttribute("Id", idx++);
                            wn->setAttribute("SecTime", numStr(m.sec));
                            wn->setAttribute("BeatTime", numStr(m.beat));
                        }
                        stats.warpedClips++;
                    }
                    else
                    {
                        setVal(clip.get(), { "IsWarped" }, "false");
                        loopStartVal = juce::jmax(0.0, c.offsetSec);
                        loopEndVal = loopStartVal + juce::jmax(0.02, c.durationSec);
                        setVal(clip.get(), { "Loop", "LoopStart" }, numStr(loopStartVal));
                        setVal(clip.get(), { "Loop", "LoopEnd" }, numStr(loopEndVal));
                        if (auto* wm = xmlChild(clip.get(), "WarpMarkers")) wm->deleteAllChildElements();
                    }
                    setVal(clip.get(), { "Loop", "OutMarker" }, numStr(loopEndVal));
                    setVal(clip.get(), { "Loop", "HiddenLoopStart" }, numStr(loopStartVal));
                    setVal(clip.get(), { "Loop", "HiddenLoopEnd" }, numStr(loopEndVal));
                    setVal(clip.get(), { "Name" }, c.name.isNotEmpty() ? c.name : juce::String("Audio Clip"));
                    setVal(clip.get(), { "Color" }, juce::String(colorIdx));
                    setVal(clip.get(), { "Disabled" }, "false");
                    setVal(clip.get(), { "Fades", "FadeInLength" }, numStr(juce::jmax(0.0, c.fadeInSec)));
                    setVal(clip.get(), { "Fades", "FadeOutLength" }, numStr(juce::jmax(0.0, c.fadeOutSec)));
                    setVal(clip.get(), { "Fades", "IsDefaultFadeIn" }, c.fadeInSec > 0.0001 ? "false" : "true");
                    setVal(clip.get(), { "Fades", "IsDefaultFadeOut" }, c.fadeOutSec > 0.0001 ? "false" : "true");
                    setVal(clip.get(), { "SampleVolume" }, numStr(juce::jlimit(0.0, 2.0, c.gain)));

                    // 采样文件引用
                    auto* fileRef = xmlPath(clip.get(), { "SampleRef", "FileRef" });
                    if (fileRef != nullptr)
                    {
                        const auto src = store.getAssetFile(c.assetId);
                        setVal(fileRef, { "RelativePathType" }, "0");
                        setVal(fileRef, { "RelativePath" }, rel);
                        setVal(fileRef, { "Path" }, abs);
                        setVal(fileRef, { "Type" }, "2");
                        setVal(fileRef, { "LivePackName" }, "");
                        setVal(fileRef, { "LivePackId" }, "");
                        setVal(fileRef, { "OriginalFileSize" }, juce::String(src.existsAsFile() ? src.getSize() : 0));
                        setVal(fileRef, { "OriginalCrc" }, "0");
                        // SourceHint 是 Live 12.1+ 字段，12.0 模板中不存在，只有存在时才写入
                        if (auto* hint = xmlChild(fileRef, "SourceHint")) hint->setAttribute("Value", "");
                    }
                    events->addChildElement(clip.release());
                    stats.audioClips++;
                }
            }

            remapTrackIds(track.get(), nextId);
            tracksEl->insertChildElement(track.release(), insertIndex++);
            stats.tracks++;
        }

        // 更新 NextPointeeId
        auto* npi = xmlChild(liveSet, "NextPointeeId");
        if (npi != nullptr) npi->setAttribute("Value", juce::String(nextId + 10000));

        stats.warnings.add("Live 工程已导出：支持轨道/片段/音符/音频素材/Warp 与内置效果器映射；VST3 插件、Live 占位乐器与部分未映射内置效果（Gate/Limiter）不会写入 .als，请在 Live 中手动挂载");
        if (stats.devicesSkipped > 0)
            stats.warnings.add("有 " + juce::String(stats.devicesSkipped) + " 个插件/占位设备无法写入 .als（需在 Live 中手动添加同款插件）");

        destDir.createDirectory();
        const auto tmp = destFile.getSiblingFile(destFile.getFileName() + ".tmp");
        tmp.deleteFile();
        {
            juce::FileOutputStream out(tmp);
            if (!out.openedOk()) return fail("无法写入目标文件：" + destFile.getFullPathName());
            juce::GZIPCompressorOutputStream gz(out, 6, juce::GZIPCompressorOutputStream::windowBitsGZIP);
            templateRoot->writeTo(gz);
            gz.flush();
        }
        if (destFile.existsAsFile()) destFile.deleteFile();
        if (!tmp.moveFileTo(destFile)) return fail("无法写入目标位置：" + destFile.getFullPathName());
        return true;
    }
}