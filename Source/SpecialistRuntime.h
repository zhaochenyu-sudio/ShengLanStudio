#pragma once
#include <JuceHeader.h>

namespace sl
{
    // 内置专项模型（约 1.5B Q4，随安装包分发）的本地推理运行时。
    // 启动随包 llama-server.exe，通过 localhost HTTP 提供无外网依赖的规划任务。
    class SpecialistRuntime
    {
    public:
        SpecialistRuntime();
        ~SpecialistRuntime();

        // 模型与推理器是否随包存在
        bool isAvailable() const;

        // 返回模型目录（.../models/specialist）
        static juce::File modelDir();

        // 确保本地 llama-server 已就绪（阻塞调用，请在后台线程使用）
        bool ensureServerStarted(juce::String& error);

        // 发送一条规划请求：task 为 remix_arrangement / live_mix；inputJson 为用户输入 JSON。
        // 成功时 outText 为模型生成的 JSON 字符串。
        bool requestPlan(const juce::String& task, const juce::String& inputJson,
                         juce::String& outText, juce::String& error);

        void shutdown();

    private:
        bool serverHealthy() const;
        void killOwnedServer();

        juce::ChildProcess serverProcess;
        bool launchedByUs = false;
        static constexpr int kPort = 18431;
    };
}