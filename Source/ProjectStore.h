#pragma once
#include "AppModel.h"

namespace sl
{
    class ProjectStore
    {
    public:
        ProjectStore();

        juce::File dataDir() const { return data; }
        juce::File projectsDir() const { return data.getChildFile("projects"); }
        juce::File assetsDir() const { return data.getChildFile("assets"); }
        juce::File exportsDir() const { return data.getChildFile("exports"); }
        juce::File getAssetFile(const juce::String& assetId) const;
        juce::File modelsDir() const;

        juce::File projectFile(const juce::String& projectId) const;
        std::vector<juce::File> listProjectFiles() const;
        // 读取 .aistudio（单文件工程 ZIP）及旧版 .json
        Project loadProject(const juce::File& file) const;
        // 旧版内部工程保存
        bool saveProject(const Project& p, juce::String* error = nullptr) const;
        // 保存为独立的 .aistudio 通用工程文件（JSON + 所有音频素材打包）
        bool saveProjectFile(const Project& p, const juce::File& destFile, juce::String* error = nullptr) const;
        juce::String serializeProject(const Project& p) const;
        void rememberRecentProject(const juce::File& file) const;
        std::vector<juce::File> listRecentProjects() const;
        bool importAudioFile(const juce::File& sourceFile, Asset& outAsset, juce::AudioFormatManager& formats) const;
        juce::String storeAudioBufferAsAsset(const juce::AudioBuffer<float>& buffer, int sampleRate,
                                             const juce::String& name, const juce::String& kind,
                                             const juce::String& role, Asset& outAsset) const;

    private:
        juce::File data;
        void migrateLegacyIfNeeded();
    };
}