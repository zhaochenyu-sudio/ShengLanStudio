#include "VstHost.h"
#include <juce_audio_processors/format/juce_AudioPluginFormatManagerHelpers.h>
#include <thread>

namespace sl
{
    struct VstHost::EditorWindow : public juce::DocumentWindow
    {
        VstHost* owner = nullptr;
        juce::AudioPluginInstance* plugin = nullptr;
        EditorWindow(VstHost* o, juce::AudioPluginInstance* p, const juce::String& title, juce::AudioProcessorEditor* editor)
            : DocumentWindow(title, juce::Colour(0xff141518), DocumentWindow::closeButton | DocumentWindow::minimiseButton | DocumentWindow::maximiseButton),
              owner(o), plugin(p)
        {
            setUsingNativeTitleBar(true);
            const int ew = editor != nullptr ? editor->getWidth() : 640;
            const int eh = editor != nullptr ? editor->getHeight() : 420;
            setContentOwned(editor, true);
            setResizable(true, true);
            setResizeLimits(320, 180, 3000, 2000);
            centreWithSize(juce::jmax(640, ew), juce::jmax(420, eh));
            setAlwaysOnTop(false);
            setVisible(true);
        }
        ~EditorWindow() override
        {
            if (owner)
                owner->editorWindows.erase(std::remove(owner->editorWindows.begin(), owner->editorWindows.end(), this), owner->editorWindows.end());
        }
        void closeButtonPressed() override
        {
            setVisible(false);
            juce::MessageManager::callAsync([self = juce::Component::SafePointer<EditorWindow>(this)] { delete self.getComponent(); });
        }
    };

    VstHost::VstHost()
    {
        juce::addDefaultFormatsToManager(formatManager);
        loadCache();
    }

    VstHost::~VstHost()
    {
        cancelRequested.store(true);
        for (auto* w : editorWindows) { if (w) { w->setVisible(false); delete w; } }
        editorWindows.clear();
    }

    juce::File VstHost::cacheFile() const
    {
        auto dir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("ShengLanStudio");
        dir.createDirectory();
        return dir.getChildFile("plugin_cache.xml");
    }

    void VstHost::loadCache()
    {
        auto f = cacheFile();
        if (!f.existsAsFile()) return;
        if (auto xml = juce::XmlDocument::parse(f))
        {
            knownList.recreateFromXml(*xml);
        }
    }

    void VstHost::saveCache()
    {
        if (auto xml = knownList.createXml())
            xml->writeTo(cacheFile());
    }

    std::vector<juce::PluginDescription> VstHost::getPlugins(bool instrumentsOnly) const
    {
        std::vector<juce::PluginDescription> out;
        for (int i = 0; i < knownList.getNumTypes(); ++i)
        {
            auto* d = knownList.getType(i);
            if (d == nullptr) continue;
            if (instrumentsOnly && !d->isInstrument && !d->category.toLowerCase().contains("inst")) continue;
            out.push_back(*d);
        }
        std::sort(out.begin(), out.end(), [](const juce::PluginDescription& a, const juce::PluginDescription& b) {
            return a.name.compareNatural(b.name) < 0;
        });
        return out;
    }

    void VstHost::scanAsync(std::function<void(int, int, const juce::String&)> progress, std::function<void()> done)
    {
        if (scanning.exchange(true)) return;
        cancelRequested.store(false);
        juce::AudioPluginFormat* vst3 = nullptr;
        for (int i = 0; i < formatManager.getNumFormats(); ++i)
            if (formatManager.getFormat(i)->getName().containsIgnoreCase("VST3"))
                vst3 = formatManager.getFormat(i);
        if (vst3 == nullptr) { scanning.store(false); if (done) done(); return; }

        std::thread([this, progress, done]() {
            juce::Array<juce::File> roots = {
                juce::File("C:\\Program Files\\Common Files\\VST3"),
                juce::File("C:\\Program Files (x86)\\Common Files\\VST3"),
                juce::File("C:\\Program Files\\VSTPlugins"),
                juce::File("C:\\Program Files\\Steinberg\\VSTPlugins"),
                juce::File("C:\\Program Files\\Common Files\\Steinberg\\VST3")
            };
            juce::Array<juce::File> files;
            for (auto& root : roots)
            {
                if (!root.isDirectory()) continue;
                auto a = root.findChildFiles(juce::File::findFiles, true, "*.vst3");
                auto b = root.findChildFiles(juce::File::findDirectories, true, "*.vst3");
                files.addArray(a);
                files.addArray(b);
            }
            // 去重
            juce::StringArray seen;
            juce::Array<juce::File> unique;
            for (auto& f : files)
            {
                const auto p = f.getFullPathName().toLowerCase();
                if (!seen.contains(p)) { seen.add(p); unique.add(f); }
            }
            // 按文件名排序，扫描进度更直观
            std::sort(unique.begin(), unique.end(), [](const juce::File& a, const juce::File& b) {
                return a.getFileName().compareNatural(b.getFileName()) < 0;
            });
            const int total = juce::jmax(1, unique.size());
            int count = 0;
            auto found = std::make_shared<juce::OwnedArray<juce::PluginDescription>>();
            const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
            const auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory);
            for (int i = 0; i < unique.size(); ++i)
            {
                if (cancelRequested.load()) break;
                const auto path = unique[i].getFullPathName();
                if (progress)
                    juce::MessageManager::callAsync([progress, i, total, path] { progress(i, total, path); });
                auto tmp = tmpDir.getChildFile("sl_vst3scan_" + juce::Uuid().toString() + ".xml");
                tmp.deleteFile();
                juce::ChildProcess child;
                juce::StringArray cmd;
                cmd.add(exe.getFullPathName());
                cmd.add("--scan-vst3");
                cmd.add(path);
                cmd.add(tmp.getFullPathName());
                const bool started = child.start(cmd, 0);
                if (started)
                {
                    if (!child.waitForProcessToFinish(15000))
                        child.kill();
                }
                if (tmp.existsAsFile())
                {
                    if (auto xml = juce::XmlDocument::parse(tmp))
                    {
                        juce::KnownPluginList sub;
                        sub.recreateFromXml(*xml);
                        auto types = sub.getTypes();
                        for (auto& d : types)
                            found->add(new juce::PluginDescription(d));
                    }
                    tmp.deleteFile();
                }
                ++count;
            }
            juce::MessageManager::callAsync([this, found, progress, done, count]() mutable {
                for (auto* d : *found) knownList.addType(*d);
                saveCache();
                scanning.store(false);
                if (progress) progress(count, juce::jmax(1, count), "扫描完成");
                if (done) done();
            });
        }).detach();
    }

    std::unique_ptr<juce::AudioPluginInstance> VstHost::createInstance(const juce::PluginDescription& desc, double sampleRate, int blockSize, juce::String& error)
    {
        juce::String err;
        auto inst = formatManager.createPluginInstance(desc, sampleRate, blockSize, err);
        if (inst == nullptr) error = err.isNotEmpty() ? err : "无法加载插件";
        return inst;
    }

    std::unique_ptr<juce::AudioPluginInstance> VstHost::createInstance(const juce::String& uniqueId, double sampleRate, int blockSize, juce::String& error)
    {
        for (int i = 0; i < knownList.getNumTypes(); ++i)
        {
            auto* d = knownList.getType(i);
            if (d == nullptr) continue;
            if (d->createIdentifierString() == uniqueId || d->fileOrIdentifier == uniqueId || d->name == uniqueId)
                return createInstance(*d, sampleRate, blockSize, error);
        }
        // 也许工程里保存的是路径
        if (juce::File(uniqueId).exists())
        {
            for (int i = 0; i < formatManager.getNumFormats(); ++i)
            {
                auto* format = formatManager.getFormat(i);
                juce::OwnedArray<juce::PluginDescription> results;
                format->findAllTypesForFile(results, uniqueId);
                if (results.size() > 0)
                    return createInstance(*results[0], sampleRate, blockSize, error);
            }
        }
        error = "未找到插件：" + uniqueId;
        return nullptr;
    }

    bool VstHost::isKnownBadPlugin(const juce::String& uniqueId) const
    {
        const juce::ScopedLock sl(probeLock);
        auto it = probeResults.find(uniqueId);
        return it != probeResults.end() && !it->second;
    }

    bool VstHost::probePluginSafe(const juce::String& uniqueId, int timeoutMs)
    {
        if (uniqueId.isEmpty()) return false;
        {
            const juce::ScopedLock sl(probeLock);
            auto it = probeResults.find(uniqueId);
            if (it != probeResults.end()) return it->second;
        }

        const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
        const auto outFile = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                 .getChildFile("sl_probe_" + juce::Uuid().toString().substring(0, 8) + ".txt");
        outFile.deleteFile();
        const juce::String cmd = "\"" + exe.getFullPathName() + "\" --probe-plugin \"" + uniqueId.replace("\"", "")
                                 + "\" \"" + outFile.getFullPathName() + "\"";
        bool ok = false;
        {
            juce::ChildProcess cp;
            if (cp.start(cmd))
            {
                const bool finished = cp.waitForProcessToFinish(timeoutMs);
                if (finished)
                {
                    const auto text = outFile.existsAsFile() ? outFile.loadFileAsString() : juce::String();
                    ok = (cp.getExitCode() == 0 && text.contains("PROBE_OK"));
                }
                else
                {
                    cp.kill();
                }
            }
        }
        outFile.deleteFile();
        {
            const juce::ScopedLock sl(probeLock);
            probeResults[uniqueId] = ok;
        }
        return ok;
    }

    void VstHost::openEditor(juce::AudioPluginInstance* plugin, juce::String title)
    {
        if (plugin == nullptr) return;
        for (auto* w : editorWindows)
            if (w && w->plugin == plugin) { w->setVisible(true); w->toFront(true); return; }
        if (auto* ed = plugin->createEditorIfNeeded())
            openEditorWith(plugin, ed, title);
    }

    void VstHost::openEditorWith(juce::AudioPluginInstance* plugin, juce::AudioProcessorEditor* existingEditor, juce::String title)
    {
        if (plugin == nullptr) return;
        for (auto* w : editorWindows)
            if (w && w->plugin == plugin) { w->setVisible(true); w->toFront(true); return; }
        if (existingEditor == nullptr) return;
        existingEditor->setVisible(true);
        auto* w = new EditorWindow(this, plugin, title.isNotEmpty() ? title : plugin->getName(), existingEditor);
        editorWindows.push_back(w);
    }

    bool VstHost::isEditorOpenExternally(juce::AudioPluginInstance* plugin) const
    {
        for (auto* w : editorWindows) if (w && w->plugin == plugin) return true;
        return false;
    }

    void VstHost::closeEditorsFor(juce::AudioPluginInstance* plugin)
    {
        std::vector<EditorWindow*> copy = editorWindows;
        for (auto* w : copy)
        {
            if (w && w->plugin == plugin)
            {
                w->setVisible(false);
                delete w;
            }
        }
    }

    void VstHost::closeAllEditors()
    {
        std::vector<EditorWindow*> copy = editorWindows;
        for (auto* w : copy)
        {
            if (w) { w->setVisible(false); delete w; }
        }
        editorWindows.clear();
    }
}