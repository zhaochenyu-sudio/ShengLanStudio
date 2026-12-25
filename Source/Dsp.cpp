#include "Dsp.h"

namespace sl
{
    std::vector<juce::String> FxDefaults::builtinTypes()
    {
        return { "eq", "comp", "gate", "filter", "saturator", "delay", "reverb", "chorus", "limiter" };
    }

    juce::String FxDefaults::displayName(const juce::String& type)
    {
        static const std::map<juce::String, juce::String> names = {
            { "eq", "三段均衡 EQ" }, { "comp", "压缩器 Comp" }, { "gate", "噪声门 Gate" },
            { "filter", "滤波器 Filter" }, { "saturator", "饱和染色 Sat" }, { "delay", "延迟 Delay" },
            { "reverb", "混响 Reverb" }, { "chorus", "合唱 Chorus" }, { "limiter", "限幅器 Limiter" },
            { "vst3", "VST3 效果器" }, { "vst3i", "VST3 音色插件" }
        };
        auto it = names.find(type.toLowerCase());
        return it != names.end() ? it->second : type;
    }

    std::map<juce::String, double> FxDefaults::forType(const juce::String& typeIn)
    {
        const auto type = typeIn.toLowerCase();
        if (type == "eq")     return { { "p0", 0 }, { "p1", 0 }, { "p2", 0 }, { "p3", 1200 } };
        if (type == "comp")   return { { "p0", -18 }, { "p1", 4 }, { "p2", 8 }, { "p3", 120 }, { "p4", 0 } };
        if (type == "gate")   return { { "p0", -48 }, { "p1", 50 }, { "p2", 2 }, { "p3", 120 } };
        if (type == "filter") return { { "p0", 1200 }, { "p1", 0.7 }, { "p2", 0 } };
        if (type == "saturator") return { { "p0", 2.0 }, { "p1", 1.0 }, { "p2", 0.0 } };
        if (type == "delay")  return { { "p0", 320 }, { "p1", 0.35 }, { "p2", 0.25 }, { "p3", 6000 } };
        if (type == "reverb") return { { "p0", 0.65 }, { "p1", 0.45 }, { "p2", 0.25 }, { "p3", 1.0 } };
        if (type == "chorus") return { { "p0", 0.6 }, { "p1", 6.0 }, { "p2", 0.3 } };
        if (type == "limiter") return { { "p0", -2.0 }, { "p1", 80 }, { "p2", 0.0 } };
        return {};
    }

    juce::StringArray FxDefaults::paramNames(const juce::String& typeIn)
    {
        const auto type = typeIn.toLowerCase();
        if (type == "eq")        return { "低频 dB", "中频 dB", "高频 dB", "中频 Hz" };
        if (type == "comp")      return { "阈值 dB", "压缩比", "启动 ms", "释放 ms", "补偿 dB" };
        if (type == "gate")      return { "阈值 dB", "衰减 dB", "启动 ms", "释放 ms" };
        if (type == "filter")    return { "截止 Hz", "共振 Q", "模式 0低通/1高通/2带通" };
        if (type == "saturator") return { "驱动", "混合", "输出 dB" };
        if (type == "delay")     return { "时间 ms", "反馈", "混合", "音色 Hz" };
        if (type == "reverb")    return { "空间", "阻尼", "湿度", "宽度" };
        if (type == "chorus")    return { "速率 Hz", "深度 ms", "混合" };
        if (type == "limiter")   return { "上限 dB", "释放 ms", "提升 dB" };
        return {};
    }

    juce::Array<double> FxDefaults::paramRanges(const juce::String& typeIn)
    {
        const auto type = typeIn.toLowerCase();
        if (type == "eq")        return { -18,18, -18,18, -18,18, 200,8000 };
        if (type == "comp")      return { -60,0, 1,20, 0.5,100, 10,1000, 0,24 };
        if (type == "gate")      return { -80,0, 0,80, 0.5,50, 10,1000 };
        if (type == "filter")    return { 20,20000, 0.2,12, 0,2 };
        if (type == "saturator") return { 1,12, 0,1, -12,12 };
        if (type == "delay")     return { 10,2000, 0,0.95, 0,1, 200,12000 };
        if (type == "reverb")    return { 0,1, 0,1, 0,1, 0,1 };
        if (type == "chorus")    return { 0.05,5, 0.5,15, 0,1 };
        if (type == "limiter")   return { -12,0, 10,500, -12,12 };
        return {};
    }

    void BuiltinFx::Biquad::setPeaking(double srate, double freq, double q, double gainDb)
    {
        const double A = std::pow(10.0, gainDb / 40.0);
        const double w0 = 2.0 * juce::MathConstants<double>::pi * juce::jlimit(10.0, srate * 0.45, freq) / srate;
        const double alpha = std::sin(w0) / (2.0 * juce::jmax(0.05, q));
        const double c = std::cos(w0);
        const double a0 = 1 + alpha / A;
        b0 = (float)((1 + alpha * A) / a0);
        b1 = (float)((-2 * c) / a0);
        b2 = (float)((1 - alpha * A) / a0);
        a1 = (float)((-2 * c) / a0);
        a2 = (float)((1 - alpha / A) / a0);
    }

    void BuiltinFx::Biquad::setLowShelf(double srate, double freq, double gainDb)
    {
        const double A = std::pow(10.0, gainDb / 40.0);
        const double w0 = 2.0 * juce::MathConstants<double>::pi * juce::jlimit(10.0, srate * 0.45, freq) / srate;
        const double c = std::cos(w0), s = std::sin(w0);
        const double alpha = s / 2.0 * std::sqrt(2.0);
        const double twoSqrtAalpha = 2.0 * std::sqrt(A) * alpha;
        const double a0 = (A + 1) + (A - 1) * c + twoSqrtAalpha;
        b0 = (float)(A * ((A + 1) - (A - 1) * c + twoSqrtAalpha) / a0);
        b1 = (float)(2 * A * ((A - 1) - (A + 1) * c) / a0);
        b2 = (float)(A * ((A + 1) - (A - 1) * c - twoSqrtAalpha) / a0);
        a1 = (float)(-2 * ((A - 1) + (A + 1) * c) / a0);
        a2 = (float)(((A + 1) + (A - 1) * c - twoSqrtAalpha) / a0);
    }

    void BuiltinFx::Biquad::setHighShelf(double srate, double freq, double gainDb)
    {
        const double A = std::pow(10.0, gainDb / 40.0);
        const double w0 = 2.0 * juce::MathConstants<double>::pi * juce::jlimit(10.0, srate * 0.45, freq) / srate;
        const double c = std::cos(w0), s = std::sin(w0);
        const double alpha = s / 2.0 * std::sqrt(2.0);
        const double twoSqrtAalpha = 2.0 * std::sqrt(A) * alpha;
        const double a0 = (A + 1) - (A - 1) * c + twoSqrtAalpha;
        b0 = (float)(A * ((A + 1) + (A - 1) * c + twoSqrtAalpha) / a0);
        b1 = (float)(-2 * A * ((A - 1) + (A + 1) * c) / a0);
        b2 = (float)(A * ((A + 1) + (A - 1) * c - twoSqrtAalpha) / a0);
        a1 = (float)(2 * ((A - 1) - (A + 1) * c) / a0);
        a2 = (float)(((A + 1) - (A - 1) * c - twoSqrtAalpha) / a0);
    }

    void BuiltinFx::Biquad::setLowPass(double srate, double freq, double q)
    {
        const double w0 = 2.0 * juce::MathConstants<double>::pi * juce::jlimit(10.0, srate * 0.45, freq) / srate;
        const double c = std::cos(w0), alpha = std::sin(w0) / (2.0 * juce::jmax(0.05, q));
        const double a0 = 1 + alpha;
        b0 = (float)((1 - c) / 2 / a0); b1 = (float)((1 - c) / a0); b2 = b0;
        a1 = (float)(-2 * c / a0); a2 = (float)((1 - alpha) / a0);
    }
    void BuiltinFx::Biquad::setHighPass(double srate, double freq, double q)
    {
        const double w0 = 2.0 * juce::MathConstants<double>::pi * juce::jlimit(10.0, srate * 0.45, freq) / srate;
        const double c = std::cos(w0), alpha = std::sin(w0) / (2.0 * juce::jmax(0.05, q));
        const double a0 = 1 + alpha;
        b0 = (float)((1 + c) / 2 / a0); b1 = (float)(-(1 + c) / a0); b2 = b0;
        a1 = (float)(-2 * c / a0); a2 = (float)((1 - alpha) / a0);
    }
    void BuiltinFx::Biquad::setBandPass(double srate, double freq, double q)
    {
        const double w0 = 2.0 * juce::MathConstants<double>::pi * juce::jlimit(10.0, srate * 0.45, freq) / srate;
        const double c = std::cos(w0), alpha = std::sin(w0) / (2.0 * juce::jmax(0.05, q));
        const double a0 = 1 + alpha;
        b0 = (float)(alpha / a0); b1 = 0; b2 = (float)(-alpha / a0);
        a1 = (float)(-2 * c / a0); a2 = (float)((1 - alpha) / a0);
    }
    float BuiltinFx::Biquad::process(int ch, float x)
    {
        const float y = b0 * x + z1[ch];
        z1[ch] = b1 * x - a1 * y + z2[ch];
        z2[ch] = b2 * x - a2 * y;
        return y;
    }
    void BuiltinFx::Biquad::reset() { z1[0] = z1[1] = z2[0] = z2[1] = 0; }

    BuiltinFx::BuiltinFx(const juce::String& typeIn, double sampleRate, int maxBlock)
        : type(typeIn.toLowerCase()), sr(sampleRate), block(maxBlock)
    {
        auto def = FxDefaults::forType(type);
        for (int i = 0; i < 8; ++i)
        {
            auto it = def.find("p" + juce::String(i));
            p[(size_t)i].store(it != def.end() ? (float)it->second : 0.0f);
        }
        delayBuf.setSize(2, 131072);
        chorusBuf.setSize(2, 8192);
        reverb = std::make_unique<juce::Reverb>();
        updateFilters();
    }

    BuiltinFx::~BuiltinFx() = default;

    void BuiltinFx::setParams(const std::map<juce::String, double>& params)
    {
        for (int i = 0; i < 8; ++i)
        {
            auto it = params.find("p" + juce::String(i));
            if (it != params.end()) p[(size_t)i].store((float)it->second);
        }
    }
    void BuiltinFx::setParam(int index, double value)
    {
        if (index >= 0 && index < 8) p[(size_t)index].store((float)value);
    }

    void BuiltinFx::prepare(double sampleRate, int maxBlock)
    {
        sr = sampleRate; block = juce::jmax(1, maxBlock);
        reset();
        updateFilters();
    }

    void BuiltinFx::reset()
    {
        eqLow.reset(); eqMid.reset(); eqHigh.reset(); filt.reset();
        dynEnv = { 0, 0 }; compGain = 1.0f; gateGain = 0.0f;
        delayWrite = 0; delayLp[0] = delayLp[1] = 0;
        delayBuf.clear(); chorusBuf.clear(); chorusWrite = 0; chorusPhase = 0;
        satLp[0] = satLp[1] = 0; limEnv = 0;
        if (reverb) reverb->reset();
    }

    void BuiltinFx::updateFilters()
    {
        if (type == "eq")
        {
            eqLow.setLowShelf(sr, 140.0, param(0));
            eqMid.setPeaking(sr, juce::jlimit(200.0f, 8000.0f, param(3)), 1.0, param(1));
            eqHigh.setHighShelf(sr, 5200.0, param(2));
        }
        else if (type == "filter")
        {
            const float freq = juce::jlimit(20.0f, (float)sr * 0.45f, param(0));
            const float q = juce::jlimit(0.2f, 12.0f, param(1));
            const int mode = (int)param(2);
            if (mode == 0) filt.setLowPass(sr, freq, q);
            else if (mode == 1) filt.setHighPass(sr, freq, q);
            else filt.setBandPass(sr, freq, q);
        }
    }

    void BuiltinFx::process(juce::AudioBuffer<float>& b)
    {
        const int n = b.getNumSamples();
        if (n <= 0) return;
        if (type == "eq") { for (int i = 0; i < 8; ++i) if (std::abs(param(i) - lastP[(size_t)i]) > 1e-5f) { updateFilters(); break; } processEq(b, n); }
        else if (type == "comp") processComp(b, n);
        else if (type == "gate") processGate(b, n);
        else if (type == "filter") { for (int i = 0; i < 3; ++i) if (std::abs(param(i) - lastP[(size_t)i]) > 1e-5f) { updateFilters(); break; } processFilter(b, n); }
        else if (type == "saturator") processSaturator(b, n);
        else if (type == "delay") processDelay(b, n);
        else if (type == "reverb") processReverb(b, n);
        else if (type == "chorus") processChorus(b, n);
        else if (type == "limiter") processLimiter(b, n);
        for (int i = 0; i < 8; ++i) lastP[(size_t)i] = param(i);
    }

    void BuiltinFx::processEq(juce::AudioBuffer<float>& b, int n)
    {
        const int chs = juce::jmin(2, b.getNumChannels());
        for (int ch = 0; ch < chs; ++ch)
        {
            auto* d = b.getWritePointer(ch);
            for (int i = 0; i < n; ++i)
                d[i] = eqHigh.process(ch, eqMid.process(ch, eqLow.process(ch, d[i])));
        }
    }

    void BuiltinFx::processComp(juce::AudioBuffer<float>& b, int n)
    {
        const float threshold = param(0); // dB
        const float ratio = juce::jmax(1.0f, param(1));
        const float attack = juce::jmax(0.0001f, param(2) * 0.001f);
        const float release = juce::jmax(0.001f, param(3) * 0.001f);
        const float makeup = dbToGain(param(4));
        const float ak = std::exp(-1.0f / (attack * (float)sr));
        const float rk = std::exp(-1.0f / (release * (float)sr));
        const int chs = juce::jmin(2, b.getNumChannels());
        float env = dynEnv[0];
        float gainSm = compGain;
        for (int i = 0; i < n; ++i)
        {
            float x = 0.0f;
            for (int ch = 0; ch < chs; ++ch) x = juce::jmax(x, std::abs(b.getReadPointer(ch)[i]));
            env = x > env ? ak * env + (1 - ak) * x : rk * env + (1 - rk) * x;
            const float envDb = gainToDb(env);
            float targetGain = 1.0f;
            if (envDb > threshold)
                targetGain = std::pow(10.0f, (-(envDb - threshold) * (1.0f - 1.0f / ratio)) / 20.0f);
            gainSm += (targetGain - gainSm) * 0.02f;
            const float g = gainSm * makeup;
            for (int ch = 0; ch < chs; ++ch) b.getWritePointer(ch)[i] *= g;
        }
        dynEnv[0] = dynEnv[1] = env;
        compGain = gainSm;
    }

    void BuiltinFx::processGate(juce::AudioBuffer<float>& b, int n)
    {
        const float thresholdDb = param(0);
        const float rangeDb = juce::jmax(0.1f, param(1));
        const float attack = juce::jmax(0.0001f, param(2) * 0.001f);
        const float release = juce::jmax(0.001f, param(3) * 0.001f);
        const float minGain = dbToGain(-rangeDb);
        const float ak = std::exp(-1.0f / (attack * (float)sr));
        const float rk = std::exp(-1.0f / (release * (float)sr));
        const int chs = juce::jmin(2, b.getNumChannels());
        float env = dynEnv[0];
        float gainSm = gateGain;
        for (int i = 0; i < n; ++i)
        {
            float x = 0.0f;
            for (int ch = 0; ch < chs; ++ch) x = juce::jmax(x, std::abs(b.getReadPointer(ch)[i]));
            env = x > env ? ak * env + (1 - ak) * x : rk * env + (1 - rk) * x;
            const float target = gainToDb(env) >= thresholdDb ? 1.0f : 0.0f;
            gainSm += (target - gainSm) * 0.05f;
            const float g = minGain + (1.0f - minGain) * gainSm;
            for (int ch = 0; ch < chs; ++ch) b.getWritePointer(ch)[i] *= g;
        }
        dynEnv[0] = dynEnv[1] = env;
        gateGain = gainSm;
    }

    void BuiltinFx::processFilter(juce::AudioBuffer<float>& b, int n)
    {
        const int chs = juce::jmin(2, b.getNumChannels());
        for (int ch = 0; ch < chs; ++ch)
        {
            auto* d = b.getWritePointer(ch);
            for (int i = 0; i < n; ++i) d[i] = filt.process(ch, d[i]);
        }
    }

    void BuiltinFx::processSaturator(juce::AudioBuffer<float>& b, int n)
    {
        const float drive = juce::jmax(1.0f, param(0));
        const float mix = juce::jlimit(0.0f, 1.0f, param(1));
        const float out = dbToGain(param(2));
        const int chs = juce::jmin(2, b.getNumChannels());
        const float norm = std::tanh(drive);
        for (int ch = 0; ch < chs; ++ch)
        {
            auto* d = b.getWritePointer(ch);
            for (int i = 0; i < n; ++i)
            {
                const float x = d[i];
                // 轻微抗混叠低通
                satLp[ch] += 0.35f * ((x * drive) - satLp[ch]);
                const float wet = std::tanh(satLp[ch]) / juce::jmax(0.001f, norm);
                d[i] = (x * (1.0f - mix) + wet * mix) * out;
            }
        }
    }

    void BuiltinFx::processDelay(juce::AudioBuffer<float>& b, int n)
    {
        const int len = juce::jlimit(1, delayBuf.getNumSamples() - 1, (int)(param(0) * 0.001f * sr));
        const float fb = juce::jlimit(0.0f, 0.95f, param(1));
        const float mix = juce::jlimit(0.0f, 1.0f, param(2));
        const float lpc = juce::jlimit(0.01f, 0.99f, 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * param(3) / (float)sr));
        const int chs = juce::jmin(2, b.getNumChannels());
        const int bufN = delayBuf.getNumSamples();
        for (int ch = 0; ch < chs; ++ch)
        {
            auto* d = b.getWritePointer(ch);
            auto* dbuf = delayBuf.getWritePointer(ch);
            for (int i = 0; i < n; ++i)
            {
                const int rp = (delayWrite - len + bufN) % bufN;
                float wet = dbuf[rp];
                delayLp[ch] += lpc * (wet - delayLp[ch]);
                wet = delayLp[ch];
                dbuf[delayWrite] = d[i] + wet * fb;
                d[i] = d[i] * (1.0f - mix * 0.5f) + wet * mix;
                delayWrite = (delayWrite + 1) % bufN;
            }
        }
    }

    void BuiltinFx::processReverb(juce::AudioBuffer<float>& b, int n)
    {
        if (reverb == nullptr) return;
        juce::Reverb::Parameters rp;
        rp.roomSize = juce::jlimit(0.0f, 1.0f, param(0));
        rp.damping = juce::jlimit(0.0f, 1.0f, param(1));
        rp.wetLevel = juce::jlimit(0.0f, 1.0f, param(2));
        rp.dryLevel = 1.0f - rp.wetLevel * 0.35f;
        rp.width = juce::jlimit(0.0f, 1.0f, param(3));
        reverb->setParameters(rp);
        if (b.getNumChannels() >= 2)
            reverb->processStereo(b.getWritePointer(0), b.getWritePointer(1), n);
        else
            reverb->processMono(b.getWritePointer(0), n);
    }

    void BuiltinFx::processChorus(juce::AudioBuffer<float>& b, int n)
    {
        const float rate = juce::jlimit(0.05f, 5.0f, param(0));
        const float depthMs = juce::jlimit(0.5f, 15.0f, param(1));
        const float mix = juce::jlimit(0.0f, 1.0f, param(2));
        const int bufN = chorusBuf.getNumSamples();
        const int chs = juce::jmin(2, b.getNumChannels());
        const double phaseInc = 2.0 * juce::MathConstants<double>::pi * rate / sr;
        for (int i = 0; i < n; ++i)
        {
            chorusPhase += phaseInc;
            if (chorusPhase > juce::MathConstants<double>::twoPi) chorusPhase -= juce::MathConstants<double>::twoPi;
            for (int ch = 0; ch < chs; ++ch)
            {
                const double lfo = std::sin(chorusPhase + (ch == 0 ? 0.0 : 1.4));
                const int delaySamples = (int)((7.0 + depthMs * 0.5 * (lfo + 1.0)) * 0.001 * sr);
                chorusBuf.setSample(ch, chorusWrite, b.getSample(ch, i));
                const int rp = (chorusWrite - delaySamples + bufN) % bufN;
                const float wet = chorusBuf.getSample(ch, rp);
                b.setSample(ch, i, b.getSample(ch, i) * (1.0f - mix * 0.5f) + wet * mix);
            }
            chorusWrite = (chorusWrite + 1) % bufN;
        }
    }

    void BuiltinFx::processLimiter(juce::AudioBuffer<float>& b, int n)
    {
        const float ceilLin = dbToGain(param(0));
        const float rel = std::exp(-1.0f / (juce::jmax(1.0f, param(1)) * 0.001f * (float)sr));
        const float makeup = dbToGain(param(2));
        const int chs = juce::jmin(2, b.getNumChannels());
        float env = limEnv;
        for (int i = 0; i < n; ++i)
        {
            b.getWritePointer(0)[i] *= makeup;
            if (chs > 1) b.getWritePointer(1)[i] *= makeup;
            float peak = 0.0f;
            for (int ch = 0; ch < chs; ++ch) peak = juce::jmax(peak, std::abs(b.getReadPointer(ch)[i]));
            if (peak > env) env = peak;
            else env = rel * env + (1.0f - rel) * peak;
            const float gain = env > ceilLin && env > 1e-6f ? ceilLin / env : 1.0f;
            for (int ch = 0; ch < chs; ++ch) b.getWritePointer(ch)[i] *= gain;
        }
        limEnv = env;
    }
}