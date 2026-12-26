#include "SpecialistRuntime.h"
#include <thread>

namespace sl
{
    SpecialistRuntime::SpecialistRuntime() = default;

    SpecialistRuntime::~SpecialistRuntime() { shutdown(); }

    juce::File SpecialistRuntime::modelDir()
    {
        return juce::File::getSpecialLocation(juce::File::currentExecutableFile)
            .getParentDirectory()
            .getChildFile("models")
            .getChildFile("specialist");
    }

    bool SpecialistRuntime::isAvailable() const
    {
        const auto d = modelDir();
        return d.getChildFile("llama").getChildFile("llama-server.exe").existsAsFile()
            && d.getChildFile("shenglan-specialist-1.5b-q5_k_m.gguf").existsAsFile();
    }

    bool SpecialistRuntime::serverHealthy() const
    {
        try
        {
            int status = 0;
            const juce::URL url("http://127.0.0.1:" + juce::String(kPort) + "/health");
            auto stream = url.createInputStream(
                juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                    .withConnectionTimeoutMs(1200)
                    .withStatusCode(&status));
            if (stream == nullptr) return false;
            const auto text = stream->readEntireStreamAsString();
            return status == 200 || text.contains("\"ok\"");
        }
        catch (...) { return false; }
    }

    bool SpecialistRuntime::ensureServerStarted(juce::String& error)
    {
        if (serverHealthy()) return true;
        if (!isAvailable())
        {
            error = "未找到内置专项模型：" + modelDir().getFullPathName();
            return false;
        }

        const auto dir = modelDir();
        const auto exe = dir.getChildFile("llama").getChildFile("llama-server.exe");
        const auto model = dir.getChildFile("shenglan-specialist-1.5b-q5_k_m.gguf");
        juce::StringArray args;
        args.add(exe.getFullPathName());
        args.add("-m"); args.add(model.getFullPathName());
        args.add("--host"); args.add("127.0.0.1");
        args.add("--port"); args.add(juce::String(kPort));
        args.add("-c"); args.add("8192");
        args.add("-np"); args.add("1");
        args.add("-t"); args.add("4");
        if (!serverProcess.start(args))
        {
            error = "无法启动内置推理进程（llama-server.exe）";
            return false;
        }
        launchedByUs = true;

        // 冷启动一般 2-6 秒（纯 CPU）
        for (int i = 0; i < 200; ++i)
        {
            if (serverHealthy()) return true;
            if (!serverProcess.isRunning())
            {
                error = "内置推理进程提前退出";
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
        error = "内置推理进程启动超时";
        return false;
    }

    bool SpecialistRuntime::requestPlan(const juce::String& task, const juce::String& inputJson,
                                        juce::String& outText, juce::String& error)
    {
        if (!ensureServerStarted(error)) return false;

        juce::String systemPrompt;
        const auto promptFile = modelDir().getChildFile("system_prompt.txt");
        if (promptFile.existsAsFile()) systemPrompt = promptFile.loadFileAsString();
        if (systemPrompt.isEmpty())
            systemPrompt = "你是声澜 Studio 的演出与混音规划专家。只输出一个合法 JSON 对象，不要输出解释或 Markdown 代码块。";

        auto* root = new juce::DynamicObject();
        root->setProperty("model", "shenglan-specialist-1.5b");
        root->setProperty("max_tokens", 1400);
        root->setProperty("temperature", 0.1);
        root->setProperty("top_p", 0.9);
        root->setProperty("stream", false);
        juce::Array<juce::var> msgs;
        auto* m1 = new juce::DynamicObject();
        m1->setProperty("role", "system");
        m1->setProperty("content", systemPrompt);
        msgs.add(juce::var(m1));
        auto* m2 = new juce::DynamicObject();
        m2->setProperty("role", "user");
        juce::String userContent = inputJson;
        if (task.isNotEmpty() && !userContent.contains("\"task\""))
        {
            juce::String inner = userContent.trim();
            if (inner.startsWithChar('{')) inner = inner.substring(1);
            userContent = "{\"task\":\"" + task + "\"," + inner;
        }
        m2->setProperty("content", userContent);
        msgs.add(juce::var(m2));
        root->setProperty("messages", msgs);
        const auto body = juce::JSON::toString(juce::var(root), true);

        try
        {
            int status = 0;
            auto url = juce::URL("http://127.0.0.1:" + juce::String(kPort) + "/v1/chat/completions");
            url = url.withPOSTData(body);
            auto stream = url.createInputStream(
                juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inPostData)
                    .withConnectionTimeoutMs(240000)
                    .withStatusCode(&status)
                    .withExtraHeaders("Content-Type: application/json\r\n"));
            if (stream == nullptr)
            {
                error = "专项模型请求失败（无响应）";
                return false;
            }
            const auto resp = stream->readEntireStreamAsString();
            if (status != 200)
            {
                error = "专项模型返回 HTTP " + juce::String(status) + "：" + resp.substring(0, 200);
                return false;
            }
            auto parsed = juce::JSON::parse(resp);
            auto content = parsed.getProperty("choices", juce::var())
                                 .getArray()->getReference(0)
                                 .getProperty("message", juce::var())
                                 .getProperty("content", juce::var()).toString();
            content = content.trim();
            if (content.startsWith("```"))
            {
                const int nl = content.indexOfChar('\n');
                if (nl >= 0) content = content.substring(nl + 1);
                if (content.endsWith("```")) content = content.dropLastCharacters(3);
                content = content.trim();
            }
            if (content.isEmpty())
            {
                error = "专项模型返回为空";
                return false;
            }
            outText = content;
            return true;
        }
        catch (const std::exception& e)
        {
            error = juce::String("专项模型请求异常：") + e.what();
            return false;
        }
        catch (...)
        {
            error = "专项模型请求异常";
            return false;
        }
    }

    void SpecialistRuntime::killOwnedServer()
    {
        if (launchedByUs && serverProcess.isRunning())
        {
            serverProcess.kill();
            serverProcess.waitForProcessToFinish(2000);
        }
        launchedByUs = false;
    }

    void SpecialistRuntime::shutdown()
    {
        killOwnedServer();
    }
}