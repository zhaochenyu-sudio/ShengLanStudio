#include "ProjectStore.h"

namespace sl
{
    static juce::var prop(const juce::DynamicObject* o, const char* name, const juce::var& def = {})
    {
        if (o == nullptr) return def;
        return o->hasProperty(name) ? o->getProperty(name) : def;
    }
    static double numProp(const juce::DynamicObject* o, const char* name, double def)
    {
        auto v = prop(o, name);
        if (v.isVoid() || v.isUndefined()) return def;
        const double d = static_cast<double>(v);
        return std::isfinite(d) ? d : def;
    }
    static bool boolProp(const juce::DynamicObject* o, const char* name, bool def)
    {
        auto v = prop(o, name);
        if (v.isVoid() || v.isUndefined()) return def;
        return static_cast<bool>(v);
    }
    static juce::String strProp(const juce::DynamicObject* o, const char* name, const juce::String& def = {})
    {
        auto v = prop(o, name);
        if (v.isVoid() || v.isUndefined()) return def;
        return v.toString();
    }

    ProjectStore::ProjectStore()
    {
        if (const char* env = std::getenv("SHENGLAN_DATA"))
            data = juce::File(juce::String::fromUTF8(env));
        else
            data = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("ShengLanStudio");

        projectsDir().createDirectory();
        assetsDir().createDirectory();
        exportsDir().createDirectory();
        migrateLegacyIfNeeded();
    }

    void ProjectStore::migrateLegacyIfNeeded()
    {
        // 首次运行自动迁移旧版 v1.x 的工程与素材（只复制，不修改旧目录）
        if (projectsDir().findChildFiles(juce::File::findFiles, false, "*.json").size() > 0)
            return;

        const juce::File legacy = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile("Programs").getChildFile("ShengLanStudio").getChildFile("data");
        if (!legacy.isDirectory()) return;
        const juce::File oldProjects = legacy.getChildFile("projects");
        const juce::File oldAssets = legacy.getChildFile("assets");
        if (oldProjects.isDirectory())
            for (auto& f : oldProjects.findChildFiles(juce::File::findFiles, false, "*.json"))
                f.copyFileTo(projectsDir().getChildFile(f.getFileName()));
        if (oldAssets.isDirectory())
        {
            for (auto& f : oldAssets.findChildFiles(juce::File::findFiles, false, "*.json"))
                f.copyFileTo(assetsDir().getChildFile(f.getFileName()));
            for (auto& f : oldAssets.findChildFiles(juce::File::findFiles, false, "*.wav"))
                f.copyFileTo(assetsDir().getChildFile(f.getFileName()));
        }
    }

    juce::File ProjectStore::getAssetFile(const juce::String& assetId) const
    {
        auto wav = assetsDir().getChildFile(assetId + ".wav");
        if (wav.existsAsFile()) return wav;
        auto flac = assetsDir().getChildFile(assetId + ".flac");
        if (flac.existsAsFile()) return flac;
        return wav;
    }

    juce::File ProjectStore::modelsDir() const
    {
        auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        const juce::Array<juce::File> candidates = {
            exeDir.getChildFile("models"),
            exeDir.getParentDirectory().getChildFile("models"),
            juce::File("D:\\ShengLanNative\\Models"),
            juce::File::getCurrentWorkingDirectory().getChildFile("Models")
        };
        for (auto& c : candidates)
            if (c.getChildFile("nmp.onnx").existsAsFile() || c.getChildFile("mix_v0.json").existsAsFile())
                return c;
        return candidates[0];
    }

    juce::File ProjectStore::projectFile(const juce::String& projectId) const
    {
        return projectsDir().getChildFile(projectId + ".json");
    }

    std::vector<juce::File> ProjectStore::listProjectFiles() const
    {
        auto files = projectsDir().findChildFiles(juce::File::findFiles, false, "*.json");
        files.sort();
        std::vector<juce::File> out;
        for (int i = files.size(); --i >= 0;) out.push_back(files[i]);
        return out;
    }

    Project ProjectStore::loadProject(const juce::File& file) const
    {
        Project p;
        p.id = file.getFileNameWithoutExtension();
        p.createdAt = juce::Time::getCurrentTime().toMilliseconds() / 1000.0;
        if (!file.existsAsFile()) return p;

        // .aistudio：ZIP 单文件工程（project.json + manifest.json + assets/*.wav）
        if (file.hasFileExtension("aistudio"))
        {
            juce::ZipFile zip(file);
            const auto* pj = zip.getEntry("project.json");
            if (pj == nullptr) return p;
            const int pjIdx = zip.getIndexOfFileName("project.json");
            std::unique_ptr<juce::InputStream> jsonStream(zip.createStreamForEntry(pjIdx));
            if (jsonStream == nullptr) return p;
            const auto jsonText = jsonStream->readEntireStreamAsString();
            // 解包内嵌素材到本地缓存目录，保持原素材 ID 不变
            assetsDir().createDirectory();
            for (int i = 0; i < zip.getNumEntries(); ++i)
            {
                const auto* e = zip.getEntry(i);
                if (e == nullptr) continue;
                const auto name = e->filename;
                if (!name.startsWith("assets/")) continue;
                const auto base = juce::File::createLegalFileName(juce::File(name).getFileName());
                if (base.isEmpty() || base.contains("..")) continue;
                const auto dest = assetsDir().getChildFile(base);
                if (dest.existsAsFile() && dest.getSize() == e->uncompressedSize) continue;
                std::unique_ptr<juce::InputStream> in(zip.createStreamForEntry(i));
                if (in == nullptr) continue;
                dest.deleteFile();
                if (auto out = std::make_unique<juce::FileOutputStream>(dest); out->openedOk())
                {
                    out->writeFromInputStream(*in, -1);
                    out->flush();
                }
            }
            auto tmp = juce::File::getSpecialLocation(juce::File::tempDirectory)
                           .getChildFile("sl_aistudio_" + juce::Uuid().toString() + ".json");
            if (!tmp.replaceWithText(jsonText)) return p;
            Project loaded = loadProject(tmp);
            tmp.deleteFile();
            if (loaded.id.isEmpty()) loaded.id = p.id;
            return loaded;
        }

        juce::var root = juce::JSON::parse(file);
        auto* o = root.getDynamicObject();
        if (o == nullptr) return p;

        p.id = strProp(o, "id", p.id);
        p.name = strProp(o, "name", "未命名工程");
        p.bpm = juce::jlimit(30.0, 300.0, numProp(o, "bpm", 120.0));
        p.key = strProp(o, "key", "C minor");
        p.masterVolume = juce::jlimit(0.0, 2.5, numProp(o, "masterVolume", 0.85));
        p.loopEnabled = boolProp(o, "loopEnabled", false);
        p.loopStartBeats = numProp(o, "loopStartBeats", 0.0);
        p.loopEndBeats = numProp(o, "loopEndBeats", 16.0);
        p.masterAiTrimDb = numProp(o, "masterAiTrimDb", 0.0);
        p.schemaVersion = (int)numProp(o, "schemaVersion", 1);
        p.createdAt = numProp(o, "createdAt", p.createdAt);
        p.updatedAt = numProp(o, "updatedAt", p.createdAt);
        if (auto* ts = prop(o, "timeSignature").getArray())
        {
            if (ts->size() >= 2) { p.timeSigNum = (int)(*ts)[0]; p.timeSigDen = (int)(*ts)[1]; }
        }
        p.timeSigNum = juce::jlimit(1, 16, (int)numProp(o, "timeSigNum", p.timeSigNum));
        p.timeSigDen = juce::jlimit(1, 16, (int)numProp(o, "timeSigDen", p.timeSigDen));

        if (auto* assetsObj = prop(o, "assets").getDynamicObject())
        {
            for (auto& entry : assetsObj->getProperties())
            {
                const auto key = entry.name.toString();
                auto* ao = entry.value.getDynamicObject();
                Asset a;
                a.id = key;
                a.name = strProp(ao, "name", key);
                a.kind = strProp(ao, "kind", "audio");
                a.role = strProp(ao, "role", "import");
                a.durationSec = numProp(ao, "duration", numProp(ao, "durationSec", 0.0));
                a.sampleRate = (int)numProp(ao, "sampleRate", 44100);
                a.channels = (int)numProp(ao, "channels", 2);
                p.assets[key] = a;
            }
        }

        if (auto* tracks = prop(o, "tracks").getArray())
        {
            for (auto& tv : *tracks)
            {
                auto* to = tv.getDynamicObject();
                if (to == nullptr) continue;
                Track t;
                t.id = strProp(to, "id", newId("t"));
                t.name = strProp(to, "name", "轨道");
                t.kind = strProp(to, "kind", "audio");
                t.role = strProp(to, "role", "other");
                t.color = strProp(to, "color", defaultColorForRole(t.role));
                t.volume = clampd(numProp(to, "volume", 0.8), 0.0, 2.5);
                t.pan = clampd(numProp(to, "pan", 0.0), -1.0, 1.0);
                t.muted = boolProp(to, "muted", false);
                t.solo = boolProp(to, "solo", false);
                t.armed = boolProp(to, "armed", false);
                t.locked = boolProp(to, "locked", false);
                t.aiLocked = boolProp(to, "aiLocked", false);
                t.aiTrimDb = clampd(numProp(to, "aiTrimDb", 0.0), -12.0, 12.0);
                t.sendA = clampd(numProp(to, "sendA", 0.0), 0.0, 1.0);
                t.sendB = clampd(numProp(to, "sendB", 0.0), 0.0, 1.0);

                if (auto* clips = prop(to, "clips").getArray())
                {
                    for (auto& cv : *clips)
                    {
                        auto* co = cv.getDynamicObject();
                        if (co == nullptr) continue;
                        Clip c;
                        c.id = strProp(co, "id", newId("c"));
                        c.name = strProp(co, "name", "");
                        c.kind = strProp(co, "kind", "audio");
                        c.assetId = strProp(co, "assetId", "");
                        c.startBeats = numProp(co, "startBeats", 0.0);
                        c.offsetSec = numProp(co, "offsetSec", 0.0);
                        c.durationSec = numProp(co, "durationSec", 0.0);
                        c.lengthBeats = numProp(co, "lengthBeats", 8.0);
                        c.gain = numProp(co, "gain", 1.0);
                        c.fadeInSec = numProp(co, "fadeInSec", 0.0);
                        c.fadeOutSec = numProp(co, "fadeOutSec", 0.0);
                        c.reversed = (bool)prop(co, "reversed");
                        c.warpEnabled = boolProp(co, "warpEnabled", false);
                        c.warpContentStartBeats = numProp(co, "warpContentStartBeats", 0.0);
                        if (auto* wm = prop(co, "warpMarkers").getArray())
                        {
                            for (auto& wv : *wm)
                            {
                                auto* wo = wv.getDynamicObject();
                                if (wo == nullptr) continue;
                                WarpPoint wp;
                                wp.beat = numProp(wo, "beat", 0.0);
                                wp.sec = numProp(wo, "sec", 0.0);
                                c.warpMarkers.push_back(wp);
                            }
                        }
                        if (auto* notes = prop(co, "notes").getArray())
                        {
                            for (auto& nv : *notes)
                            {
                                auto* no = nv.getDynamicObject();
                                if (no == nullptr) continue;
                                MidiNote n;
                                n.pitch = juce::jlimit(0, 127, (int)numProp(no, "pitch", 60));
                                n.startBeats = numProp(no, "startBeats", 0.0);
                                n.durationBeats = juce::jmax(0.05, numProp(no, "durationBeats", 0.5));
                                n.velocity = juce::jlimit(1, 127, (int)numProp(no, "velocity", 90));
                                c.notes.push_back(n);
                            }
                        }
                        t.clips.push_back(std::move(c));
                    }
                }

                auto parseFx = [](const juce::var& fxv, std::vector<EffectSlot>& dst) {
                    auto* arr = fxv.getArray();
                    if (arr == nullptr) return;
                    for (auto& ev : *arr)
                    {
                        EffectSlot s;
                        if (auto* eo = ev.getDynamicObject())
                        {
                            s.id = strProp(eo, "id", newId("fx"));
                            s.type = strProp(eo, "type", strProp(eo, "kind", "eq"));
                            s.bypass = boolProp(eo, "bypass", false);
                            s.pluginId = strProp(eo, "pluginId", "");
                            s.pluginName = strProp(eo, "pluginName", "");
                            s.pluginFormat = strProp(eo, "pluginFormat", "VST3");
                            s.sourceDevice = strProp(eo, "sourceDevice", "");
                            s.placeholder = boolProp(eo, "placeholder", false);
                            if (auto* ps = prop(eo, "params").getDynamicObject())
                                for (auto& pe : ps->getProperties())
                                    s.params[pe.name.toString()] = (double)pe.value;
                        }
                        else
                        {
                            s.type = ev.toString();
                        }
                        if (s.type.isNotEmpty()) dst.push_back(s);
                    }
                };
                parseFx(prop(to, "inserts"), t.inserts);
                parseFx(prop(to, "instruments"), t.instruments);
                if (t.instruments.empty())
                {
                    const auto inst = strProp(to, "instrument", "");
                    if (inst.isNotEmpty() && inst != "none")
                    {
                        EffectSlot s;
                        s.id = newId("inst");
                        s.type = "vst3i";
                        s.pluginId = inst;
                        s.pluginName = inst;
                        t.instruments.push_back(s);
                    }
                }
                p.tracks.push_back(std::move(t));
            }
        }

        auto parseFx = [](const juce::var& fxv, std::vector<EffectSlot>& dst) {
            auto* arr = fxv.getArray();
            if (arr == nullptr) return;
            for (auto& ev : *arr)
            {
                EffectSlot s;
                if (auto* eo = ev.getDynamicObject())
                {
                    s.id = strProp(eo, "id", newId("fx"));
                    s.type = strProp(eo, "type", strProp(eo, "kind", "eq"));
                    s.bypass = boolProp(eo, "bypass", false);
                    s.pluginId = strProp(eo, "pluginId", "");
                    s.pluginName = strProp(eo, "pluginName", "");
                    s.pluginFormat = strProp(eo, "pluginFormat", "VST3");
                    s.sourceDevice = strProp(eo, "sourceDevice", "");
                    s.placeholder = boolProp(eo, "placeholder", false);
                    if (auto* ps = prop(eo, "params").getDynamicObject())
                        for (auto& pe : ps->getProperties())
                            s.params[pe.name.toString()] = (double)pe.value;
                }
                else s.type = ev.toString();
                if (s.type.isNotEmpty()) dst.push_back(s);
            }
        };
        parseFx(prop(o, "masterFx"), p.masterFx);

        if (p.tracks.empty())
        {
            // 新建工程默认给两轨，便于直接上手
            Track a; a.id = newId("t"); a.name = "音频轨 1"; a.kind = "audio"; a.role = "import"; a.color = defaultColorForRole("import");
            Track m; m.id = newId("t"); m.name = "MIDI 轨 1"; m.kind = "midi"; m.role = "lead"; m.color = defaultColorForRole("lead");
            p.tracks.push_back(a); p.tracks.push_back(m);
        }
        return p;
    }

    static juce::var fxToVar(const std::vector<EffectSlot>& list)
    {
        juce::Array<juce::var> arr;
        for (auto& s : list)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty("id", s.id);
            o->setProperty("type", s.type);
            o->setProperty("bypass", s.bypass);
            o->setProperty("pluginId", s.pluginId);
            o->setProperty("pluginName", s.pluginName);
            o->setProperty("pluginFormat", s.pluginFormat);
            o->setProperty("sourceDevice", s.sourceDevice);
            o->setProperty("placeholder", s.placeholder);
            auto* po = new juce::DynamicObject();
            for (auto& kv : s.params) po->setProperty(kv.first, kv.second);
            o->setProperty("params", juce::var(po));
            arr.add(juce::var(o));
        }
        return arr;
    }

    juce::String ProjectStore::serializeProject(const Project& pIn) const
    {
        Project p = pIn;
        p.updatedAt = juce::Time::getCurrentTime().toMilliseconds() / 1000.0;
        auto* o = new juce::DynamicObject();
        o->setProperty("id", p.id);
        o->setProperty("name", p.name);
        o->setProperty("bpm", p.bpm);
        o->setProperty("key", p.key);
        o->setProperty("timeSigNum", p.timeSigNum);
        o->setProperty("timeSigDen", p.timeSigDen);
        juce::Array<juce::var> ts; ts.add(p.timeSigNum); ts.add(p.timeSigDen);
        o->setProperty("timeSignature", ts);
        o->setProperty("masterVolume", p.masterVolume);
        o->setProperty("loopEnabled", p.loopEnabled);
        o->setProperty("loopStartBeats", p.loopStartBeats);
        o->setProperty("loopEndBeats", p.loopEndBeats);
        o->setProperty("masterAiTrimDb", p.masterAiTrimDb);
        o->setProperty("createdAt", p.createdAt);
        o->setProperty("updatedAt", p.updatedAt);
        o->setProperty("schemaVersion", 3);
        o->setProperty("engine", "C++/JUCE native");

        auto* assetsObj = new juce::DynamicObject();
        for (auto& kv : p.assets)
        {
            auto* ao = new juce::DynamicObject();
            ao->setProperty("id", kv.second.id);
            ao->setProperty("name", kv.second.name);
            ao->setProperty("kind", kv.second.kind);
            ao->setProperty("role", kv.second.role);
            ao->setProperty("duration", kv.second.durationSec);
            ao->setProperty("sampleRate", kv.second.sampleRate);
            ao->setProperty("channels", kv.second.channels);
            assetsObj->setProperty(kv.first, juce::var(ao));
        }
        o->setProperty("assets", juce::var(assetsObj));

        juce::Array<juce::var> tracksArr;
        for (auto& t : p.tracks)
        {
            auto* to = new juce::DynamicObject();
            to->setProperty("id", t.id); to->setProperty("name", t.name);
            to->setProperty("kind", t.kind); to->setProperty("role", t.role);
            to->setProperty("color", t.color); to->setProperty("volume", t.volume);
            to->setProperty("pan", t.pan); to->setProperty("muted", t.muted);
            to->setProperty("solo", t.solo); to->setProperty("armed", t.armed);
            to->setProperty("locked", t.locked); to->setProperty("aiLocked", t.aiLocked);
            to->setProperty("aiTrimDb", t.aiTrimDb);
            to->setProperty("sendA", t.sendA); to->setProperty("sendB", t.sendB);
            juce::Array<juce::var> clipsArr;
            for (auto& c : t.clips)
            {
                auto* co = new juce::DynamicObject();
                co->setProperty("id", c.id); co->setProperty("name", c.name);
                co->setProperty("kind", c.kind); co->setProperty("assetId", c.assetId);
                co->setProperty("startBeats", c.startBeats); co->setProperty("offsetSec", c.offsetSec);
                co->setProperty("durationSec", c.durationSec); co->setProperty("lengthBeats", c.lengthBeats);
                co->setProperty("gain", c.gain); co->setProperty("fadeInSec", c.fadeInSec);
                co->setProperty("fadeOutSec", c.fadeOutSec); co->setProperty("reversed", c.reversed);
                co->setProperty("warpEnabled", c.warpEnabled);
                co->setProperty("warpContentStartBeats", c.warpContentStartBeats);
                if (!c.warpMarkers.empty())
                {
                    juce::Array<juce::var> wms;
                    for (auto& w : c.warpMarkers)
                    {
                        auto* wo = new juce::DynamicObject();
                        wo->setProperty("beat", w.beat); wo->setProperty("sec", w.sec);
                        wms.add(juce::var(wo));
                    }
                    co->setProperty("warpMarkers", wms);
                }
                if (c.kind == "midi")
                {
                    juce::Array<juce::var> ns;
                    for (auto& n : c.notes)
                    {
                        auto* no = new juce::DynamicObject();
                        no->setProperty("pitch", n.pitch); no->setProperty("startBeats", n.startBeats);
                        no->setProperty("durationBeats", n.durationBeats); no->setProperty("velocity", n.velocity);
                        ns.add(juce::var(no));
                    }
                    co->setProperty("notes", ns);
                }
                clipsArr.add(juce::var(co));
            }
            to->setProperty("clips", clipsArr);
            to->setProperty("inserts", fxToVar(t.inserts));
            to->setProperty("instruments", fxToVar(t.instruments));
            tracksArr.add(juce::var(to));
        }
        o->setProperty("tracks", tracksArr);
        o->setProperty("masterFx", fxToVar(p.masterFx));

        return juce::JSON::toString(juce::var(o), false);
    }

    bool ProjectStore::saveProject(const Project& p, juce::String* error) const
    {
        const auto file = projectFile(p.id);
        if (!file.replaceWithText(serializeProject(p)))
        {
            if (error) *error = "无法写入工程文件：" + file.getFullPathName();
            return false;
        }
        return true;
    }

    bool ProjectStore::saveProjectFile(const Project& p, const juce::File& destFile, juce::String* error) const
    {
        if (destFile.getFullPathName().isEmpty())
        {
            if (error) *error = "工程保存路径为空";
            return false;
        }
        destFile.getParentDirectory().createDirectory();
        const auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                .getChildFile("sl_aistudio_pack_" + juce::Uuid().toString());
        tmpDir.createDirectory();
        const auto jsonFile = tmpDir.getChildFile("project.json");
        const auto manifestFile = tmpDir.getChildFile("manifest.json");
        bool ok = jsonFile.replaceWithText(serializeProject(p));
        if (ok)
        {
            auto* mo = new juce::DynamicObject();
            mo->setProperty("format", "aistudio");
            mo->setProperty("formatVersion", 1);
            mo->setProperty("app", kAppName);
            mo->setProperty("appVersion", kAppVersion);
            mo->setProperty("name", p.name);
            mo->setProperty("projectId", p.id);
            mo->setProperty("exportedAt", juce::Time::getCurrentTime().toISO8601(true));
            manifestFile.replaceWithText(juce::JSON::toString(juce::var(mo), true));

            juce::ZipFile::Builder builder;
            builder.addFile(jsonFile, 6, "project.json");
            builder.addFile(manifestFile, 6, "manifest.json");
            int packedAssets = 0;
            for (auto& kv : p.assets)
            {
                auto assetFile = getAssetFile(kv.first);
                if (!assetFile.existsAsFile()) continue;
                builder.addFile(assetFile, 0, "assets/" + assetFile.getFileName());
                packedAssets++;
            }
            const auto partial = destFile.getSiblingFile(destFile.getFileName() + ".tmp");
            partial.deleteFile();
            bool wrote = false;
            {
                juce::FileOutputStream out(partial);
                if (out.openedOk())
                {
                    wrote = builder.writeToStream(out, nullptr);
                    out.flush();
                }
            }
            if (!wrote)
            {
                partial.deleteFile();
                ok = false;
                if (error) *error = "无法写入 .aistudio 工程包：" + destFile.getFullPathName();
            }
            else
            {
                if (destFile.existsAsFile()) destFile.deleteFile();
                if (!partial.moveFileTo(destFile))
                {
                    partial.deleteFile();
                    ok = false;
                    if (error) *error = "无法写入目标位置：" + destFile.getFullPathName();
                }
                else
                {
                    rememberRecentProject(destFile);
                    juce::ignoreUnused(packedAssets);
                }
            }
        }
        else if (error) *error = "序列化工程失败";
        tmpDir.deleteRecursively();
        return ok;
    }

    void ProjectStore::rememberRecentProject(const juce::File& file) const
    {
        if (!file.existsAsFile()) return;
        juce::StringArray paths;
        const auto store = data.getChildFile("recent_projects.txt");
        if (store.existsAsFile())
            paths.addLines(store.loadFileAsString());
        paths.removeEmptyStrings();
        paths.removeString(file.getFullPathName());
        paths.insert(0, file.getFullPathName());
        while (paths.size() > 12) paths.remove(paths.size() - 1);
        store.replaceWithText(paths.joinIntoString("\n"));
    }

    std::vector<juce::File> ProjectStore::listRecentProjects() const
    {
        std::vector<juce::File> out;
        const auto store = data.getChildFile("recent_projects.txt");
        if (!store.existsAsFile()) return out;
        juce::StringArray paths;
        paths.addLines(store.loadFileAsString());
        for (auto& s : paths)
        {
            if (s.isEmpty()) continue;
            juce::File f(s);
            if (f.existsAsFile() && f.hasFileExtension("aistudio")) out.push_back(f);
            if (out.size() >= 10) break;
        }
        return out;
    }

    static bool writeWavFile(const juce::File& file, const juce::AudioBuffer<float>& buffer, int sampleRate, int bits = 24)
    {
        file.deleteFile();
        auto out = std::make_unique<juce::FileOutputStream>(file);
        if (out->failedToOpen()) return false;
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.get(), (double)sampleRate,
            (unsigned int)juce::jmax(1, buffer.getNumChannels()), bits, {}, 0));
        if (writer == nullptr) return false;
        out.release();
        return writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
    }

    juce::String ProjectStore::storeAudioBufferAsAsset(const juce::AudioBuffer<float>& buffer, int sampleRate,
                                                       const juce::String& name, const juce::String& kind,
                                                       const juce::String& role, Asset& outAsset) const
    {
        auto id = newId("a");
        auto file = assetsDir().getChildFile(id + ".wav");
        if (!writeWavFile(file, buffer, sampleRate, 24)) return {};
        outAsset.id = id;
        outAsset.name = name;
        outAsset.kind = kind;
        outAsset.role = role;
        outAsset.sampleRate = sampleRate;
        outAsset.channels = buffer.getNumChannels();
        outAsset.durationSec = buffer.getNumSamples() / (double)sampleRate;
        return id;
    }

    bool ProjectStore::importAudioFile(const juce::File& sourceFile, Asset& outAsset, juce::AudioFormatManager& formats) const
    {
        if (!sourceFile.existsAsFile()) return false;
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(sourceFile));
        if (reader == nullptr) return false;
        const int sr = (int)reader->sampleRate;
        const int ch = juce::jmax(1, juce::jmin(2, (int)reader->numChannels));
        const auto len = (int)reader->lengthInSamples;
        if (len <= 0) return false;
        juce::AudioBuffer<float> buf(ch, len);
        reader->read(&buf, 0, len, 0, true, true);
        auto id = newId("a");
        auto dest = assetsDir().getChildFile(id + ".wav");
        if (!writeWavFile(dest, buf, sr, 24)) return false;
        outAsset.id = id;
        outAsset.name = sourceFile.getFileNameWithoutExtension();
        outAsset.kind = "import";
        outAsset.role = "import";
        outAsset.sampleRate = sr;
        outAsset.channels = ch;
        outAsset.durationSec = len / (double)sr;
        return true;
    }
}