#pragma once
#include "AppModel.h"
#include <functional>
#include <memory>

namespace sl
{
    class VstHost
    {
    public:
        VstHost();
        ~VstHost();

        void scanAsync(std::function<void(int, int, const juce::String&)> progress, std::function<void()> done);
        bool isScanning() const { return scanning.load(); }
        void cancelScan() { cancelRequested.store(true); }

        const juce::KnownPluginList& list() const { return knownList; }
        juce::AudioPluginFormatManager& formats() { return formatManager; }
        int getNumPlugins() const { return knownList.getNumTypes(); }
        juce::PluginDescription getPlugin(int index) const { return *knownList.getType(index); }
        std::vector<juce::PluginDescription> getPlugins(bool instrumentsOnly) const;

        std::unique_ptr<juce::AudioPluginInstance> createInstance(const juce::String& uniqueId, double sampleRate, int blockSize, juce::String& error);
        std::unique_ptr<juce::AudioPluginInstance> createInstance(const juce::PluginDescription& desc, double sampleRate, int blockSize, juce::String& error);

        // 独立子进程预检：在插件真正接入音频线程前先做一次 8 块处理测试。
        // 若第三方插件（或其保护壳）在 processBlock 内死循环/卡死，子进程会被超时结束，
        // 主程序据此跳过该插件，避免整个音频引擎被拖死。
        bool probePluginSafe(const juce::String& uniqueId, int timeoutMs = 4500);
        bool isKnownBadPlugin(const juce::String& uniqueId) const;

        void openEditor(juce::AudioPluginInstance* plugin, juce::String title);
        // 将已经创建好的插件编辑器交给独立窗口托管（用于底部设备链在“小界面/大窗口”间切换）
        void openEditorWith(juce::AudioPluginInstance* plugin, juce::AudioProcessorEditor* existingEditor, juce::String title);
        bool isEditorOpenExternally(juce::AudioPluginInstance* plugin) const;
        void closeEditorsFor(juce::AudioPluginInstance* plugin);
        void closeAllEditors();

        juce::File cacheFile() const;

    private:
        juce::AudioPluginFormatManager formatManager;
        juce::KnownPluginList knownList;
        std::atomic<bool> scanning { false };
        std::atomic<bool> cancelRequested { false };
        juce::CriticalSection probeLock;
        std::map<juce::String, bool> probeResults;
        struct EditorWindow;
        std::vector<EditorWindow*> editorWindows;
        void loadCache();
        void saveCache();
    };
}