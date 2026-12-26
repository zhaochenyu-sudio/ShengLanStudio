#include "DjRemix.h"
#include "SpecialistRuntime.h"
#include <array>
#include <cmath>
#include <algorithm>
#include <limits>

namespace sl
{
namespace
{
    constexpr double kRemixSr = 44100.0;
    constexpr double kPi = 3.14159265358979323846;

    // =====================================================================
    //  基础 DSP 小工具
    // =====================================================================
    struct RBJ
    {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
        float z1[2] { 0.0f, 0.0f }, z2[2] { 0.0f, 0.0f };

        void reset() { z1[0] = z1[1] = z2[0] = z2[1] = 0.0f; }

        void setLowPass(double sr, double f, double q = 0.7071)
        {
            f = juce::jlimit(20.0, sr * 0.45, f);
            const double w0 = 2.0 * kPi * f / sr;
            const double cs = std::cos(w0), sn = std::sin(w0);
            const double alpha = sn / (2.0 * juce::jmax(0.1, q));
            const double a0 = 1.0 + alpha;
            b0 = (float)((1.0 - cs) * 0.5 / a0);
            b1 = (float)((1.0 - cs) / a0);
            b2 = b0;
            a1 = (float)(-2.0 * cs / a0);
            a2 = (float)((1.0 - alpha) / a0);
        }

        void setHighPass(double sr, double f, double q = 0.7071)
        {
            f = juce::jlimit(20.0, sr * 0.45, f);
            const double w0 = 2.0 * kPi * f / sr;
            const double cs = std::cos(w0), sn = std::sin(w0);
            const double alpha = sn / (2.0 * juce::jmax(0.1, q));
            const double a0 = 1.0 + alpha;
            b0 = (float)((1.0 + cs) * 0.5 / a0);
            b1 = (float)(-(1.0 + cs) / a0);
            b2 = b0;
            a1 = (float)(-2.0 * cs / a0);
            a2 = (float)((1.0 - alpha) / a0);
        }

        void setBandPass(double sr, double f, double q = 1.2)
        {
            f = juce::jlimit(20.0, sr * 0.45, f);
            const double w0 = 2.0 * kPi * f / sr;
            const double cs = std::cos(w0), sn = std::sin(w0);
            const double alpha = sn / (2.0 * juce::jmax(0.1, q));
            const double a0 = 1.0 + alpha;
            b0 = (float)(alpha / a0);
            b1 = 0.0f;
            b2 = (float)(-alpha / a0);
            a1 = (float)(-2.0 * cs / a0);
            a2 = (float)((1.0 - alpha) / a0);
        }

        void setHighShelf(double sr, double f, double gainDb, double q = 0.7071)
        {
            f = juce::jlimit(20.0, sr * 0.45, f);
            const double A = std::pow(10.0, gainDb / 40.0);
            const double w0 = 2.0 * kPi * f / sr;
            const double cs = std::cos(w0), sn = std::sin(w0);
            const double alpha = sn / (2.0 * juce::jmax(0.1, q));
            const double sqrtA = std::sqrt(A);
            const double a0 = (A + 1.0) - (A - 1.0) * cs + 2.0 * sqrtA * alpha;
            b0 = (float)(A * ((A + 1.0) + (A - 1.0) * cs + 2.0 * sqrtA * alpha) / a0);
            b1 = (float)(-2.0 * A * ((A - 1.0) + (A + 1.0) * cs) / a0);
            b2 = (float)(A * ((A + 1.0) + (A - 1.0) * cs - 2.0 * sqrtA * alpha) / a0);
            a1 = (float)(2.0 * ((A - 1.0) - (A + 1.0) * cs) / a0);
            a2 = (float)(((A + 1.0) - (A - 1.0) * cs - 2.0 * sqrtA * alpha) / a0);
        }

        inline float process(int ch, float x)
        {
            const float y = b0 * x + z1[ch];
            z1[ch] = b1 * x - a1 * y + z2[ch];
            z2[ch] = b2 * x - a2 * y;
            return y;
        }
    };

    static float slicePeak(const juce::AudioBuffer<float>& b, int start, int len)
    {
        const int n = b.getNumSamples();
        const int chs = b.getNumChannels();
        if (chs <= 0) return 0.0f;
        start = juce::jlimit(0, juce::jmax(0, n - 1), start);
        len = juce::jmin(len, n - start);
        float peak = 0.0f;
        for (int ch = 0; ch < chs; ++ch)
            if (len > 0) peak = juce::jmax(peak, b.getMagnitude(ch, start, len));
        return peak;
    }

    static float bufferPeak(const juce::AudioBuffer<float>& b)
    {
        return slicePeak(b, 0, b.getNumSamples());
    }

    static float bufferRms(const juce::AudioBuffer<float>& b)
    {
        const int n = b.getNumSamples();
        if (n <= 0) return 0.0f;
        double sum = 0.0;
        const int chs = juce::jmax(1, b.getNumChannels());
        for (int ch = 0; ch < b.getNumChannels(); ++ch)
        {
            const float* p = b.getReadPointer(ch);
            for (int i = 0; i < n; ++i) sum += (double)p[i] * (double)p[i];
        }
        return (float)std::sqrt(sum / (double)(n * chs));
    }

    static float rangeRms(const juce::AudioBuffer<float>& b, int start, int len)
    {
        const int n = b.getNumSamples();
        start = juce::jlimit(0, n, start);
        len = juce::jmin(len, n - start);
        if (len <= 0) return 0.0f;
        double sum = 0.0;
        const int chs = juce::jmax(1, b.getNumChannels());
        for (int ch = 0; ch < b.getNumChannels(); ++ch)
        {
            const float* p = b.getReadPointer(ch) + start;
            for (int i = 0; i < len; ++i) sum += (double)p[i] * (double)p[i];
        }
        return (float)std::sqrt(sum / (double)(len * chs));
    }

    static void scaleBufferDown(juce::AudioBuffer<float>& b, float targetPeak)
    {
        const float pk = bufferPeak(b);
        if (pk > targetPeak && pk > 1.0e-6f) b.applyGain(targetPeak / pk);
    }

    static float smoothStep(float x)
    {
        x = juce::jlimit(0.0f, 1.0f, x);
        return x * x * (3.0f - 2.0f * x);
    }

    // 复制一段到目标（叠加），带淡入淡出防爆音
    static void copySlice(juce::AudioBuffer<float>& dst, const juce::AudioBuffer<float>* src,
                          int srcStart, int dstStart, int n, float gain, double sr,
                          double fadeInSec = 0.006, double fadeOutSec = 0.012)
    {
        if (!src || n <= 0) return;
        const int dstN = dst.getNumSamples();
        if (dstStart >= dstN || dstStart < 0) return;
        const int srcN = src->getNumSamples();
        if (srcStart < 0) { dstStart -= srcStart; n += srcStart; srcStart = 0; }
        n = juce::jmin(n, srcN - srcStart, dstN - dstStart);
        if (n <= 0) return;
        const int fi = juce::jmin(n / 2, (int)(fadeInSec * sr));
        const int fo = juce::jmin(n / 2, (int)(fadeOutSec * sr));
        const int srcChs = juce::jmax(1, src->getNumChannels());
        const int dstChs = juce::jmax(1, dst.getNumChannels());
        for (int i = 0; i < n; ++i)
        {
            float env = gain;
            if (fi > 0 && i < fi) env *= smoothStep((float)i / (float)fi);
            if (fo > 0 && i >= n - fo) env *= smoothStep((float)(n - 1 - i) / (float)fo);
            for (int ch = 0; ch < dstChs; ++ch)
            {
                const int sc = juce::jmin(ch, srcChs - 1);
                dst.addSample(ch, dstStart + i, src->getSample(sc, srcStart + i) * env);
            }
        }
    }

    // 等功率交叉淡化复制：用于段落边界，可选预留 preRoll 采样（从源起点向前取，重拍仍落在 dstStart）
    static void copySliceEq(juce::AudioBuffer<float>& dst, const juce::AudioBuffer<float>* src,
                            int srcStart, int dstStart, int n, float gain, double sr,
                            int preRollSamples, int fadeOutSamples)
    {
        if (!src || n <= 0) return;
        const int dstN = dst.getNumSamples();
        const int srcN = src->getNumSamples();
        int pre = juce::jlimit(0, juce::jmax(0, juce::jmin(srcStart, dstStart)), preRollSamples);
        srcStart -= pre;
        dstStart -= pre;
        n += pre;
        if (dstStart < 0 || dstStart >= dstN) return;
        n = juce::jmin(n, srcN - srcStart, dstN - dstStart);
        if (n <= 0) return;
        const int fi = juce::jlimit(0, n, pre > 0 ? pre : juce::jmin(n / 2, (int)(0.006 * sr)));
        const int fo = juce::jlimit(0, n, juce::jmax(0, fadeOutSamples));
        const int srcChs = juce::jmax(1, src->getNumChannels());
        const int dstChs = juce::jmax(1, dst.getNumChannels());
        for (int i = 0; i < n; ++i)
        {
            float env = gain;
            if (fi > 0 && i < fi) env *= (float)std::sin(0.5 * kPi * (double)i / (double)fi);
            if (fo > 0 && i >= n - fo)
            {
                const double x = (double)(n - 1 - i) / (double)fo;
                env *= (float)std::cos(0.5 * kPi * juce::jlimit(0.0, 1.0, x));
            }
            for (int ch = 0; ch < dstChs; ++ch)
            {
                const int sc = juce::jmin(ch, srcChs - 1);
                dst.addSample(ch, dstStart + i, src->getSample(sc, srcStart + i) * env);
            }
        }
    }

    // 复制一段并做滤波扫频（低通/高通）
    static void copySliceSweep(juce::AudioBuffer<float>& dst, const juce::AudioBuffer<float>* src,
                               int srcStart, int dstStart, int n, float gain, double sr,
                               double fadeInSec, double fadeOutSec,
                               bool lowPass, double f0, double f1)
    {
        if (!src || n <= 0) return;
        const int dstN = dst.getNumSamples();
        if (dstStart >= dstN || dstStart < 0) return;
        const int srcN = src->getNumSamples();
        if (srcStart < 0) { dstStart -= srcStart; n += srcStart; srcStart = 0; }
        n = juce::jmin(n, srcN - srcStart, dstN - dstStart);
        if (n <= 0) return;
        const int fi = juce::jmin(n / 2, (int)(fadeInSec * sr));
        const int fo = juce::jmin(n / 2, (int)(fadeOutSec * sr));
        const int srcChs = juce::jmax(1, src->getNumChannels());
        const int dstChs = juce::jmax(1, dst.getNumChannels());
        RBJ bq;
        bq.reset();
        for (int i = 0; i < n; ++i)
        {
            if ((i & 63) == 0)
            {
                const double t = (double)i / (double)juce::jmax(1, n - 1);
                const double f = f0 * std::pow(juce::jmax(20.0, f1) / juce::jmax(20.0, f0), t);
                if (lowPass) bq.setLowPass(sr, f, 0.8);
                else bq.setHighPass(sr, f, 0.8);
            }
            float env = gain;
            if (fi > 0 && i < fi) env *= smoothStep((float)i / (float)fi);
            if (fo > 0 && i >= n - fo) env *= smoothStep((float)(n - 1 - i) / (float)fo);
            const float x0 = src->getSample(0, srcStart + i);
            const float x1 = src->getSample(srcChs > 1 ? 1 : 0, srcStart + i);
            const float y0 = bq.process(0, x0) * env;
            const float y1 = bq.process(juce::jmin(1, dstChs - 1), x1) * env;
            if (dstChs == 1) dst.addSample(0, dstStart + i, 0.5f * (y0 + y1));
            else
            {
                dst.addSample(0, dstStart + i, y0);
                dst.addSample(1, dstStart + i, y1);
            }
        }
    }

    // 等功率淡出（与 copySliceEq 的正弦淡入互补，交叉淡化时总功率保持平稳）
    static void applyEqualPowerFadeOut(juce::AudioBuffer<float>& b, int fadeSamples)
    {
        const int n = b.getNumSamples();
        if (n <= 0) return;
        const int fo = juce::jlimit(0, n, fadeSamples);
        if (fo <= 0) return;
        const int chs = b.getNumChannels();
        for (int i = 0; i < fo; ++i)
        {
            const double x = (double)i / (double)fo;
            const float env = (float)std::cos(0.5 * kPi * juce::jlimit(0.0, 1.0, x));
            const int idx = n - fo + i;
            for (int ch = 0; ch < chs; ++ch) b.setSample(ch, idx, b.getSample(ch, idx) * env);
        }
    }

    // 带滤波扫频 + 自定义淡入淡出长度的复制（用于尾音承接、Build 过渡等跨段交叉淡化）
    static void copySliceSweepEnv(juce::AudioBuffer<float>& dst, const juce::AudioBuffer<float>* src,
                                  int srcStart, int dstStart, int n, float gain, double sr,
                                  int fadeInSamples, int fadeOutSamples,
                                  bool lowPass, double f0, double f1)
    {
        if (!src || n <= 0) return;
        const int dstN = dst.getNumSamples();
        if (dstStart >= dstN || dstStart < 0) return;
        const int srcN = src->getNumSamples();
        if (srcStart < 0) { dstStart -= srcStart; n += srcStart; srcStart = 0; }
        n = juce::jmin(n, srcN - srcStart, dstN - dstStart);
        if (n <= 0) return;
        const int fi = juce::jlimit(0, n, fadeInSamples);
        const int fo = juce::jlimit(0, n, fadeOutSamples);
        const int srcChs = juce::jmax(1, src->getNumChannels());
        const int dstChs = juce::jmax(1, dst.getNumChannels());
        RBJ bq; bq.reset();
        for (int i = 0; i < n; ++i)
        {
            if ((i & 63) == 0)
            {
                const double t = (double)i / (double)juce::jmax(1, n - 1);
                const double f = f0 * std::pow(juce::jmax(20.0, f1) / juce::jmax(20.0, f0), t);
                if (lowPass) bq.setLowPass(sr, f, 0.8);
                else bq.setHighPass(sr, f, 0.8);
            }
            float env = gain;
            if (fi > 0 && i < fi) env *= (float)std::sin(0.5 * kPi * (double)i / (double)fi);
            if (fo > 0 && i >= n - fo)
            {
                const double x = (double)(n - 1 - i) / (double)fo;
                env *= (float)std::cos(0.5 * kPi * juce::jlimit(0.0, 1.0, x));
            }
            const float x0 = src->getSample(0, srcStart + i);
            const float x1 = src->getSample(srcChs > 1 ? 1 : 0, srcStart + i);
            const float y0 = bq.process(0, x0) * env;
            const float y1 = bq.process(juce::jmin(1, dstChs - 1), x1) * env;
            if (dstChs == 1) dst.addSample(0, dstStart + i, 0.5f * (y0 + y1));
            else
            {
                dst.addSample(0, dstStart + i, y0);
                dst.addSample(1, dstStart + i, y1);
            }
        }
    }

    static void addBufferTo(juce::AudioBuffer<float>& dst, const juce::AudioBuffer<float>& src, int dstStart, float gain)
    {
        const int n = src.getNumSamples();
        const int dstN = dst.getNumSamples();
        if (dstStart < 0) return;
        const int len = juce::jmin(n, dstN - dstStart);
        const int sch = src.getNumChannels(), dch = dst.getNumChannels();
        for (int ch = 0; ch < dch; ++ch)
        {
            const int sc = juce::jmin(ch, sch - 1);
            for (int i = 0; i < len; ++i) dst.addSample(ch, dstStart + i, src.getSample(sc, i) * gain);
        }
    }

    static void applyHighPass(juce::AudioBuffer<float>& b, double sr, double f, double q = 0.7071)
    {
        RBJ bq;
        bq.setHighPass(sr, f, q);
        const int n = b.getNumSamples();
        for (int i = 0; i < n; ++i)
        {
            if ((i & 63) == 0) { bq.setHighPass(sr, f, q); }
            if (b.getNumChannels() >= 2)
            {
                b.setSample(0, i, bq.process(0, b.getSample(0, i)));
                b.setSample(1, i, bq.process(1, b.getSample(1, i)));
            }
            else b.setSample(0, i, bq.process(0, b.getSample(0, i)));
        }
    }

    static void applyLowPass(juce::AudioBuffer<float>& b, double sr, double f, double q = 0.7071)
    {
        RBJ bq;
        bq.setLowPass(sr, f, q);
        const int n = b.getNumSamples();
        for (int i = 0; i < n; ++i)
        {
            if ((i & 63) == 0) bq.setLowPass(sr, f, q);
            if (b.getNumChannels() >= 2)
            {
                b.setSample(0, i, bq.process(0, b.getSample(0, i)));
                b.setSample(1, i, bq.process(1, b.getSample(1, i)));
            }
            else b.setSample(0, i, bq.process(0, b.getSample(0, i)));
        }
    }

    static void applyFade(juce::AudioBuffer<float>& b, double sr, double fadeInSec, double fadeOutSec, float gain = 1.0f)
    {
        const int n = b.getNumSamples();
        if (n <= 0) return;
        const int fi = juce::jmin(n / 2, (int)(fadeInSec * sr));
        const int fo = juce::jmin(n / 2, (int)(fadeOutSec * sr));
        const int chs = b.getNumChannels();
        for (int i = 0; i < n; ++i)
        {
            float env = gain;
            if (fi > 0 && i < fi) env *= smoothStep((float)i / (float)fi);
            if (fo > 0 && i >= n - fo) env *= smoothStep((float)(n - 1 - i) / (float)fo);
            for (int ch = 0; ch < chs; ++ch) b.setSample(ch, i, b.getSample(ch, i) * env);
        }
    }

    static void applyStereoDelay(juce::AudioBuffer<float>& b, double sr, int dL, int dR, float feedback, float wet)
    {
        const int n = b.getNumSamples();
        if (n <= 0 || b.getNumChannels() < 2) return;
        dL = juce::jlimit(1, 88200, dL); dR = juce::jlimit(1, 88200, dR);
        const int size = juce::jmax(dL, dR) + 2;
        std::vector<float> bufL((size_t)size, 0.0f), bufR((size_t)size, 0.0f);
        int w = 0;
        float dampL = 0.0f, dampR = 0.0f;
        const float dry = 1.0f - wet * 0.35f;
        for (int i = 0; i < n; ++i)
        {
            const int rl = (w - dL + size) % size;
            const int rr = (w - dR + size) % size;
            const float readL = bufL[(size_t)rl], readR = bufR[(size_t)rr];
            dampL += 0.28f * (readL - dampL);
            dampR += 0.28f * (readR - dampR);
            const float inL = b.getSample(0, i), inR = b.getSample(1, i);
            bufL[(size_t)w] = inL + dampR * feedback;
            bufR[(size_t)w] = inR + dampL * feedback;
            const float outL = inL * dry + (readL * 0.78f + readR * 0.22f) * wet;
            const float outR = inR * dry + (readR * 0.78f + readL * 0.22f) * wet;
            b.setSample(0, i, outL);
            b.setSample(1, i, outR);
            w = (w + 1) % size;
        }
    }

    static void applyReverb(juce::AudioBuffer<float>& b, double sr, float room, float damping, float wet, float dry, float width = 1.0f)
    {
        const int n = b.getNumSamples();
        if (n <= 0) return;
        juce::Reverb reverb;
        juce::Reverb::Parameters p;
        p.roomSize = juce::jlimit(0.0f, 1.0f, room);
        p.damping = juce::jlimit(0.0f, 1.0f, damping);
        p.wetLevel = juce::jlimit(0.0f, 1.0f, wet);
        p.dryLevel = juce::jlimit(0.0f, 1.0f, dry);
        p.width = juce::jlimit(0.0f, 1.0f, width);
        p.freezeMode = 0.0f;
        reverb.setSampleRate(sr);
        reverb.setParameters(p);
        if (b.getNumChannels() >= 2) reverb.processStereo(b.getWritePointer(0), b.getWritePointer(1), n);
        else
        {
            juce::AudioBuffer<float> tmp(2, n); tmp.clear();
            tmp.copyFrom(0, 0, b, 0, 0, n); tmp.copyFrom(1, 0, b, 0, 0, n);
            reverb.processStereo(tmp.getWritePointer(0), tmp.getWritePointer(1), n);
            b.copyFrom(0, 0, tmp, 0, 0, n);
        }
    }

    // =====================================================================
    //  电子鼓组 / FX 合成（按小节节拍对齐）
    // =====================================================================
    static void addKick(juce::AudioBuffer<float>& dst, int start, double sr, float gain, juce::uint32 seed = 11)
    {
        if (start < 0 || start >= dst.getNumSamples()) return;
        const int len = juce::jmin((int)(0.52 * sr), dst.getNumSamples() - start);
        if (len <= 0) return;
        juce::Random rng((juce::int64)(seed * 65537u + 3u));
        double phase = 0.0;
        for (int i = 0; i < len; ++i)
        {
            const double t = (double)i / sr;
            const double f = 43.0 + 118.0 * std::exp(-t * 38.0);
            phase += 2.0 * kPi * f / sr;
            float body = (float)(std::sin(phase) * std::exp(-t * 10.5)
                                 + 0.12 * std::sin(phase * 2.0) * std::exp(-t * 18.0));
            body = std::tanh(body * 1.18f) * 0.92f; // 轻微饱和，补足谐波与冲击力，避免纯正弦底鼓发空
            float click = 0.0f;
            if (i < (int)(0.008 * sr)) click = (rng.nextFloat() * 2.0f - 1.0f) * (float)std::exp(-t * 420.0) * 0.22f;
            float tail = 1.0f;
            const int fade = (int)(0.012 * sr);
            if (i > len - fade) tail = (float)(len - i) / (float)fade;
            const float s = (body + click) * gain * 0.95f * tail;
            for (int ch = 0; ch < dst.getNumChannels(); ++ch) dst.addSample(ch, start + i, s);
        }
    }

    static void addClap(juce::AudioBuffer<float>& dst, int start, double sr, float gain, juce::uint32 seed = 23)
    {
        if (start < 0 || start >= dst.getNumSamples()) return;
        const int len = juce::jmin((int)(0.36 * sr), dst.getNumSamples() - start);
        if (len <= 0) return;
        juce::Random rngL((juce::int64)(seed * 7919u + 17u)), rngR((juce::int64)(seed * 3571u + 71u));
        float prevL = 0.0f, prevR = 0.0f, hpL = 0.0f, hpR = 0.0f;
        const double bursts[3] = { 0.0, 0.012, 0.026 };
        for (int i = 0; i < len; ++i)
        {
            const double t = (double)i / sr;
            float env = 0.0f;
            for (double off : bursts)
                if (t >= off)
                {
                    const double bt = t - off;
                    const float attack = bt < 0.003 ? (float)(bt / 0.003) : 1.0f;
                    env = juce::jmax(env, (float)std::exp(-bt * 42.0) * attack);
                }
            const float nL = rngL.nextFloat() * 2.0f - 1.0f;
            const float nR = rngR.nextFloat() * 2.0f - 1.0f;
            const float yL = nL - prevL + 0.72f * hpL; prevL = nL; hpL = yL;
            const float yR = nR - prevR + 0.72f * hpR; prevR = nR; hpR = yR;
            const float tone = (float)(std::sin(2.0 * kPi * 920.0 * t) * std::exp(-t * 55.0) * 0.16);
            const float sL = (yL * 0.42f + tone) * env * gain;
            const float sR = (yR * 0.42f + tone) * env * gain;
            if (dst.getNumChannels() >= 2) { dst.addSample(0, start + i, sL); dst.addSample(1, start + i, sR); }
            else dst.addSample(0, start + i, 0.5f * (sL + sR));
        }
    }

    static void addSnare(juce::AudioBuffer<float>& dst, int start, double sr, float gain, juce::uint32 seed = 31)
    {
        if (start < 0 || start >= dst.getNumSamples()) return;
        const int len = juce::jmin((int)(0.22 * sr), dst.getNumSamples() - start);
        if (len <= 0) return;
        juce::Random rng((juce::int64)(seed * 1103u + 5u));
        float prev = 0.0f, hp = 0.0f, lp = 0.0f;
        for (int i = 0; i < len; ++i)
        {
            const double t = (double)i / sr;
            const float noise = rng.nextFloat() * 2.0f - 1.0f;
            const float bright = noise - prev + 0.80f * hp; prev = noise; hp = bright;
            lp += 0.35f * (bright - lp);
            const float tone = (float)(std::sin(2.0 * kPi * 188.0 * t) * std::exp(-t * 30.0));
            const float env = (float)std::exp(-t * 23.0) * (t < 0.002 ? (float)(t / 0.002) : 1.0f);
            const float s = (lp * 0.62f + tone * 0.55f) * env * gain * 0.85f;
            for (int ch = 0; ch < dst.getNumChannels(); ++ch) dst.addSample(ch, start + i, s);
        }
    }

    static void addHat(juce::AudioBuffer<float>& dst, int start, double sr, float gain, bool open, juce::uint32 seed = 41)
    {
        if (start < 0 || start >= dst.getNumSamples()) return;
        const int len = juce::jmin((int)((open ? 0.26 : 0.075) * sr), dst.getNumSamples() - start);
        if (len <= 0) return;
        juce::Random rngL((juce::int64)(seed * 131u + 9u)), rngR((juce::int64)(seed * 733u + 19u));
        float prevL = 0.0f, prevR = 0.0f;
        for (int i = 0; i < len; ++i)
        {
            const double t = (double)i / sr;
            const float nL = rngL.nextFloat() * 2.0f - 1.0f;
            const float nR = rngR.nextFloat() * 2.0f - 1.0f;
            const float hL = nL - prevL; prevL = nL;
            const float hR = nR - prevR; prevR = nR;
            const float env = (float)std::exp(-t * (open ? 26.0 : 85.0));
            // 加入 4 个非谐波金属分音，让踩镲不只是白噪声，听感更接近真实镲片
            const double ph0 = (double)(seed % 17u) * 0.37;
            const float metal = (float)(std::sin(2.0 * kPi * 3120.0 * t + ph0)
                                      + 0.8 * std::sin(2.0 * kPi * 4180.0 * t + ph0 * 1.3)
                                      + 0.65 * std::sin(2.0 * kPi * 5340.0 * t + ph0 * 0.7)
                                      + 0.5 * std::sin(2.0 * kPi * 6710.0 * t + ph0 * 1.7)) * 0.075f;
            const float sL = (hL * 0.26f + metal) * env * gain, sR = (hR * 0.26f - metal * 0.9f) * env * gain;
            if (dst.getNumChannels() >= 2) { dst.addSample(0, start + i, sL); dst.addSample(1, start + i, sR); }
            else dst.addSample(0, start + i, 0.5f * (sL + sR));
        }
    }

    static void addCrash(juce::AudioBuffer<float>& dst, int start, double sr, float gain, juce::uint32 seed = 53, double lengthSec = 1.1, double decay = 5.2)
    {
        if (start < 0 || start >= dst.getNumSamples()) return;
        const int len = juce::jmin((int)(lengthSec * sr), dst.getNumSamples() - start);
        if (len <= 0) return;
        juce::Random rngL((juce::int64)(seed * 911u + 2u)), rngR((juce::int64)(seed * 2039u + 7u));
        float prevL = 0.0f, prevR = 0.0f;
        for (int i = 0; i < len; ++i)
        {
            const double t = (double)i / sr;
            const float nL = rngL.nextFloat() * 2.0f - 1.0f;
            const float nR = rngR.nextFloat() * 2.0f - 1.0f;
            const float hL = nL - prevL; prevL = nL;
            const float hR = nR - prevR; prevR = nR;
            const float attack = t < 0.005 ? (float)(t / 0.005) : 1.0f;
            const float env = (float)std::exp(-t * decay) * attack;
            if (dst.getNumChannels() >= 2)
            {
                dst.addSample(0, start + i, hL * env * gain * 0.30f);
                dst.addSample(1, start + i, hR * env * gain * 0.30f);
            }
            else dst.addSample(0, start + i, (hL + hR) * env * gain * 0.15f);
        }
    }

    static void addImpact(juce::AudioBuffer<float>& dst, int start, double sr, float gain, juce::uint32 seed = 61)
    {
        if (start < 0 || start >= dst.getNumSamples()) return;
        const int len = juce::jmin((int)(1.25 * sr), dst.getNumSamples() - start);
        if (len <= 0) return;
        double phase = 0.0;
        for (int i = 0; i < len; ++i)
        {
            const double t = (double)i / sr;
            const double f = 36.0 + 62.0 * std::exp(-t * 5.5);
            phase += 2.0 * kPi * f / sr;
            const float attack = t < 0.004 ? (float)(t / 0.004) : 1.0f;
            const float env = (float)std::exp(-t * 4.8) * attack;
            const float s = (float)(std::sin(phase) * env * gain * 0.85);
            for (int ch = 0; ch < dst.getNumChannels(); ++ch) dst.addSample(ch, start + i, s);
        }
        addCrash(dst, start, sr, gain * 0.80f, seed + 1, 1.2, 4.6);
    }

    static void addRiser(juce::AudioBuffer<float>& dst, int start, int n, double sr, float gain, juce::uint32 seed = 71)
    {
        if (n <= 0 || start < 0 || start >= dst.getNumSamples()) return;
        n = juce::jmin(n, dst.getNumSamples() - start);
        if (n <= 0) return;
        juce::Random rngL((juce::int64)(seed * 577u + 1u)), rngR((juce::int64)(seed * 1291u + 3u));
        RBJ bp; bp.reset();
        const int chs = dst.getNumChannels();
        double phase = 0.0;
        for (int i = 0; i < n; ++i)
        {
            const double t = (double)i / (double)n;
            if ((i & 63) == 0)
            {
                const double f = 320.0 * std::pow(26.0, t * t);
                bp.setBandPass(sr, f, 1.25);
            }
            const float amp = gain * (float)(0.55 * std::pow(t, 1.9));
            const float nL = rngL.nextFloat() * 2.0f - 1.0f;
            const float nR = rngR.nextFloat() * 2.0f - 1.0f;
            phase += 2.0 * kPi * (160.0 + 1400.0 * t * t) / sr;
            const float toneL = (float)(std::sin(phase) * 0.16 * std::pow(t, 2.2));
            const float yL = bp.process(0, nL) * amp + toneL * gain;
            const float yR = (chs >= 2 ? bp.process(1, nR) * amp + toneL * gain : yL);
            const int tailFade = juce::jmin(n / 4, (int)(0.055 * sr));
            const float tailEnv = (tailFade > 0 && i >= n - tailFade)
                ? (float)((double)(n - 1 - i) / (double)tailFade) : 1.0f;
            if (chs >= 2) { dst.addSample(0, start + i, yL * tailEnv); dst.addSample(1, start + i, yR * tailEnv); }
            else dst.addSample(0, start + i, yL * tailEnv);
        }
    }

    static void addReverseCymbal(juce::AudioBuffer<float>& dst, int endSample, int durSamples, double sr, float gain, juce::uint32 seed = 83)
    {
        if (durSamples <= 0 || endSample <= 0) return;
        const int start = juce::jmax(0, endSample - durSamples);
        const int len = juce::jmin(durSamples, juce::jmin(endSample, dst.getNumSamples()) - start);
        if (len <= 10) return;
        juce::Random rngL((juce::int64)(seed * 313u + 5u)), rngR((juce::int64)(seed * 977u + 11u));
        float prevL = 0.0f, prevR = 0.0f;
        for (int i = 0; i < len; ++i)
        {
            const float t = (float)i / (float)len;
            const float env = gain * std::pow(t, 2.4f);
            const float nL = rngL.nextFloat() * 2.0f - 1.0f;
            const float nR = rngR.nextFloat() * 2.0f - 1.0f;
            const float hL = nL - prevL; prevL = nL;
            const float hR = nR - prevR; prevR = nR;
            if (dst.getNumChannels() >= 2)
            {
                dst.addSample(0, start + i, hL * env * 0.32f);
                dst.addSample(1, start + i, hR * env * 0.32f);
            }
            else dst.addSample(0, start + i, 0.5f * (hL + hR) * env * 0.32f);
        }
    }

    static void addSnareRoll(juce::AudioBuffer<float>& dst, int start, int n, double beatSec, double sr, float gainStart, float gainEnd, juce::uint32 seed = 97)
    {
        if (n <= 0 || beatSec <= 0.0) return;
        const double totalBeats = (double)n / (beatSec * sr);
        double b = 0.0;
        int hits = 0;
        while (b < totalBeats - 0.02)
        {
            const double frac = b / juce::jmax(0.001, totalBeats);
            const double step = frac < 0.34 ? 1.0 : (frac < 0.67 ? 0.5 : 0.25);
            const float g = gainStart + (gainEnd - gainStart) * (float)frac;
            const int pos = start + (int)std::llround(b * beatSec * sr);
            addSnare(dst, pos, sr, g, seed + (juce::uint32)(hits * 17));
            b += step;
            ++hits;
        }
    }

    static void addDrumLayer(juce::AudioBuffer<float>& dst, int start, int n, double beatSec, double sr, float scale)
    {
        if (n <= 0 || beatSec <= 0.0) return;
        const double totalBeats = (double)n / (beatSec * sr);
        const int totalInt = (int)std::ceil(totalBeats);
        for (int b = 0; b < totalInt; ++b)
        {
            if ((double)b >= totalBeats - 0.02) break;
            const int barBeat = b % 4;
            const int pos = start + (int)std::llround((double)b * beatSec * sr);
            addKick(dst, pos, sr, 0.23f * scale, 100 + (juce::uint32)b);
            addHat(dst, pos, sr, 0.11f * scale, false, 500 + (juce::uint32)b);
            if (barBeat == 1 || barBeat == 3)
            {
                addClap(dst, pos, sr, 0.30f * scale, 200 + (juce::uint32)b);
                if (barBeat == 3) addHat(dst, pos + (int)(beatSec * 0.5 * sr), sr, 0.13f * scale, true, 700 + (juce::uint32)b);
            }
            else
            {
                addHat(dst, pos + (int)(beatSec * 0.5 * sr), sr, 0.065f * scale, false, 600 + (juce::uint32)b);
            }
        }
    }

    // =====================================================================
    //  节拍 / 小节能量分析
    // =====================================================================
    struct BeatAnalysis
    {
        double bpm = 120.0;
        float confidence = 0.0f;
        double beatSec = 0.5;
        double beat0Sec = 0.0;
        int nBars = 0;
        double durationSec = 0.0;
        std::vector<float> barEnergy;   // 综合能量（RMS + onset），0..1
        std::vector<float> barRms;      // 归一化
        std::vector<float> barOnset;    // 归一化
        double onsetHopSec = 0.0;
        // 2.9.2：小节和声/调性与网格稳健度诊断
        std::vector<std::array<float, 12>> barChroma;
        int keyTonic = 0;
        bool keyMajor = true;
        float keyConfidence = 0.0f;
        int downbeatRotation = 0;
        double downbeatLowContrast = 0.0;
        double gridDriftBeats = 0.0;
        double gridStability = 1.0;
    };

    static juce::String keyNameFor(int tonic, bool major)
    {
        static const char* names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        return juce::String(names[juce::jlimit(0, 11, tonic)]) + (major ? " 大调" : " 小调");
    }

    static void doBeatAnalysis(const juce::AudioBuffer<float>& stereo, double sr, BeatAnalysis& out)
    {
        out = BeatAnalysis();
        const int total = stereo.getNumSamples();
        out.durationSec = (double)total / sr;
        if (total < (int)(4.0 * sr) || sr <= 0.0) return;

        const auto mono = NeuralProcessor::toMono(stereo);
        const int fftSize = 1024, hop = 512, half = fftSize / 2;
        juce::dsp::FFT fft(10);
        std::vector<float> window((size_t)fftSize);
        for (int i = 0; i < fftSize; ++i) window[(size_t)i] = 0.5f - 0.5f * (float)std::cos(2.0 * kPi * i / (fftSize - 1));
        const int frames = juce::jmax(0, (total - fftSize) / hop + 1);
        std::vector<float> odf((size_t)juce::jmax(1, frames), 0.0f), lowOdf((size_t)juce::jmax(1, frames), 0.0f);
        std::vector<float> fftData((size_t)fftSize * 2, 0.0f);
        std::vector<float> prevMag((size_t)half + 1, 0.0f);
        std::vector<std::array<float, 12>> frameChroma((size_t)juce::jmax(1, frames));
        for (auto& c : frameChroma) c.fill(0.0f);
        const float* monoPtr = mono.getReadPointer(0);
        for (int f = 0; f < frames; ++f)
        {
            std::fill(fftData.begin(), fftData.end(), 0.0f);
            const int s0 = f * hop;
            for (int i = 0; i < fftSize; ++i) fftData[(size_t)i] = monoPtr[s0 + i] * window[(size_t)i];
            fft.performFrequencyOnlyForwardTransform(fftData.data());
            float flux = 0.0f, lowFlux = 0.0f;
            const int maxBin = juce::jmin(220, half);
            std::array<float, 12> chroma {};
            for (int b = 2; b < maxBin; ++b)
            {
                const float rawMag = juce::jmax(0.0f, fftData[(size_t)b]);
                const float mag = std::log1p(rawMag);
                const float d = juce::jmax(0.0f, mag - prevMag[(size_t)b]);
                flux += d * (b < 26 ? 1.25f : 1.0f);
                if (b < 26) lowFlux += d;
                prevMag[(size_t)b] = mag;
                const double freq = (double)b * sr / (double)fftSize;
                if (freq >= 70.0 && freq <= 4000.0)
                {
                    const double midi = 69.0 + 12.0 * std::log2(freq / 440.0);
                    int pc = (int)std::llround(midi) % 12;
                    if (pc < 0) pc += 12;
                    chroma[(size_t)pc] += std::sqrt(rawMag);
                }
            }
            double cn = 0.0;
            for (float x : chroma) cn += (double)x * x;
            cn = std::sqrt(cn);
            if (cn > 1.0e-9) for (auto& x : chroma) x = (float)(x / cn);
            frameChroma[(size_t)f] = chroma;
            odf[(size_t)f] = flux;
            lowOdf[(size_t)f] = lowFlux;
        }
        // 局部去均值，突出真正的瞬态
        std::vector<float> odfNorm((size_t)juce::jmax(1, frames), 0.0f);
        double odfPower = 0.0;
        for (int f = 0; f < frames; ++f)
        {
            const int a = juce::jmax(0, f - 16), b = juce::jmin(frames - 1, f + 16);
            double mean = 0.0;
            for (int k = a; k <= b; ++k) mean += odf[(size_t)k];
            mean /= (double)juce::jmax(1, b - a + 1);
            const float v = juce::jmax(0.0f, odf[(size_t)f] - (float)mean);
            odfNorm[(size_t)f] = v;
            odfPower += (double)v * v;
        }
        const double odfScale = 1.0 / (std::sqrt(odfPower / juce::jmax(1, frames)) + 1.0e-9);
        for (auto& v : odfNorm) v = (float)(v * odfScale);
        // 低频（Kick / Snare）通量单独归一化，用于锁定拍点相位
        std::vector<float> lowNorm((size_t)juce::jmax(1, frames), 0.0f);
        double lowPower = 0.0;
        for (int f = 0; f < frames; ++f)
        {
            const int a = juce::jmax(0, f - 16), b = juce::jmin(frames - 1, f + 16);
            double mean = 0.0;
            for (int k = a; k <= b; ++k) mean += lowOdf[(size_t)k];
            mean /= (double)juce::jmax(1, b - a + 1);
            const float v = juce::jmax(0.0f, lowOdf[(size_t)f] - (float)mean);
            lowNorm[(size_t)f] = v;
            lowPower += (double)v * v;
        }
        const double lowScale = 1.0 / (std::sqrt(lowPower / juce::jmax(1, frames)) + 1.0e-9);
        for (auto& v : lowNorm) v = (float)(v * lowScale);
        const double frameSec = (double)hop / sr;
        out.onsetHopSec = frameSec;

        auto odfAt = [&](double framePos) -> float
        {
            if (frames <= 1) return 0.0f;
            if (framePos < 0.0 || framePos > (double)(frames - 1)) return 0.0f;
            const int i0 = (int)std::floor(framePos);
            const float frac = (float)(framePos - i0);
            const int i1 = juce::jmin(frames - 1, i0 + 1);
            return odfNorm[(size_t)i0] * (1.0f - frac) + odfNorm[(size_t)i1] * frac;
        };
        auto odfLowAt = [&](double framePos) -> float
        {
            if (frames <= 1) return 0.0f;
            if (framePos < 0.0 || framePos > (double)(frames - 1)) return 0.0f;
            const int i0 = (int)std::floor(framePos);
            const float frac = (float)(framePos - i0);
            const int i1 = juce::jmin(frames - 1, i0 + 1);
            return lowNorm[(size_t)i0] * (1.0f - frac) + lowNorm[(size_t)i1] * frac;
        };

        // BPM 自相关（70~180 BPM，0.25 步进）
        auto scoreAtBpm = [&](double bpm) -> double
        {
            const double lag = 60.0 / bpm / frameSec;
            if (lag <= 0.5 || lag >= (double)(frames - 2)) return 0.0;
            double sum = 0.0;
            int count = 0;
            for (int i = 0; i + (int)std::ceil(lag) + 1 < frames; ++i)
            {
                sum += (double)odfNorm[(size_t)i] * (double)odfAt((double)i + lag);
                ++count;
            }
            return count > 0 ? sum / (double)count : 0.0;
        };
        double bestBpm = 120.0, bestScore = -1.0;
        std::vector<double> bpmGrid, bpmScores;
        for (double bpm = 70.0; bpm <= 180.001; bpm += 0.25)
        {
            const double sc = scoreAtBpm(bpm);
            bpmGrid.push_back(bpm); bpmScores.push_back(sc);
            if (sc > bestScore) { bestScore = sc; bestBpm = bpm; }
        }
        // 把倍频/半频拉回更合理的 88~155 区间
        const double scDouble = (bestBpm * 2.0 <= 180.0) ? scoreAtBpm(bestBpm * 2.0) : -1.0;
        const double scHalf = (bestBpm * 0.5 >= 70.0) ? scoreAtBpm(bestBpm * 0.5) : -1.0;
        if (bestBpm < 88.0 && scDouble > 0.72 * bestScore) { bestBpm *= 2.0; bestScore = scDouble; }
        else if (bestBpm > 155.0 && scHalf > 0.78 * bestScore) { bestBpm *= 0.5; bestScore = scHalf; }
        // 精修：在 ±0.25 BPM 内细扫（自相关，只做粗定位）
        double coarseBpm = bestBpm;
        double conf = 0.0;
        {
            double sumOther = 0.0; int cntOther = 0;
            for (size_t i = 0; i < bpmGrid.size(); ++i)
                if (std::abs(bpmGrid[i] - coarseBpm) > 5.0) { sumOther += bpmScores[i]; ++cntOther; }
            const double avgOther = cntOther > 0 ? sumOther / (double)cntOther : 0.0;
            const double scHere = scoreAtBpm(coarseBpm);
            if (scHere > 1.0e-9) conf = (scHere - avgOther) / (scHere + 1.0e-12);
            conf = juce::jlimit(0.05, 0.99, conf * 1.35);
        }
        // 阶段 2：拍点梳状（Comb Filter）联合搜索 BPM 与相位，直接对齐全曲每一拍，
        // 消除自相关受帧栅格影响导致的 ~0.5–1 BPM 偏差。
        auto combScore = [&](double bpm, int phaseSteps, double& phaseFramesOut) -> double
        {
            const double beatFrames = 60.0 / bpm / frameSec;
            double bestSc = -1.0e300, bestPh = 0.0;
            for (int pi = 0; pi < phaseSteps; ++pi)
            {
                const double ph = (double)pi * beatFrames / (double)phaseSteps;
                double sum = 0.0; int cnt = 0;
                for (double fp = ph; fp < (double)(frames - 1); fp += beatFrames)
                {
                    sum += 0.80 * (double)odfLowAt(fp) + 0.20 * (double)odfAt(fp);
                    ++cnt;
                }
                if (cnt < 4) continue;
                const double sc = sum / (double)cnt;
                if (sc > bestSc) { bestSc = sc; bestPh = ph; }
            }
            phaseFramesOut = bestPh;
            return bestSc;
        };
        double combBestBpm = coarseBpm, combBestScore = -1.0e300;
        for (double bpm = juce::jmax(70.0, coarseBpm - 10.0); bpm <= juce::jmin(180.0, coarseBpm + 10.0) + 1.0e-6; bpm += 0.1)
        {
            double phDummy = 0.0;
            const double sc = combScore(bpm, 28, phDummy);
            if (sc > combBestScore) { combBestScore = sc; combBestBpm = bpm; }
        }
        for (double bpm = juce::jmax(70.0, combBestBpm - 0.45); bpm <= juce::jmin(180.0, combBestBpm + 0.45) + 1.0e-6; bpm += 0.01)
        {
            double phDummy = 0.0;
            const double sc = combScore(bpm, 96, phDummy);
            if (sc > combBestScore) { combBestScore = sc; combBestBpm = bpm; }
        }
        double finalPhaseFrames = 0.0;
        combScore(combBestBpm, 720, finalPhaseFrames);
        // 防止偶尔把两拍/三拍关系识别错：比较 2x、1.5x、4/3x 及对应的 1/2、2/3、3/4，
        // 只有明显更高（>3%）才替换，避免在 90~150 BPM 附近来回跳。
        {
            const double baseBpm = combBestBpm;
            double bestSc = combBestScore, bestBpm = combBestBpm, bestPhase = finalPhaseFrames;
            const double ratios[] = { 2.0, 1.5, 4.0 / 3.0, 0.75, 2.0 / 3.0, 0.5 };
            for (double ratio : ratios)
            {
                const double alt = baseBpm * ratio;
                if (alt < 70.0 || alt > 180.0) continue;
                double ph = 0.0;
                const double sc = combScore(alt, 96, ph);
                if (sc > bestSc * 1.03)
                {
                    bestSc = sc; bestBpm = alt;
                    combScore(alt, 720, ph);
                    bestPhase = ph;
                }
            }
            combBestScore = bestSc; combBestBpm = bestBpm; finalPhaseFrames = bestPhase;
        }
        out.bpm = combBestBpm;
        // 置信度：梳状峰值与邻近 BPM 均值的对比，再结合自相关置信度
        {
            double sumNear = 0.0; int cntNear = 0;
            for (double d = -6.0; d <= 6.0; d += 0.25)
            {
                if (std::abs(d) < 0.8) continue;
                double phDummy = 0.0;
                sumNear += combScore(juce::jlimit(70.0, 180.0, combBestBpm + d), 24, phDummy);
                ++cntNear;
            }
            const double avgNear = cntNear > 0 ? sumNear / (double)cntNear : 1.0;
            double sharp = avgNear > 1.0e-9 ? (combBestScore - avgNear) / combBestScore : 0.0;
            sharp = juce::jlimit(0.05, 0.99, sharp * 1.5);
            out.confidence = (float)juce::jlimit(0.05, 0.99, 0.5 * (sharp + conf));
        }
        out.beatSec = 60.0 / combBestBpm;
        const double periodFrames = out.beatSec / frameSec;
        double beatOffsetSec = finalPhaseFrames * frameSec;
        beatOffsetSec = std::fmod(beatOffsetSec, out.beatSec);
        if (beatOffsetSec < 0.0) beatOffsetSec += out.beatSec;
        out.beat0Sec = beatOffsetSec;
        if (out.beat0Sec > out.beatSec * 0.80) out.beat0Sec -= out.beatSec; // 靠近循环末尾说明其实在下一拍附近

        // 2.9.2：首拍（downbeat）相位校验——用低频重音（底鼓）在 4 个拍相位中找强拍；
        // 只有对比度足够明显（>15%）才旋转，避免四踩/环境音乐因微小差异误判。
        {
            auto accentAt = [&](double framePos) -> double
            {
                double best = 0.0;
                const int c = (int)std::floor(framePos);
                for (int d = -2; d <= 2; ++d)
                {
                    const double fp = (double)(c + d);
                    best = juce::jmax(best, 0.80 * (double)odfLowAt(fp) + 0.20 * (double)odfAt(fp));
                }
                return best;
            };
            double acc[4] = { 0.0, 0.0, 0.0, 0.0 };
            int cnt = 0;
            for (int b = 0; ; ++b)
            {
                const double tBar = out.beat0Sec + (double)b * 4.0 * out.beatSec;
                if (tBar + 4.0 * out.beatSec > out.durationSec - 0.05) break;
                for (int k = 0; k < 4; ++k)
                {
                    const double t = out.beat0Sec + (double)(b * 4 + k) * out.beatSec;
                    acc[k] += accentAt(t / frameSec);
                }
                ++cnt;
            }
            int bestK = 0;
            for (int k = 1; k < 4; ++k) if (acc[k] > acc[bestK]) bestK = k;
            const double otherAvg = bestK == 0
                ? (acc[1] + acc[2] + acc[3]) / 3.0
                : (acc[0] + acc[1] + acc[2] + acc[3] - acc[bestK]) / 3.0;
            out.downbeatLowContrast = cnt > 0 && otherAvg > 1.0e-9 ? acc[bestK] / otherAvg : 1.0;
            // 低置信度曲目（节拍本身不稳）不做首拍旋转，避免把原本更贴合重音的相位转错
            if (cnt >= 2 && out.confidence >= 0.70f && bestK != 0 && acc[bestK] > acc[0] * 1.15 && acc[bestK] > otherAvg * 1.20)
            {
                const double shifted = out.beat0Sec + (double)bestK * out.beatSec;
                const int nbAfter = (out.durationSec - shifted) > 0.0 ? (int)std::floor((out.durationSec - shifted) / (4.0 * out.beatSec) + 0.02) : 0;
                if (nbAfter >= 4)
                {
                    out.beat0Sec = shifted;
                    out.downbeatRotation = bestK;
                }
            }
        }
        // 2.9.2：全局网格漂移抽检（每 8 小节寻找局部最佳相位偏移，超过 0.35 拍视为不稳）
        {
            const int probeBars = (int)std::floor((out.durationSec - out.beat0Sec) / (4.0 * out.beatSec) + 0.02);
            double maxDev = 0.0;
            for (int b0 = 0; b0 + 8 <= probeBars; b0 += 8)
            {
                double bestSc = -1.0e300, bestSh = 0.0;
                for (int si = -5; si <= 5; ++si)
                {
                    const double sh = (double)si * 0.05;
                    double sum = 0.0; int c = 0;
                    for (int b = b0; b < b0 + 8; ++b)
                        for (int k = 0; k < 4; ++k)
                        {
                            const double t = out.beat0Sec + ((double)(b * 4 + k) + sh) * out.beatSec;
                            const double fp = t / frameSec;
                            const double e = 0.80 * (double)odfLowAt(fp) + 0.20 * (double)odfAt(fp);
                            sum += e; ++c;
                        }
                    const double sc = c > 0 ? sum / (double)c : 0.0;
                    if (sc > bestSc) { bestSc = sc; bestSh = sh; }
                }
                maxDev = juce::jmax(maxDev, std::abs(bestSh));
            }
            out.gridDriftBeats = maxDev;
            out.gridStability = juce::jlimit(0.0, 1.0, 1.0 - maxDev / 0.35);
            if (maxDev > 0.10)
                out.confidence = (float)juce::jlimit(0.05, 0.99, (double)out.confidence * (0.80 + 0.20 * out.gridStability));
        }

        auto rebuildBars = [&]()
        {
            const double usable = out.durationSec - out.beat0Sec;
            out.nBars = usable > 0.0 ? (int)std::floor(usable / (4.0 * out.beatSec) + 0.02) : 0;
            out.barEnergy.assign((size_t)juce::jmax(0, out.nBars), 0.0f);
            out.barRms.assign((size_t)juce::jmax(0, out.nBars), 0.0f);
            out.barOnset.assign((size_t)juce::jmax(0, out.nBars), 0.0f);
            out.barChroma.assign((size_t)juce::jmax(0, out.nBars), {});
            std::vector<float> rmsRaw((size_t)juce::jmax(0, out.nBars), 0.0f), onsetRaw((size_t)juce::jmax(0, out.nBars), 0.0f);
            float maxRms = 1.0e-9f, maxOnset = 1.0e-9f;
            for (int b = 0; b < out.nBars; ++b)
            {
                const double t0 = out.beat0Sec + (double)b * 4.0 * out.beatSec;
                const double t1 = t0 + 4.0 * out.beatSec;
                const int s0 = juce::jlimit(0, total, (int)std::llround(t0 * sr));
                const int s1 = juce::jlimit(0, total, (int)std::llround(t1 * sr));
                const float r = rangeRms(stereo, s0, s1 - s0);
                const int f0 = juce::jlimit(0, frames, (int)std::floor(t0 / frameSec));
                const int f1 = juce::jlimit(0, frames, (int)std::ceil(t1 / frameSec));
                double osum = 0.0; int ocnt = 0;
                for (int f = f0; f < f1; ++f) { osum += odfNorm[(size_t)f]; ++ocnt; }
                const float o = ocnt > 0 ? (float)(osum / (double)ocnt) : 0.0f;
                rmsRaw[(size_t)b] = r; onsetRaw[(size_t)b] = o;
                maxRms = juce::jmax(maxRms, r); maxOnset = juce::jmax(maxOnset, o);
                std::array<double, 12> ch { };
                const int cf0 = juce::jlimit(0, frames - 1, f0), cf1 = juce::jlimit(1, frames, juce::jmax(f1, f0 + 1));
                for (int f = cf0; f < cf1; ++f)
                    for (int pc = 0; pc < 12; ++pc) ch[(size_t)pc] += (double)frameChroma[(size_t)f][(size_t)pc];
                double n = 0.0;
                for (double x : ch) n += x * x;
                n = std::sqrt(n);
                if (n > 1.0e-9) for (int pc = 0; pc < 12; ++pc) out.barChroma[(size_t)b][(size_t)pc] = (float)(ch[(size_t)pc] / n);
            }
            for (int b = 0; b < out.nBars; ++b)
            {
                out.barRms[(size_t)b] = rmsRaw[(size_t)b] / maxRms;
                out.barOnset[(size_t)b] = onsetRaw[(size_t)b] / maxOnset;
                out.barEnergy[(size_t)b] = 0.64f * out.barRms[(size_t)b] + 0.36f * out.barOnset[(size_t)b];
            }
        };
        rebuildBars();

        // 2.9.2：调性估计（Krumhansl-Kessler 大/小调模板 + 全曲小节 Chroma 加权）
        if (out.nBars > 0)
        {
            std::array<double, 12> global {};
            for (int b = 0; b < out.nBars; ++b)
            {
                const double w = 0.25 + (double)out.barRms[(size_t)b];
                for (int pc = 0; pc < 12; ++pc) global[(size_t)pc] += (double)out.barChroma[(size_t)b][(size_t)pc] * w;
            }
            double gn = 0.0;
            for (double x : global) gn += x * x;
            gn = std::sqrt(gn);
            if (gn > 1.0e-9) for (auto& x : global) x /= gn;
            static const double kMajorProfile[12] = { 6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88 };
            static const double kMinorProfile[12] = { 6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17 };
            auto corrWith = [&](const double* prof, int tonic) -> double
            {
                double xm = 0.0, ym = 0.0;
                for (int i = 0; i < 12; ++i) { xm += global[(size_t)i]; ym += prof[i]; }
                xm /= 12.0; ym /= 12.0;
                double num = 0.0, dx = 0.0, dy = 0.0;
                for (int i = 0; i < 12; ++i)
                {
                    const double x = global[(size_t)((tonic + i) % 12)] - xm;
                    const double y = prof[i] - ym;
                    num += x * y; dx += x * x; dy += y * y;
                }
                return num / (std::sqrt(dx * dy) + 1.0e-9);
            };
            double bestCorr = -2.0, secondCorr = -2.0;
            int bestTonic = 0; bool bestMajor = true;
            for (int tonic = 0; tonic < 12; ++tonic)
            {
                for (int mi = 0; mi < 2; ++mi)
                {
                    const double c = corrWith(mi == 0 ? kMajorProfile : kMinorProfile, tonic);
                    if (c > bestCorr) { secondCorr = bestCorr; bestCorr = c; bestTonic = tonic; bestMajor = (mi == 0); }
                    else if (c > secondCorr) secondCorr = c;
                }
            }
            out.keyTonic = bestTonic;
            out.keyMajor = bestMajor;
            out.keyConfidence = (float)juce::jlimit(0.0, 1.0, (bestCorr - secondCorr) * 4.0 + juce::jmax(0.0, bestCorr) * 0.35);
        }
    }

    // =====================================================================
    //  节奏感强度分析（只依赖鼓组/全曲频谱通量，不依赖原曲是否“炸”）
    // =====================================================================
    struct RhythmAnalysis
    {
        float score = 0.0f;          // 综合节奏感 0..1
        float beatCoverage = 0.0f;   // 拍点被有效击中的比例
        float gridAlignment = 0.0f;  // 瞬态与 1/16 网格对齐度
        float pulseClarity = 0.0f;   // 1 拍 / 2 拍脉冲自相关清晰度
        float contrast = 0.0f;       // 强弱对比度
        float kickPerBeat = 0.0f;    // 每拍低频击打密度
        int beatCount = 0;
        int onsetCount = 0;
        bool strong() const { return score >= 0.56f; }
    };

    static RhythmAnalysis analyzeRhythmStrength(const juce::AudioBuffer<float>& drums, const BeatAnalysis& a, double sr)
    {
        RhythmAnalysis r;
        const int total = drums.getNumSamples();
        if (total < (int)(4.0 * sr) || sr <= 0.0 || a.nBars < 2)
            return r;
        const auto mono = NeuralProcessor::toMono(drums);
        const float* monoPtr = mono.getReadPointer(0);
        const int fftSize = 1024, hop = 256, half = fftSize / 2;
        juce::dsp::FFT fft(10);
        std::vector<float> window((size_t)fftSize);
        for (int i = 0; i < fftSize; ++i) window[(size_t)i] = 0.5f - 0.5f * (float)std::cos(2.0 * kPi * i / (fftSize - 1));
        const int frames = juce::jmax(0, (total - fftSize) / hop + 1);
        if (frames < 32) return r;
        std::vector<float> fftData((size_t)fftSize * 2, 0.0f);
        std::vector<float> prevMag((size_t)half + 1, 0.0f);
        std::vector<float> env((size_t)frames, 0.0f), lowEnv((size_t)frames, 0.0f);
        for (int f = 0; f < frames; ++f)
        {
            std::fill(fftData.begin(), fftData.end(), 0.0f);
            const int s0 = f * hop;
            for (int i = 0; i < fftSize; ++i) fftData[(size_t)i] = monoPtr[s0 + i] * window[(size_t)i];
            fft.performFrequencyOnlyForwardTransform(fftData.data());
            float flux = 0.0f, lowFlux = 0.0f;
            const int maxBin = juce::jmin(235, half);
            for (int b = 2; b < maxBin; ++b)
            {
                const float mag = std::log1p(juce::jmax(0.0f, fftData[(size_t)b]));
                const float d = juce::jmax(0.0f, mag - prevMag[(size_t)b]);
                flux += d * (b < 26 ? 1.25f : 1.0f);
                if (b < 26) lowFlux += d;
                prevMag[(size_t)b] = mag;
            }
            env[(size_t)f] = flux;
            lowEnv[(size_t)f] = lowFlux;
        }
        auto normalizeFlux = [&](std::vector<float>& v)
        {
            std::vector<float> out((size_t)frames, 0.0f);
            double power = 0.0;
            for (int f = 0; f < frames; ++f)
            {
                const int lo = juce::jmax(0, f - 10), hi = juce::jmin(frames - 1, f + 10);
                double mean = 0.0;
                for (int k = lo; k <= hi; ++k) mean += v[(size_t)k];
                mean /= (double)juce::jmax(1, hi - lo + 1);
                const float x = juce::jmax(0.0f, v[(size_t)f] - (float)mean);
                out[(size_t)f] = x;
                power += (double)x * x;
            }
            const float inv = (float)(1.0 / (std::sqrt(power / (double)juce::jmax(1, frames)) + 1.0e-9));
            for (auto& x : out) x *= inv;
            v.swap(out);
        };
        normalizeFlux(env);
        normalizeFlux(lowEnv);
        const double frameSec = (double)hop / sr;

        // 局部峰值（瞬态）
        std::vector<int> peakIdx;
        std::vector<float> peakStrength;
        {
            std::vector<float> sorted = env;
            std::sort(sorted.begin(), sorted.end());
            const float p50 = sorted[(size_t)juce::jlimit(0, frames - 1, (int)(frames * 0.50f))];
            const float p90 = sorted[(size_t)juce::jlimit(0, frames - 1, (int)(frames * 0.90f))];
            const float threshold = juce::jmax(0.30f, p50 + 0.55f * (p90 - p50));
            int last = -100;
            for (int f = 1; f < frames - 1; ++f)
            {
                if (env[(size_t)f] > env[(size_t)f - 1] && env[(size_t)f] >= env[(size_t)f + 1] && env[(size_t)f] >= threshold)
                {
                    if (f - last < 4)
                    {
                        if (!peakStrength.empty() && env[(size_t)f] > peakStrength.back())
                        {
                            peakStrength.back() = env[(size_t)f];
                            peakIdx.back() = f;
                        }
                    }
                    else
                    {
                        peakIdx.push_back(f);
                        peakStrength.push_back(env[(size_t)f]);
                    }
                    last = f;
                }
            }
        }
        r.onsetCount = (int)peakIdx.size();
        if (r.onsetCount < 4)
            return r;

        // 拍点覆盖率：每拍 ±70ms 内是否有足够强的瞬态
        std::vector<float> beatPeak, lowBeatPeak;
        const double beatSec = juce::jmax(0.2, a.beatSec);
        double t = a.beat0Sec;
        while (t < 0.0) t += beatSec;
        for (; t < (double)total / sr; t += beatSec)
        {
            const int f0 = juce::jlimit(0, frames - 1, (int)std::floor((t - 0.07) / frameSec));
            const int f1 = juce::jlimit(0, frames - 1, (int)std::ceil((t + 0.07) / frameSec));
            float mx = 0.0f, lowMx = 0.0f;
            for (int f = f0; f <= f1; ++f)
            {
                mx = juce::jmax(mx, env[(size_t)f]);
                lowMx = juce::jmax(lowMx, lowEnv[(size_t)f]);
            }
            beatPeak.push_back(mx);
            lowBeatPeak.push_back(lowMx);
        }
        r.beatCount = (int)beatPeak.size();
        if (r.beatCount < 4)
            return r;
        auto percentile = [](std::vector<float> v, float p) -> float
        {
            if (v.empty()) return 0.0f;
            std::sort(v.begin(), v.end());
            return v[(size_t)juce::jlimit(0, (int)v.size() - 1, (int)((v.size() - 1) * p))];
        };
        const float beatP70 = juce::jmax(0.2f, percentile(beatPeak, 0.70f));
        int covered = 0, lowCovered = 0;
        const float lowP70 = juce::jmax(0.2f, percentile(lowBeatPeak, 0.70f));
        for (int i = 0; i < r.beatCount; ++i)
        {
            if (beatPeak[(size_t)i] >= juce::jmax(0.35f, 0.42f * beatP70)) ++covered;
            if (lowBeatPeak[(size_t)i] >= juce::jmax(0.30f, 0.42f * lowP70)) ++lowCovered;
        }
        r.beatCoverage = (float)covered / (float)r.beatCount;
        r.kickPerBeat = (float)lowCovered / (float)r.beatCount;

        // 16 分音符网格对齐度
        const double grid = beatSec * 0.25;
        float wsum = 0.0f, asum = 0.0f;
        const float strCut = percentile(peakStrength, 0.35f);
        for (size_t i = 0; i < peakIdx.size(); ++i)
        {
            if (peakStrength[i] < strCut) continue;
            const double timeSec = (double)peakIdx[i] * frameSec;
            const double pos = timeSec / grid;
            const double dist = std::abs(pos - std::round(pos));
            const float align = (float)std::exp(-(dist * dist) / (0.22 * 0.22));
            wsum += peakStrength[i];
            asum += peakStrength[i] * align;
        }
        r.gridAlignment = wsum > 1.0e-6f ? juce::jlimit(0.0f, 1.0f, asum / wsum) : 0.0f;

        // 脉冲自相关（1 拍 / 2 拍）
        auto corrAtLag = [&](double lagSec) -> float
        {
            const double lag = lagSec / frameSec;
            if (lag < 1.0 || lag >= (double)(frames - 2)) return 0.0f;
            std::vector<float> a0, b0;
            a0.reserve((size_t)frames);
            b0.reserve((size_t)frames);
            for (int f = 0; f + (int)std::ceil(lag) + 1 < frames; ++f)
            {
                const double fp = (double)f + lag;
                const int i0 = (int)std::floor(fp);
                const float frac = (float)(fp - i0);
                const float x = env[(size_t)i0] * (1.0f - frac) + env[(size_t)i0 + 1] * frac;
                a0.push_back(env[(size_t)f]);
                b0.push_back(x);
            }
            if (a0.size() < 16) return 0.0f;
            double ma = 0.0, mb = 0.0;
            for (size_t i = 0; i < a0.size(); ++i) { ma += a0[i]; mb += b0[i]; }
            ma /= (double)a0.size(); mb /= (double)b0.size();
            double num = 0.0, da = 0.0, db = 0.0;
            for (size_t i = 0; i < a0.size(); ++i)
            {
                const double xa = a0[i] - ma, xb = b0[i] - mb;
                num += xa * xb; da += xa * xa; db += xb * xb;
            }
            const double den = std::sqrt(da * db) + 1.0e-12;
            return (float)juce::jlimit(0.0, 1.0, num / den);
        };
        const float c1 = corrAtLag(beatSec);
        const float c2 = corrAtLag(beatSec * 2.0);
        const float ch = corrAtLag(beatSec * 0.5);
        r.pulseClarity = juce::jlimit(0.0f, 1.0f, 0.50f * c1 + 0.38f * c2 + 0.12f * ch);

        // 强弱对比度（峰值 p90 / p50，较均匀的轻鼓点得分低）
        const float s90 = percentile(peakStrength, 0.90f);
        const float s50 = juce::jmax(0.05f, percentile(peakStrength, 0.50f));
        const float ratio = s90 / s50;
        r.contrast = juce::jlimit(0.0f, 1.0f, (ratio - 0.9f) / 1.4f);

        r.score = juce::jlimit(0.0f, 1.0f,
            0.32f * r.beatCoverage + 0.30f * r.gridAlignment + 0.28f * r.pulseClarity + 0.10f * r.contrast);
        return r;
    }

    // =====================================================================
    //  日志 / 进度事件
    // =====================================================================
    struct Emitter
    {
        std::function<void(const RemixEvent&)> cb;
        std::vector<juce::String> lines;
        double t0 = 0.0;
        double startTimeStamp = 0.0;

        Emitter() : t0(juce::Time::getMillisecondCounterHiRes() * 0.001), startTimeStamp(juce::Time::getCurrentTime().toMilliseconds() * 0.001) {}

        void progress(int step, int stepCount, float stepP, float overall, const juce::String& title, const juce::String& detail, int level = 0, bool addLog = false, const juce::String& customLine = {})
        {
            const double elapsed = juce::Time::getMillisecondCounterHiRes() * 0.001 - t0;
            RemixEvent e;
            e.step = step; e.stepCount = stepCount;
            e.stepProgress = juce::jlimit(0.0f, 1.0f, stepP);
            e.overallProgress = juce::jlimit(0.0f, 1.0f, overall);
            e.title = title; e.detail = detail; e.level = level; e.elapsedSec = elapsed;
            if (addLog)
            {
                const juce::String stamp = juce::Time::getCurrentTime().formatted("%H:%M:%S");
                const juce::String mark = level == 1 ? juce::String::fromUTF8("✓") : (level == 2 ? juce::String::fromUTF8("!") : juce::String::fromUTF8("▸"));
                e.logLine = "[" + stamp + "] " + mark + " " + (customLine.isNotEmpty() ? customLine : detail);
                lines.push_back(e.logLine);
            }
            if (cb) cb(e);
        }
    };

    // =====================================================================
    //  工程轨道定义 / 渲染
    // =====================================================================
    struct OutTrack
    {
        juce::String name;
        juce::String role;
        juce::String color;
        float volume = 0.8f;
        bool muted = false;
        juce::AudioBuffer<float> buf;
    };
    enum TrackIndex { kRef = 0, kVocal = 1, kVocalAir = 2, kDrums = 3, kBass = 4, kOther = 5, kAiDrums = 6, kFx = 7, kTrackCount = 8 };

    struct ClipSpec
    {
        int trackIndex = 0;
        juce::String name;
        double startBeats = 0.0, lengthBeats = 0.0;
        double offsetSec = 0.0, durationSec = 0.0;
    };

    static double windowMean(const std::vector<float>& v, int start, int len)
    {
        if (len <= 0 || start < 0 || start + len > (int)v.size()) return 0.0;
        double s = 0.0;
        for (int i = 0; i < len; ++i) s += v[(size_t)(start + i)];
        return s / (double)len;
    }

    static juce::String fmtDuration(double sec)
    {
        const int total = juce::jmax(0, (int)std::llround(sec));
        return juce::String(total / 60) + ":" + juce::String(total % 60).paddedLeft('0', 2);
    }

    // =====================================================================
    //  AI 鼓组重写：按段落生成整套架子鼓鼓组（Kick / Clap / Snare / Hat）
    // =====================================================================
    static void renderSynthKitSection(juce::AudioBuffer<float>& dst, int start, int n, double beatSec, double sr,
                                      const juce::String& sectionType, const juce::String& preset,
                                      float drumScale, float gainStart, float gainEnd, juce::uint32 seed)
    {
        if (n <= 0 || beatSec <= 0.0 || sectionType == "ethereal") return;
        const bool halfTime = (beatSec > 0.60) || (preset == "ethereal");
        const double beatSamples = beatSec * sr;
        const int totalBeats = juce::jmax(1, (int)std::floor((double)n / beatSamples + 0.001));
        auto posAt = [&](double beat) -> int { return start + (int)std::llround(beat * beatSamples); };
        auto gainAt = [&](double beat) -> float
        {
            const float frac = (float)juce::jlimit(0.0, 1.0, beat / (double)juce::jmax(1, totalBeats));
            return gainStart + (gainEnd - gainStart) * frac;
        };
        // 阶段 3：确定性人性化（微时序/力度抖动 + 16 分 swing），不依赖随机数种子以外状态，保证每次生成一致。
        auto hash01 = [](juce::uint32 x) -> float
        {
            x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
            return (float)(x & 0xffffffu) / 16777216.0f;
        };
        auto humTime = [&](int p, juce::uint32 hs, double maxMs) -> int
        {
            const float r = hash01(hs * 2654435761u + 0x9e3779b9u) * 2.0f - 1.0f;
            const int q = p + (int)std::llround((double)r * maxMs * 0.001 * sr);
            return juce::jlimit(start, start + juce::jmax(1, n) - 1, q);
        };
        auto humGain = [&](juce::uint32 hs, float spread) -> float
        {
            return 1.0f - 0.5f * spread + spread * hash01(hs ^ 0x5bd1e995u);
        };
        const double swingBeats = beatSec > 0.58 ? 0.018 : 0.030; // 慢歌更紧、常规速度带一点 16 分律动
        const float sc = drumScale;
        for (int b = 0; b < totalBeats; ++b)
        {
            const double frac = (double)b / (double)totalBeats;
            const float gEnv = gainAt((double)b);
            const int barBeat = b % 4;
            const int barIdx = b / 4;
            const bool barStart = (barBeat == 0);
            const int pos = posAt((double)b);
            const int posHalf = posAt((double)b + 0.5);
            const int posQ1 = posAt((double)b + 0.25 + swingBeats);
            const int posQ3 = posAt((double)b + 0.75 + swingBeats);
            const int hPos = humTime(pos, seed + (juce::uint32)b * 17u + 90u, 2.0);
            const int hHalf = humTime(posHalf, seed + (juce::uint32)b * 17u + 91u, 2.5);
            const int hQ1 = humTime(posQ1, seed + (juce::uint32)b * 17u + 92u, 2.5);
            const int hQ3 = humTime(posQ3, seed + (juce::uint32)b * 17u + 93u, 2.5);
            const juce::uint32 s = seed + (juce::uint32)b * 17u;

            if (sectionType == "intro")
            {
                if (b == 0 || (frac > 0.34 && (!halfTime || (b % 2 == 0))))
                    addKick(dst, hPos, sr, (b == 0 ? 0.28f : 0.20f) * sc * gEnv * humGain(s + 101u, 0.04f), s + 1);
                if (frac > 0.42)
                {
                    addHat(dst, hPos, sr, 0.030f * gEnv * humGain(s + 102u, 0.08f), false, s + 2);
                    addHat(dst, hHalf, sr, 0.040f * gEnv * humGain(s + 103u, 0.08f), barBeat == 3, s + 3);
                    if (frac > 0.68 && !halfTime)
                    {
                        addHat(dst, hQ1, sr, 0.014f * gEnv, false, s + 8);
                        addHat(dst, hQ3, sr, 0.018f * gEnv, false, s + 9);
                    }
                }
                continue;
            }
            if (sectionType == "groove")
            {
                const bool kickHere = halfTime ? (b % 2 == 0) : true;
                if (kickHere)
                    addKick(dst, hPos, sr, 0.34f * sc * gEnv * (barStart ? 1.06f : 1.0f) * humGain(s + 101u, 0.05f), s + 1);
                const bool clapHere = halfTime ? (barBeat == 2) : (barBeat == 1 || barBeat == 3);
                if (clapHere)
                {
                    addClap(dst, humTime(pos, s + 105u, 2.0), sr, 0.23f * sc * gEnv * humGain(s + 102u, 0.05f), s + 2);
                    addSnare(dst, humTime(pos, s + 106u, 2.0), sr, 0.09f * sc * gEnv, s + 3);
                }
                addHat(dst, hPos, sr, 0.045f * gEnv * humGain(s + 103u, 0.10f), false, s + 4);
                addHat(dst, hHalf, sr, (barBeat == 3 ? 0.070f : 0.050f) * gEnv * humGain(s + 104u, 0.10f), barBeat == 3, s + 5);
                addHat(dst, hQ1, sr, 0.018f * gEnv * humGain(s + 105u, 0.12f), false, s + 6);
                addHat(dst, hQ3, sr, 0.022f * gEnv * humGain(s + 106u, 0.12f), false, s + 7);
                // 轻 ghost snare：给律动一点人的“肘部”摆动，而不是完全机械的电子鼓
                if (!halfTime && barBeat == 3 && (barIdx % 2 == 1))
                    addSnare(dst, humTime(posAt((double)b + 0.625), s + 107u, 2.0), sr, 0.045f * sc * gEnv, s + 8);
                continue;
            }
            if (sectionType == "build")
            {
                const bool firstHalf = frac < 0.5;
                const bool kickHere = halfTime ? (b % 2 == 0) : true;
                if (kickHere)
                    addKick(dst, hPos, sr, (firstHalf ? 0.26f : 0.37f) * sc * gEnv * humGain(s + 101u, 0.05f), s + 1);
                addHat(dst, hPos, sr, (firstHalf ? 0.032f : 0.050f) * gEnv * humGain(s + 102u, 0.10f), false, s + 2);
                addHat(dst, hHalf, sr, (barBeat == 3 ? 0.065f : 0.045f) * gEnv * humGain(s + 103u, 0.10f), barBeat == 3, s + 3);
                if (!firstHalf)
                {
                    addHat(dst, hQ1, sr, 0.018f * gEnv * humGain(s + 104u, 0.12f), false, s + 6);
                    addHat(dst, hQ3, sr, 0.022f * gEnv * humGain(s + 105u, 0.12f), false, s + 7);
                    if ((halfTime && barBeat == 2) || (!halfTime && (barBeat == 1 || barBeat == 3)))
                    {
                        addClap(dst, humTime(pos, s + 106u, 2.0), sr, 0.17f * sc * gEnv * humGain(s + 107u, 0.05f), s + 4);
                        addSnare(dst, humTime(pos, s + 108u, 2.0), sr, 0.08f * sc * gEnv, s + 5);
                    }
                }
                continue;
            }
            if (sectionType == "drop")
            {
                const bool kickHere = halfTime ? (b % 2 == 0) : true;
                if (kickHere)
                    addKick(dst, hPos, sr, 0.40f * sc * gEnv * (barStart ? 1.05f : 1.0f) * humGain(s + 101u, 0.04f), s + 1);
                const bool clapHere = halfTime ? (barBeat == 2) : (barBeat == 1 || barBeat == 3);
                if (clapHere)
                {
                    addClap(dst, humTime(pos, s + 105u, 2.0), sr, 0.27f * sc * gEnv * humGain(s + 102u, 0.04f), s + 2);
                    addSnare(dst, humTime(pos, s + 106u, 2.0), sr, 0.11f * sc * gEnv, s + 3);
                }
                addHat(dst, hPos, sr, 0.050f * gEnv * humGain(s + 103u, 0.10f), false, s + 4);
                addHat(dst, hHalf, sr, (b % 2 == 1 ? 0.085f : 0.060f) * gEnv * humGain(s + 104u, 0.10f), b % 2 == 1, s + 5);
                addHat(dst, hQ1, sr, 0.022f * gEnv * humGain(s + 105u, 0.12f), false, s + 6);
                addHat(dst, hQ3, sr, 0.026f * gEnv * humGain(s + 106u, 0.12f), false, s + 7);
                if (!halfTime && barBeat == 2 && (barIdx % 2 == 0))
                    addSnare(dst, humTime(posAt((double)b + 0.75), s + 107u, 2.0), sr, 0.045f * sc * gEnv, s + 8);
                // 每 4 小节一个短鼓 fill（16 分渐强），让 Drop 的乐句尾部有推进感而不是平铺直叙
                if (barBeat == 3 && (barIdx % 4 == 3))
                {
                    for (int k = 0; k < 4; ++k)
                    {
                        const int fp = humTime(posAt((double)b + 0.5 + 0.125 * k), s + 120u + (juce::uint32)k, 1.5);
                        addSnare(dst, fp, sr, (0.075f + 0.045f * k) * sc * gEnv, s + 121u + (juce::uint32)k);
                    }
                }
                // 每 4 小节轻 crash 点题
                if (barBeat == 0 && barIdx > 0 && (barIdx % 4 == 0))
                    addCrash(dst, humTime(pos, s + 140u, 1.0), sr, 0.10f * sc * gEnv, s + 141u, 0.75, 6.2);
                continue;
            }
            if (sectionType == "outro")
            {
                if (frac < 0.62 && barStart)
                    addKick(dst, hPos, sr, 0.28f * sc * gEnv * humGain(s + 101u, 0.05f), s + 1);
                if (frac < 0.78)
                {
                    addHat(dst, hPos, sr, 0.032f * gEnv * humGain(s + 102u, 0.10f), false, s + 2);
                    addHat(dst, hHalf, sr, 0.040f * gEnv * humGain(s + 103u, 0.10f), false, s + 3);
                    if (!halfTime && frac < 0.55)
                    {
                        addHat(dst, hQ1, sr, 0.014f * gEnv, false, s + 6);
                        addHat(dst, hQ3, sr, 0.018f * gEnv, false, s + 7);
                    }
                }
                if (frac < 0.5 && ((halfTime && barBeat == 2) || (!halfTime && (barBeat == 1 || barBeat == 3))))
                {
                    addClap(dst, humTime(pos, s + 105u, 2.0), sr, 0.14f * sc * gEnv, s + 4);
                    addSnare(dst, humTime(pos, s + 106u, 2.0), sr, 0.07f * sc * gEnv, s + 5);
                }
            }
        }
        if (sectionType == "build")
        {
            const int rollLen = juce::jmin(n, (int)(beatSamples * 2.0));
            if (rollLen > 16)
                addSnareRoll(dst, start + n - rollLen, rollLen, beatSec, sr, 0.12f * sc, 0.32f * sc, seed + 31);
        }
        if (sectionType == "outro")
            addCrash(dst, start, sr, 0.10f * sc, seed + 151, 1.2, 5.4);
    }

    // =====================================================================
    //  分段响度 / 侧链 / 总线压缩 / 限幅
    // =====================================================================
    struct MixSectionRange
    {
        juce::String name;
        juce::String type;
        int startSample = 0;
        int endSample = 0;
        bool secondDrop = false;
    };

    struct SectionLoudnessMetric
    {
        juce::String name;
        juce::String type;
        float rawLufs = -120.0f;
        float lufsAfter = -120.0f;
        float peakDb = -120.0f;
        float trimStartDb = 0.0f;
        float trimEndDb = 0.0f;
    };

    struct MasterMixResult
    {
        float compMaxGrDb = 0.0f;
        float limMaxGrDb = 0.0f;
        float finalPeakDb = -120.0f;
        float finalRmsDb = -120.0f;
        float finalLufs = -120.0f;
        float sidechainDepthDb = 0.0f;
        int vocalBoundarySmoothCount = 0;
        int vocalBreathSafeCount = 0, vocalRepairCount = 0;
        std::vector<SectionLoudnessMetric> sections;
    };

    static float dbToGain(float db) { return std::pow(10.0f, db * 0.05f); }
    static float gainToDb(float g) { return 20.0f * std::log10(juce::jmax(1.0e-6f, g)); }

    static float measureSectionLufs(const std::array<OutTrack, kTrackCount>& tr, int start, int len, double sr)
    {
        if (len <= 0) return -120.0f;
        std::vector<float> accL((size_t)len, 0.0f), accR((size_t)len, 0.0f);
        bool any = false;
        for (int i = 1; i < kTrackCount; ++i)
        {
            const auto& buf = tr[(size_t)i].buf;
            const int bn = buf.getNumSamples();
            if (bn <= 0 || start >= bn || tr[(size_t)i].volume <= 0.0f) continue;
            const int n = juce::jmin(len, bn - start);
            const int chs = buf.getNumChannels();
            const float vol = tr[(size_t)i].volume;
            RBJ shelf[2], hp[2];
            for (int c = 0; c < 2; ++c)
            {
                shelf[c].setHighShelf(sr, 1681.0, 4.0, 0.7071);
                hp[c].setHighPass(sr, 38.0, 0.5);
            }
            const float* pL = buf.getReadPointer(0) + start;
            const float* pR = buf.getReadPointer(chs > 1 ? 1 : 0) + start;
            for (int k = 0; k < n; ++k)
            {
                float l = hp[0].process(0, shelf[0].process(0, pL[k])) * vol;
                float r = hp[1].process(1, shelf[1].process(1, pR[k])) * vol;
                accL[(size_t)k] += l;
                accR[(size_t)k] += r;
            }
            any = true;
        }
        if (!any) return -120.0f;
        double sum = 0.0;
        for (int k = 0; k < len; ++k) sum += (double)accL[(size_t)k] * accL[(size_t)k] + (double)accR[(size_t)k] * accR[(size_t)k];
        const double ms = sum / (double)(len * 2);
        if (ms < 1.0e-12) return -120.0f;
        return (float)(-0.691 + 10.0 * std::log10(ms));
    }

    static void mixDownTracks(const std::array<OutTrack, kTrackCount>& tr, std::vector<float>& outL, std::vector<float>& outR, int totalSamples)
    {
        outL.assign((size_t)totalSamples, 0.0f);
        outR.assign((size_t)totalSamples, 0.0f);
        for (int i = 1; i < kTrackCount; ++i)
        {
            const auto& buf = tr[(size_t)i].buf;
            const int bn = juce::jmin(totalSamples, buf.getNumSamples());
            if (bn <= 0 || tr[(size_t)i].volume <= 0.0f) continue;
            const float vol = tr[(size_t)i].volume;
            const float* pL = buf.getReadPointer(0);
            const float* pR = buf.getReadPointer(buf.getNumChannels() > 1 ? 1 : 0);
            for (int n = 0; n < bn; ++n)
            {
                outL[(size_t)n] += pL[n] * vol;
                outR[(size_t)n] += pR[n] * vol;
            }
        }
    }

    static MasterMixResult finalizeMixMaster(std::array<OutTrack, kTrackCount>& tr,
                                             const std::vector<MixSectionRange>& ranges,
                                             int totalSamples, double sr,
                                             float sidechainDepth, float limiterCeiling,
                                             const std::vector<char>& entryCutSafe = {})
    {
        MasterMixResult mr;
        if (totalSamples <= 0 || ranges.empty())
            return mr;
        const int N = totalSamples;

        // 1) 记录干声分段响度 + 定义分段响度对齐（真正施加放在侧链/总线压缩之后）
        auto targetForRange = [](const MixSectionRange& rg, float& targetStart, float& targetEnd)
        {
            targetStart = targetEnd = -16.0f;
            if (rg.type == "intro") { targetStart = -23.0f; targetEnd = -19.0f; }
            else if (rg.type == "groove") { targetStart = targetEnd = -17.2f; }
            else if (rg.type == "build") { targetStart = -16.2f; targetEnd = -11.8f; }
            else if (rg.type == "drop") { targetStart = targetEnd = rg.secondDrop ? -10.8f : -11.2f; }
            else if (rg.type == "ethereal") { targetStart = -19.5f; targetEnd = -20.5f; }
            else if (rg.type == "outro") { targetStart = -12.0f; targetEnd = -42.0f; }
        };
        std::vector<float> autoDb((size_t)N, 0.0f);
        mr.sections.resize(ranges.size());
        for (size_t ri = 0; ri < ranges.size(); ++ri)
        {
            const auto& rg = ranges[ri];
            const int s0 = juce::jlimit(0, N, rg.startSample);
            const int s1 = juce::jlimit(0, N, rg.endSample);
            SectionLoudnessMetric met;
            met.name = rg.name; met.type = rg.type;
            met.rawLufs = measureSectionLufs(tr, s0, s1 - s0, sr);
            mr.sections[ri] = met;
        }
        auto applySectionLoudnessTargets = [&](bool updateMetricTrims)
        {
            std::fill(autoDb.begin(), autoDb.end(), 0.0f);
            for (size_t ri = 0; ri < ranges.size(); ++ri)
            {
                const auto& rg = ranges[ri];
                const int s0 = juce::jlimit(0, N, rg.startSample);
                const int s1 = juce::jlimit(0, N, rg.endSample);
                const int len = s1 - s0;
                const float currentLufs = measureSectionLufs(tr, s0, len, sr);
                float targetStart = -16.0f, targetEnd = -16.0f;
                targetForRange(rg, targetStart, targetEnd);
                float trimStartDb = 0.0f, trimEndDb = 0.0f;
                if (currentLufs > -70.0f && len > 0)
                {
                    if (rg.type == "outro")
                    {
                        // Outro 的渲染阶段已经内置了 62% 渐弱；这里用整段平均目标做统一修正，
                        // 不再用「起点 -12 / 终点 -42」的线性增益斜坡把前半段反推高 8 dB。
                        const float avgTarget = 0.5f * (targetStart + targetEnd);
                        trimStartDb = trimEndDb = juce::jlimit(-20.0f, 20.0f, avgTarget - currentLufs);
                        for (int n = s0; n < s1; ++n) autoDb[(size_t)n] = trimStartDb;
                    }
                    else
                    {
                        trimStartDb = juce::jlimit(-20.0f, 20.0f, targetStart - currentLufs);
                        trimEndDb = juce::jlimit(-20.0f, 20.0f, targetEnd - currentLufs);
                        for (int n = s0; n < s1; ++n)
                        {
                            const float frac = len > 1 ? (float)(n - s0) / (float)(len - 1) : 0.0f;
                            autoDb[(size_t)n] = trimStartDb + (trimEndDb - trimStartDb) * frac;
                        }
                    }
                }
                if (updateMetricTrims)
                {
                    mr.sections[ri].trimStartDb = trimStartDb;
                    mr.sections[ri].trimEndDb = trimEndDb;
                }
            }
            // 段落交界增益平滑：把相邻段落的响度修正差在边界两侧展开（替代原来 4ms 台阶），
            // 避免类似「空灵段湿尾音跨入 Build 时被下一段响度增益瞬间推高」的人声突响。
            for (size_t ri = 0; ri + 1 < ranges.size(); ++ri)
            {
                const int B = juce::jlimit(1, N - 1, ranges[ri].endSample);
                const auto& aT = ranges[ri].type;
                const auto& bT = ranges[ri + 1].type;
                double preSec = 0.14, postSec = 0.18;
                // 2.9.1：段落响度修正差在边界两侧做更平缓的等响度过渡，避免段首/段尾电平台阶
                if (bT == "drop") { preSec = 0.10; postSec = 0.16; }
                else if (aT == "intro" && bT == "groove") { preSec = 0.24; postSec = 0.34; }
                else if (aT == "ethereal" && bT == "build") { preSec = 0.32; postSec = 0.46; }
                else if (aT == "drop" && bT == "ethereal") { preSec = 0.24; postSec = 0.40; }
                else if (aT == "drop" && bT == "outro") { preSec = 0.26; postSec = 0.42; }
                else if (bT == "build") { preSec = 0.20; postSec = 0.26; }
                else if (bT == "outro") { preSec = 0.20; postSec = 0.30; }
                const int pre = (int)std::llround(preSec * sr);
                const int post = (int)std::llround(postSec * sr);
                const int w0 = juce::jmax(0, B - pre);
                const int w1 = juce::jmin(N, B + post);
                const int W = w1 - w0;
                if (W <= 2) continue;
                const float gL = autoDb[(size_t)w0];
                const float gR = autoDb[(size_t)(w1 - 1)];
                if (std::abs(gR - gL) < 0.05f) continue;
                for (int k = 1; k < W - 1; ++k)
                {
                    const float s = smoothStep((float)k / (float)(W - 1));
                    autoDb[(size_t)(w0 + k)] = gL + (gR - gL) * s;
                }
            }
            const float a = (float)(1.0 - std::exp(-1.0 / (0.004 * sr)));
            float cur = autoDb[0];
            for (int n = 1; n < N; ++n) { cur += a * (autoDb[(size_t)n] - cur); autoDb[(size_t)n] = cur; }
            cur = autoDb[(size_t)(N - 1)];
            for (int n = N - 2; n >= 0; --n) { cur += a * (autoDb[(size_t)n] - cur); autoDb[(size_t)n] = cur; }
            for (int i = 1; i < kTrackCount; ++i)
            {
                auto& buf = tr[(size_t)i].buf;
                const int bn = juce::jmin(N, buf.getNumSamples());
                for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                {
                    float* p = buf.getWritePointer(ch);
                    for (int n = 0; n < bn; ++n) p[n] *= dbToGain(autoDb[(size_t)n]);
                }
            }
        };

        // 2) 侧链闪避：由鼓组低频触发，压低贝斯 / 伴奏
        mr.sidechainDepthDb = 20.0f * std::log10(juce::jmax(0.01f, 1.0f - sidechainDepth));
        {
            const auto& drum = tr[kDrums].buf;
            const int dn = juce::jmin(N, drum.getNumSamples());
            if (dn > 0 && sidechainDepth > 0.01f)
            {
                std::vector<float> env((size_t)N, 0.0f);
                RBJ lp; lp.setLowPass(sr, 140.0, 0.7071);
                const float attack = (float)(1.0 - std::exp(-1.0 / (0.004 * sr)));
                const float release = (float)(1.0 - std::exp(-1.0 / (0.12 * sr)));
                float e = 0.0f, maxE = 0.0f;
                const float* dL = drum.getReadPointer(0);
                const float* dR = drum.getReadPointer(drum.getNumChannels() > 1 ? 1 : 0);
                for (int n = 0; n < dn; ++n)
                {
                    const float x = 0.5f * (dL[n] + dR[n]);
                    const float y = std::abs(lp.process(0, x));
                    e += (y > e ? attack : release) * (y - e);
                    env[(size_t)n] = e;
                    maxE = juce::jmax(maxE, e);
                }
                if (maxE > 1.0e-4f)
                {
                    const float norm = 1.0f / (0.90f * maxE);
                    for (int ti : { kBass, kOther })
                    {
                        auto& buf = tr[(size_t)ti].buf;
                        const int bn = juce::jmin(N, buf.getNumSamples());
                        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                        {
                            float* p = buf.getWritePointer(ch);
                            for (int n = 0; n < bn; ++n)
                            {
                                const float duck = 1.0f - sidechainDepth * juce::jlimit(0.0f, 1.0f, env[(size_t)n] * norm);
                                p[n] *= duck;
                            }
                        }
                    }
                }
            }
        }

        // 3) 总线压缩（软拐点 1.6:1，温和粘合）+ 分段响度对齐 + 4) 前视峰值限幅
        std::vector<float> mixL, mixR;
        mixDownTracks(tr, mixL, mixR, N);
        std::vector<float> compGain((size_t)N, 1.0f);
        {
            const float thresholdDb = -9.0f;
            const float ratio = 1.6f;
            const float kneeDb = 6.0f;
            const float attack = (float)(1.0 - std::exp(-1.0 / (0.020 * sr)));
            const float release = (float)(1.0 - std::exp(-1.0 / (0.25 * sr)));
            float env = 0.0f;
            float minGrDb = 0.0f;
            for (int n = 0; n < N; ++n)
            {
                const float peak = juce::jmax(std::abs(mixL[(size_t)n]), std::abs(mixR[(size_t)n]));
                env += (peak > env ? attack : release) * (peak - env);
                const float envDb = gainToDb(env + 1.0e-9f);
                const float over = envDb - thresholdDb;
                float grDb = 0.0f;
                if (over <= -kneeDb * 0.5f) grDb = 0.0f;
                else if (over >= kneeDb * 0.5f) grDb = -over * (1.0f - 1.0f / ratio);
                else
                {
                    const float x = over + kneeDb * 0.5f;
                    grDb = -(1.0f - 1.0f / ratio) * (x * x) / (2.0f * kneeDb);
                }
                compGain[(size_t)n] = dbToGain(grDb);
                minGrDb = juce::jmin(minGrDb, grDb);
            }
            mr.compMaxGrDb = minGrDb;
        }
        for (int i = 1; i < kTrackCount; ++i)
        {
            auto& buf = tr[(size_t)i].buf;
            const int bn = juce::jmin(N, buf.getNumSamples());
            for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            {
                float* p = buf.getWritePointer(ch);
                for (int n = 0; n < bn; ++n) p[n] *= compGain[(size_t)n];
            }
        }
        // 压缩后按段对齐目标 LUFS（分轨统一增益，保证分轨相加即受控）
        applySectionLoudnessTargets(true);
        mixDownTracks(tr, mixL, mixR, N);

        // 限幅器：64 采样块 + 2 块前视 + 100ms 释放（封装为可复用 pass，供限幅后响度回补再限幅）
        const int block = 64;
        const int nb = (N + block - 1) / block;
        std::vector<float> reqBlock((size_t)nb, 1.0f);
        std::vector<float> limBlock((size_t)nb, 1.0f);
        float totalLimDb = 0.0f;
        auto runLimiterPass = [&]() -> float
        {
            mixDownTracks(tr, mixL, mixR, N);
            std::fill(reqBlock.begin(), reqBlock.end(), 1.0f);
            for (int n = 0; n < N; ++n)
            {
                const int b = n / block;
                const float l = mixL[(size_t)n];
                const float r = mixR[(size_t)n];
                const float peak = juce::jmax(std::abs(l), std::abs(r));
                if (peak > limiterCeiling)
                    reqBlock[(size_t)b] = juce::jmin(reqBlock[(size_t)b], limiterCeiling / peak);
            }
            std::fill(limBlock.begin(), limBlock.end(), 1.0f);
            const float release = (float)(1.0 - std::exp(-(double)block / (0.10 * sr)));
            float cur = 1.0f, minG = 1.0f;
            for (int b = 0; b < nb; ++b)
            {
                float targetG = 1.0f;
                for (int k = 0; k < 2; ++k)
                    if (b + k < nb) targetG = juce::jmin(targetG, reqBlock[(size_t)(b + k)]);
                if (targetG < cur) cur = targetG;
                else cur += (targetG - cur) * release;
                limBlock[(size_t)b] = cur;
                minG = juce::jmin(minG, cur);
            }
            // 把限幅增益应用到所有分轨（参考轨除外）
            for (int i = 1; i < kTrackCount; ++i)
            {
                auto& buf = tr[(size_t)i].buf;
                const int bn = juce::jmin(N, buf.getNumSamples());
                for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                {
                    float* p = buf.getWritePointer(ch);
                    for (int n = 0; n < bn; ++n)
                        p[n] *= limBlock[(size_t)juce::jmin(nb - 1, n / block)];
                }
            }
            return gainToDb(minG);
        };
        totalLimDb += runLimiterPass();
        mr.limMaxGrDb = totalLimDb;

        // 最终安全修剪与指标
        mixDownTracks(tr, mixL, mixR, N);
        float peak = 0.0f;
        double sumSq = 0.0;
        for (int n = 0; n < N; ++n)
        {
            const float l = mixL[(size_t)n], r = mixR[(size_t)n];
            peak = juce::jmax(peak, juce::jmax(std::abs(l), std::abs(r)));
            sumSq += (double)l * l + (double)r * r;
        }
        if (peak > limiterCeiling && peak > 1.0e-6f)
        {
            const float trim = limiterCeiling / peak;
            for (int i = 1; i < kTrackCount; ++i)
                tr[(size_t)i].buf.applyGain(trim);
            mixDownTracks(tr, mixL, mixR, N);
            peak = 0.0f; sumSq = 0.0;
            for (int n = 0; n < N; ++n)
            {
                const float l = mixL[(size_t)n], r = mixR[(size_t)n];
                peak = juce::jmax(peak, juce::jmax(std::abs(l), std::abs(r)));
                sumSq += (double)l * l + (double)r * r;
            }
        }
        // 2.9.1：边界人声入口平滑（放在母带/分段响度/限幅之后，避免后续分段增益把平滑结果重新推高）。
        // 用与质量评估一致的“人声+空灵湿声 200ms RMS”口径，若新段比前 200ms 高出 >4.2dB，
        // 反算所需入口衰减并用 0.4–0.9s smoothStep 柔和显现，把突跳压到约 4dB 以内。
        {
            auto dbVal = [](double x) { return 20.0 * std::log10(juce::jmax(1.0e-6, x)); };
            auto busStats = [&](int startSample, int windowLen, bool withGain, float g0, int ramp, int envStart, int hold = 0) -> double
            {
                const int a = juce::jmax(0, startSample);
                const int b = juce::jmin(N, startSample + windowLen);
                if (b <= a) return 0.0;
                double sum = 0.0; int cnt = 0;
                for (int ti : { kVocal, kVocalAir })
                {
                    const auto& buf = tr[(size_t)ti].buf;
                    const int bn = juce::jmin(N, buf.getNumSamples());
                    const float vol = tr[(size_t)ti].volume;
                    if (vol <= 0.0f) continue;
                    const int e = juce::jmin(b, bn);
                    if (e <= a) continue;
                    const float* pl = buf.getReadPointer(0);
                    const float* pr = buf.getReadPointer(buf.getNumChannels() > 1 ? 1 : 0);
                    for (int n = a; n < e; ++n)
                    {
                        double g = 1.0;
                        if (withGain && n >= envStart)
                        {
                            const int k = n - envStart;
                            if (k < hold)
                                g = (double)g0;
                            else if (k - hold < ramp)
                            {
                                const float t = (float)(k - hold) / (float)juce::jmax(1, ramp - 1);
                                g = (double)(g0 + (1.0f - g0) * smoothStep(t));
                            }
                        }
                        const double l = (double)pl[n] * g, r = (double)pr[n] * g;
                        sum += (l * l + r * r) * (double)vol * vol;
                        cnt += 2;
                    }
                }
                return cnt > 0 ? std::sqrt(sum / (double)cnt) : 0.0;
            };
            const int vwMax = (int)std::llround(0.20 * sr);
            for (size_t pi = 1; pi < ranges.size(); ++pi)
            {
                const int s0 = juce::jlimit(0, N, ranges[pi].startSample);
                const int vw = juce::jmin(vwMax, juce::jmin(s0, N - s0));
                if (vw <= 16) continue;
                const double rOld = busStats(s0 - vw, vw, false, 1.0f, 0, s0);
                const double rNew = busStats(s0, vw, false, 1.0f, 0, s0);
                if (rOld <= 1.0e-3 || rNew <= 1.4e-3) continue;
                const double jumpDb = dbVal(rNew) - dbVal(rOld);
                if (jumpDb <= 4.2) continue;
                // 2.9.2 阶段 3：乐句级人声呼吸——源切点已落在能量谷/Whisper 边界时优先用 140–260ms 短呼吸淡入；
                // 如果入口人声相对前 200ms 的原始跳变过大（短包络即使压到极深也无法把 200ms RMS 拉回阈值内），
                // 自动改用「短保持 + 微淡入」的呼吸包络：保持段把新段人声压到接近前段尾音电平，再柔和放开，
                // 既避免人声突响，也不会像旧版那样统一压暗 0.9s。求解上限抬到 70dB 以覆盖极安静→很响的切点。
                const bool safeCut = (pi < entryCutSafe.size()) && (entryCutSafe[pi] != 0);
                const double targetNew = rOld * std::pow(10.0, (safeCut ? 3.4 : 3.6) / 20.0);
                auto solveVocalGain = [&](int holdSamples, int rampSamples, double target, float& outG0) -> double
                {
                    double lo = 0.0, hi = 70.0;
                    for (int it = 0; it < 30; ++it)
                    {
                        const double mid = 0.5 * (lo + hi);
                        const float g = (float)std::pow(10.0, -mid / 20.0);
                        const double rr = busStats(s0, vw, true, g, rampSamples, s0, holdSamples);
                        if (rr > target) lo = mid; else hi = mid;
                    }
                    outG0 = (float)std::pow(10.0, -0.5 * (lo + hi) / 20.0);
                    return busStats(s0, vw, true, outG0, rampSamples, s0, holdSamples);
                };
                const double shortRampMs = safeCut ? (jumpDb > 8.0 ? 260.0 : (jumpDb > 5.5 ? 200.0 : 140.0))
                                                   : (jumpDb > 8.0 ? 560.0 : (jumpDb > 5.5 ? 420.0 : 300.0));
                int hold = 0;
                int ramp = juce::jlimit(1, N - s0, (int)std::llround(shortRampMs * 0.001 * sr));
                float g0 = 1.0f;
                double residual = solveVocalGain(0, ramp, targetNew, g0);
                if (residual > targetNew * 1.04)
                {
                    // 大跳变回退：先保持 170/190ms（覆盖 200ms 检测窗的大部分），再用 220/320ms 柔和放开。
                    hold = juce::jlimit(1, juce::jmax(1, N - s0), (int)std::llround((safeCut ? 0.170 : 0.190) * sr));
                    ramp = juce::jlimit(1, juce::jmax(1, N - s0 - hold), (int)std::llround((safeCut ? 0.220 : 0.320) * sr));
                    residual = solveVocalGain(hold, ramp, targetNew, g0);
                    if (residual > targetNew * 1.04 && N - s0 > 2)
                    {
                        hold = juce::jlimit(1, N - s0 - 1, vw - 1);
                        ramp = juce::jlimit(1, N - s0 - hold, (int)std::llround((safeCut ? 0.220 : 0.320) * sr));
                        solveVocalGain(hold, ramp, targetNew, g0);
                    }
                }
                const int envLen = juce::jmin(hold + ramp, N - s0);
                for (int ti : { kVocal, kVocalAir })
                {
                    auto& buf = tr[(size_t)ti].buf;
                    const int bn = juce::jmin(N, buf.getNumSamples());
                    const int len = juce::jmin(envLen, bn - s0);
                    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                    {
                        float* ptr = buf.getWritePointer(ch) + s0;
                        for (int k = 0; k < len; ++k)
                        {
                            float g = g0;
                            if (k >= hold)
                            {
                                const float t = (float)(k - hold) / (float)juce::jmax(1, ramp - 1);
                                g = g0 + (1.0f - g0) * smoothStep(t);
                            }
                            ptr[k] *= g;
                        }
                    }
                }
                ++mr.vocalBoundarySmoothCount;
                if (safeCut) ++mr.vocalBreathSafeCount; else ++mr.vocalRepairCount;
            }
        }
        // 2.9.2：Build→Drop 等大电平跳变边界的全混软起音（只衰减、不提升，不引入新削波）。
        // 先测边界前后 200ms 全混 RMS，若跳变 >7.2dB，用 160ms smoothStep 把下一段入口柔化到约 6.8dB。
        {
            auto dbVal = [](double x) { return 20.0 * std::log10(juce::jmax(1.0e-6, x)); };
            const int vwAll = (int)std::llround(0.20 * sr);
            for (size_t pi = 1; pi < ranges.size(); ++pi)
            {
                if (ranges[pi].type != "drop") continue;
                const int s0 = juce::jlimit(0, N, ranges[pi].startSample);
                const int vw = juce::jmin(vwAll, juce::jmin(s0, N - s0));
                if (vw <= 16) continue;
                auto rmsMix = [&](bool withGain, float g0, int ramp) -> double
                {
                    double sum = 0.0; int cnt = 0;
                    const int a = withGain ? s0 : s0 - vw;
                    const int b = withGain ? s0 + vw : s0;
                    for (int n = a; n < b; ++n)
                    {
                        double g = 1.0;
                        if (withGain && n >= s0)
                        {
                            const int k = n - s0;
                            if (k < ramp) g = (double)(g0 + (1.0f - g0) * smoothStep((float)k / (float)juce::jmax(1, ramp - 1)));
                        }
                        const double l = (double)mixL[(size_t)n] * g, r = (double)mixR[(size_t)n] * g;
                        sum += l * l + r * r; cnt += 2;
                    }
                    return cnt > 0 ? std::sqrt(sum / (double)cnt) : 0.0;
                };
                const double rOld = rmsMix(false, 1.0f, 0);
                const double rNew0 = rmsMix(true, 1.0f, (int)std::llround(0.16 * sr));
                if (rOld <= 1.0e-3 || rNew0 <= 1.4e-3) continue;
                const double jumpDb = dbVal(rNew0) - dbVal(rOld);
                if (jumpDb <= 7.2) continue;
                const int ramp = juce::jlimit(1, N - s0, (int)std::llround(0.16 * sr));
                const double targetNew = rOld * std::pow(10.0, 6.8 / 20.0);
                double lo = 0.0, hi = 32.0;
                for (int it = 0; it < 24; ++it)
                {
                    const double mid = 0.5 * (lo + hi);
                    const float g0 = (float)std::pow(10.0, -mid / 20.0);
                    if (rmsMix(true, g0, ramp) > targetNew) lo = mid; else hi = mid;
                }
                const float g0 = (float)std::pow(10.0, -0.5 * (lo + hi) / 20.0);
                for (int i = 1; i < kTrackCount; ++i)
                {
                    auto& buf = tr[(size_t)i].buf;
                    const int bn = juce::jmin(N, buf.getNumSamples());
                    const int len = juce::jmin(ramp, bn - s0);
                    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                    {
                        float* ptr = buf.getWritePointer(ch) + s0;
                        for (int k = 0; k < len; ++k)
                        {
                            const float t = (float)k / (float)juce::jmax(1, ramp - 1);
                            ptr[k] *= g0 + (1.0f - g0) * smoothStep(t);
                        }
                    }
                }
                mixDownTracks(tr, mixL, mixR, N);
            }
        }
        // 2.9.2：限幅后分段响度回补——限幅器会吃掉 0.5–1.5 LU 的段落响度（尤其 Drop 重瞬态），
        // 在限幅后按目标做 ±1.5 dB 内的平滑回补，再跑一遍峰值限幅，目标让 Drop 落在 ±0.5 LU 内。
        for (int iter = 0; iter < 2; ++iter)
        {
            std::vector<float> corrDb((size_t)N, 0.0f);
            bool any = false;
            for (size_t ri = 0; ri < ranges.size(); ++ri)
            {
                const auto& rg = ranges[ri];
                if (rg.type == "outro") continue;
                const int s0 = juce::jlimit(0, N, rg.startSample);
                const int s1 = juce::jlimit(0, N, rg.endSample);
                const int len = s1 - s0;
                if (len <= 0) continue;
                const float curLufs = measureSectionLufs(tr, s0, len, sr);
                if (curLufs < -70.0f) continue;
                float tStart = -16.0f, tEnd = -16.0f;
                targetForRange(rg, tStart, tEnd);
                const float tAvg = 0.5f * (tStart + tEnd);
                float delta = tAvg - curLufs;
                if (std::abs(delta) < 0.22f) continue;
                delta = juce::jlimit(-1.5f, 1.5f, delta);
                for (int n = s0; n < s1; ++n) corrDb[(size_t)n] = delta;
                any = true;
            }
            if (!any) break;
            // 段落交界用 0.25s smoothStep 过渡，避免响度回补在边界造成增益台阶
            for (size_t ri = 0; ri + 1 < ranges.size(); ++ri)
            {
                const int B = juce::jlimit(1, N - 1, ranges[ri].endSample);
                const int w = (int)std::llround(0.25 * sr);
                const int w0 = juce::jmax(0, B - w), w1 = juce::jmin(N, B + w);
                const int W = w1 - w0;
                if (W <= 2) continue;
                const float gL = corrDb[(size_t)w0], gR = corrDb[(size_t)(w1 - 1)];
                if (std::abs(gR - gL) < 0.01f) continue;
                for (int k = 1; k < W - 1; ++k)
                    corrDb[(size_t)(w0 + k)] = gL + (gR - gL) * smoothStep((float)k / (float)(W - 1));
            }
            for (int i = 1; i < kTrackCount; ++i)
            {
                auto& buf = tr[(size_t)i].buf;
                const int bn = juce::jmin(N, buf.getNumSamples());
                for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                {
                    float* p = buf.getWritePointer(ch);
                    for (int n = 0; n < bn; ++n) p[n] *= dbToGain(corrDb[(size_t)n]);
                }
            }
            totalLimDb += runLimiterPass();
            mr.limMaxGrDb = totalLimDb;
        }
        mixDownTracks(tr, mixL, mixR, N);
        peak = 0.0f; sumSq = 0.0;
        for (int n = 0; n < N; ++n)
        {
            const float l = mixL[(size_t)n], r = mixR[(size_t)n];
            peak = juce::jmax(peak, juce::jmax(std::abs(l), std::abs(r)));
            sumSq += (double)l * l + (double)r * r;
        }
        mr.finalPeakDb = gainToDb(peak);
        mr.finalRmsDb = gainToDb((float)std::sqrt(sumSq / juce::jmax(1, N * 2)));
        for (size_t ri = 0; ri < ranges.size(); ++ri)
        {
            const auto& rg = ranges[ri];
            const int s0 = juce::jlimit(0, N, rg.startSample);
            const int s1 = juce::jlimit(0, N, rg.endSample);
            const int len = s1 - s0;
            auto& met = mr.sections[ri];
            met.lufsAfter = measureSectionLufs(tr, s0, len, sr);
            float p = 0.0f;
            for (int n = s0; n < s1; ++n)
                p = juce::jmax(p, juce::jmax(std::abs(mixL[(size_t)n]), std::abs(mixR[(size_t)n])));
            met.peakDb = gainToDb(p);
        }
        mr.finalLufs = measureSectionLufs(tr, 0, N, sr);
        return mr;
    }

    // =====================================================================
    //  阶段 2：小节级结构识别（分轨特征 + 乐句网格 + 自相似度/新颖度）
    // =====================================================================
    struct BarStructureAnalysis
    {
        struct PhraseInfo
        {
            int startBar = 0, lenBars = 4;
            juce::String label;
            double energy = 0.0, vocal = 0.0, drums = 0.0, novelty = 0.0;
            double chromaNovelty = 0.0;
            juce::String keyHint;
        };
        std::vector<PhraseInfo> phrases;
        int phraseBars = 4, phraseOffset = 0;
        double beatGridConfidence = 0.0, downbeatStrength = 0.0, barPhaseConfidence = 0.0;
        juce::String keyName;
        double keyConfidence = 0.0;
        double chromaDiversity = 0.0;       // 全曲乐句间 chroma 平均差异（0..1）
        double structureConfidence = 0.0;   // 结构综合置信度（用于低置信度保守编排）
        bool conservativeMode = false;
        int chorus1Start = 0, chorus1Len = 4;
        int chorus2Start = 0; bool chorus2Reused = true; double chorusSimilarity = 0.0;
        double chorus1Energy = 0.0, chorus1Vocal = 0.0, chorus2Energy = 0.0, chorus2Vocal = 0.0;
        int verseStart = 0; double verseEnergy = 0.0, verseVocal = 0.0;
        int bridgeStart = 0; double bridgeEnergy = 0.0, bridgeVocal = 0.0;
        bool bridgeRelaxed = false;
        int build1Start = 0, build2Start = 0;
        int introBars = 4, outroStart = 0;
        juce::String summary, selectionBasis;

        juce::var toJson() const
        {
            auto* o = new juce::DynamicObject();
            o->setProperty("phraseBars", phraseBars);
            o->setProperty("phraseOffset", phraseOffset);
            o->setProperty("beatGridConfidence", beatGridConfidence);
            o->setProperty("downbeatStrength", downbeatStrength);
            o->setProperty("barPhaseConfidence", barPhaseConfidence);
            o->setProperty("keyName", keyName);
            o->setProperty("keyConfidence", keyConfidence);
            o->setProperty("chromaDiversity", chromaDiversity);
            o->setProperty("structureConfidence", structureConfidence);
            o->setProperty("conservativeMode", conservativeMode);
            o->setProperty("chorus1Start", chorus1Start + 1);
            o->setProperty("chorus1LengthBars", chorus1Len);
            o->setProperty("chorus1Energy", chorus1Energy);
            o->setProperty("chorus1Vocal", chorus1Vocal);
            o->setProperty("chorus2Start", chorus2Start + 1);
            o->setProperty("chorus2Reused", chorus2Reused);
            o->setProperty("chorusSimilarity", chorusSimilarity);
            o->setProperty("verseStart", verseStart + 1);
            o->setProperty("bridgeStart", bridgeStart + 1);
            o->setProperty("build1Start", build1Start + 1);
            o->setProperty("build2Start", build2Start + 1);
            o->setProperty("introBars", introBars);
            o->setProperty("outroStart", outroStart + 1);
            o->setProperty("bridgeRelaxed", bridgeRelaxed);
            o->setProperty("selectionBasis", selectionBasis);
            o->setProperty("summary", summary);
            juce::Array<juce::var> pa;
            for (const auto& p : phrases)
            {
                auto* po = new juce::DynamicObject();
                po->setProperty("startBar", p.startBar + 1);
                po->setProperty("lengthBars", p.lenBars);
                po->setProperty("label", p.label);
                po->setProperty("energy", p.energy);
                po->setProperty("vocal", p.vocal);
                po->setProperty("drums", p.drums);
                po->setProperty("novelty", p.novelty);
                po->setProperty("chromaNovelty", p.chromaNovelty);
                po->setProperty("keyHint", p.keyHint);
                pa.add(juce::var(po));
            }
            o->setProperty("phrases", pa);
            return juce::var(o);
        }
    };

    static BarStructureAnalysis analyzeBarStructure(
        const juce::AudioBuffer<float>& stereo,
        const juce::AudioBuffer<float>* stemVocals,
        const juce::AudioBuffer<float>* stemDrums,
        const juce::AudioBuffer<float>* stemBass,
        const juce::AudioBuffer<float>* stemOther,
        const BeatAnalysis& a, const RhythmAnalysis& rhythm,
        int mainBars, int buildBars, double sr)
    {
        BarStructureAnalysis out;
        const int nBars = a.nBars;
        if (nBars <= 0) return out;
        const bool hasVocals = stemVocals && slicePeak(*stemVocals, 0, stemVocals->getNumSamples()) > 1.0e-4f;
        const double barDur = 4.0 * a.beatSec;
        auto barRange = [&](int b, int& s0, int& len)
        {
            s0 = juce::jlimit(0, stereo.getNumSamples(), (int)std::llround((a.beat0Sec + (double)b * barDur) * sr));
            len = juce::jmax(0, juce::jmin(stereo.getNumSamples() - s0, (int)std::llround(barDur * sr)));
        };
        auto overlapsBars = [](int a0, int alen, int b0, int blen) { return a0 < b0 + blen && b0 < a0 + alen; };
        const int phraseStep = mainBars >= 8 ? 4 : 2; // 2.9.2：非长曲用 2 小节乐句网格，短素材提高选源多样性
        out.phraseBars = phraseStep;
        out.chorus1Len = juce::jmin(mainBars, nBars);
        out.introBars = mainBars;
        out.outroStart = juce::jmax(0, nBars - mainBars);
        out.build1Start = juce::jlimit(0, juce::jmax(0, nBars - buildBars), out.chorus1Start - buildBars);
        out.keyName = keyNameFor(a.keyTonic, a.keyMajor);
        out.keyConfidence = (double)a.keyConfidence;

        // 1) 小节级分轨特征（0..1 归一化）
        auto stemBarNorm = [&](const juce::AudioBuffer<float>* stem)
        {
            std::vector<float> v((size_t)nBars, 0.0f);
            if (!stem || stem->getNumSamples() <= 0) return v;
            float mx = 1.0e-9f;
            for (int b = 0; b < nBars; ++b)
            {
                int s0 = 0, len = 0; barRange(b, s0, len);
                const float r = rangeRms(*stem, s0, len);
                v[(size_t)b] = r; mx = juce::jmax(mx, r);
            }
            for (auto& x : v) x /= mx;
            return v;
        };
        std::vector<float> energyBar((size_t)nBars, 0.0f), onsetBar((size_t)nBars, 0.0f);
        std::vector<float> vocalBar = stemBarNorm(stemVocals);
        std::vector<float> drumBar = stemBarNorm(stemDrums);
        std::vector<float> bassBar = stemBarNorm(stemBass);
        std::vector<float> otherBar = stemBarNorm(stemOther);
        {
            float mxE = 1.0e-9f, mxO = 1.0e-9f;
            for (int b = 0; b < nBars; ++b)
            {
                const float e = b < (int)a.barEnergy.size() ? a.barEnergy[(size_t)b] : 0.0f;
                const float o = b < (int)a.barOnset.size() ? a.barOnset[(size_t)b] : 0.0f;
                energyBar[(size_t)b] = e; onsetBar[(size_t)b] = o;
                mxE = juce::jmax(mxE, e); mxO = juce::jmax(mxO, o);
            }
            for (auto& x : energyBar) x /= mxE;
            for (auto& x : onsetBar) x /= mxO;
        }
        auto featAt = [&](int b) -> std::array<double, 6>
        {
            b = juce::jlimit(0, nBars - 1, b);
            return { (double)energyBar[(size_t)b], (double)vocalBar[(size_t)b], (double)drumBar[(size_t)b],
                     (double)bassBar[(size_t)b], (double)otherBar[(size_t)b], (double)onsetBar[(size_t)b] };
        };
        auto meanFeat = [&](int start, int len) -> std::array<double, 6>
        {
            std::array<double, 6> m {}; int cnt = 0;
            for (int b = juce::jmax(0, start); b < juce::jmin(nBars, start + len); ++b)
            {
                const auto f = featAt(b);
                for (int d = 0; d < 6; ++d) m[(size_t)d] += f[(size_t)d];
                ++cnt;
            }
            if (cnt > 0) for (auto& x : m) x /= (double)cnt;
            return m;
        };
        auto cosSim = [](const std::array<double, 6>& x, const std::array<double, 6>& y)
        {
            double dot = 0.0, nx = 0.0, ny = 0.0;
            for (int d = 0; d < 6; ++d) { dot += x[(size_t)d] * y[(size_t)d]; nx += x[(size_t)d] * x[(size_t)d]; ny += y[(size_t)d] * y[(size_t)d]; }
            return dot / (std::sqrt(nx * ny) + 1.0e-9);
        };
        auto cosSim12 = [](const std::array<double, 12>& x, const std::array<double, 12>& y)
        {
            double dot = 0.0, nx = 0.0, ny = 0.0;
            for (int d = 0; d < 12; ++d) { dot += x[(size_t)d] * y[(size_t)d]; nx += x[(size_t)d] * x[(size_t)d]; ny += y[(size_t)d] * y[(size_t)d]; }
            return dot / (std::sqrt(nx * ny) + 1.0e-9);
        };
        auto meanChroma = [&](int start, int len) -> std::array<double, 12>
        {
            std::array<double, 12> m { };
            int cnt = 0;
            if (a.barChroma.size() >= (size_t)nBars)
            {
                for (int b = juce::jmax(0, start); b < juce::jmin(nBars, start + len); ++b)
                {
                    for (int pc = 0; pc < 12; ++pc) m[(size_t)pc] += (double)a.barChroma[(size_t)b][(size_t)pc];
                    ++cnt;
                }
            }
            double n = 0.0;
            for (double x : m) n += x * x;
            n = std::sqrt(n);
            if (n > 1.0e-9) for (auto& x : m) x /= n;
            (void)cnt;
            return m;
        };
        // 2.9.2：和弦/调性兼容度（Chroma 余弦）与综合窗口相似度
        auto simWindows = [&](int s1, int s2, int len) -> double
        {
            const double f = cosSim(meanFeat(s1, len), meanFeat(s2, len));
            const double c = cosSim12(meanChroma(s1, len), meanChroma(s2, len));
            return 0.72 * f + 0.28 * c;
        };

        // 2) 首拍 / 小节相位置信度（鼓组每拍 RMS 的首拍重音一致性）
        {
            const juce::AudioBuffer<float>& beatSrc = (stemDrums && slicePeak(*stemDrums, 0, stemDrums->getNumSamples()) > 1.0e-4f) ? *stemDrums : stereo;
            int barsWithBeat = 0, beat1Max = 0;
            double contrastSum = 0.0;
            for (int b = 0; b < nBars; ++b)
            {
                float e[4] = { 0, 0, 0, 0 };
                for (int k = 0; k < 4; ++k)
                {
                    const double t0 = a.beat0Sec + (double)(b * 4 + k) * a.beatSec;
                    const int s0 = juce::jlimit(0, beatSrc.getNumSamples(), (int)std::llround(t0 * sr));
                    const int len = (int)std::llround(a.beatSec * sr);
                    e[k] = rangeRms(beatSrc, s0, len);
                }
                const float e0 = e[0], eAvg = (e[1] + e[2] + e[3]) / 3.0f;
                if (e0 + eAvg < 1.0e-5f) continue;
                ++barsWithBeat;
                if (e0 > juce::jmax(e[1], juce::jmax(e[2], e[3])) * 1.02f) ++beat1Max;
                contrastSum += (double)juce::jmax(0.0f, (e0 - eAvg) / (e0 + eAvg + 1.0e-9f));
            }
            out.beatGridConfidence = juce::jlimit(0.0, 1.0, 0.55 * (double)a.confidence + 0.45 * (double)rhythm.gridAlignment);
            out.downbeatStrength = barsWithBeat > 0
                ? juce::jlimit(0.0, 1.0, 0.55 * ((double)beat1Max / (double)barsWithBeat) + 0.45 * juce::jmin(1.0, (contrastSum / (double)barsWithBeat) * 2.5))
                : 0.0;
            out.barPhaseConfidence = juce::jlimit(0.0, 1.0, 0.55 * (double)a.confidence + 0.45 * out.downbeatStrength);
        }

        // 3) 乐句相位偏移估计（0..3 小节），用相邻 4 小节特征差异作为边界强度
        auto boundaryScore = [&](int b)
        {
            if (b <= 0 || b >= nBars) return 0.0;
            const int lLen = juce::jmin(phraseStep, b), rLen = juce::jmin(phraseStep, nBars - b);
            const auto lf = meanFeat(b - lLen, lLen), rf = meanFeat(b, rLen);
            const double featNov = 1.0 - cosSim(lf, rf);
            const double chromaNov = 1.0 - cosSim12(meanChroma(b - lLen, lLen), meanChroma(b, rLen));
            const double simNov = 0.72 * featNov + 0.28 * chromaNov;
            const double eJump = std::abs(windowMean(energyBar, b, rLen) - windowMean(energyBar, b - lLen, lLen));
            return simNov + 0.6 * eJump;
        };
        int bestOffset = 0;
        if (nBars >= 12)
        {
            double bestOffScore = -1.0;
            for (int off = 0; off < phraseStep; ++off)
            {
                double sc = 0.0; int cnt = 0;
                for (int b = off + phraseStep; b < nBars; b += phraseStep) { sc += boundaryScore(b); ++cnt; }
                if (cnt > 0) sc /= (double)cnt;
                sc += (off == 0 ? 0.02 : 0.0);
                if (sc > bestOffScore) { bestOffScore = sc; bestOffset = off; }
            }
        }
        out.phraseOffset = juce::jlimit(0, phraseStep - 1, bestOffset);
        std::vector<int> grid;
        if (out.phraseOffset > 0) grid.push_back(0);
        for (int b = out.phraseOffset; b < nBars; b += phraseStep) grid.push_back(b);
        if (grid.empty()) grid.push_back(0);
        std::sort(grid.begin(), grid.end());
        grid.erase(std::unique(grid.begin(), grid.end()), grid.end());
        auto candidateStarts = [&](int lenBars)
        {
            std::vector<int> c;
            for (int s : grid) if (s + lenBars <= nBars) c.push_back(s);
            if (c.empty()) c.push_back(juce::jlimit(0, juce::jmax(0, nBars - lenBars), 0));
            return c;
        };

        // 4) Chorus（副歌）识别：能量 + 人声 + 鼓组综合最高的小节窗口
        const auto chorusCands = candidateStarts(mainBars);
        double peakWinEnergy = 1.0e-9;
        for (int s : chorusCands) peakWinEnergy = juce::jmax(peakWinEnergy, windowMean(energyBar, s, mainBars));
        double bestChorusScore = -1.0e9;
        for (int s : chorusCands)
        {
            const double e = windowMean(energyBar, s, mainBars) / peakWinEnergy;
            const double v = hasVocals ? windowMean(vocalBar, s, mainBars) : 0.0;
            const double dr = windowMean(drumBar, s, mainBars);
            const double score = hasVocals ? (0.58 * e + 0.27 * v + 0.15 * dr) : (0.72 * e + 0.28 * dr);
            if (score > bestChorusScore) { bestChorusScore = score; out.chorus1Start = s; }
        }
        out.chorus1Len = juce::jmin(mainBars, nBars - out.chorus1Start);
        out.chorus1Energy = windowMean(energyBar, out.chorus1Start, mainBars);
        out.chorus1Vocal = hasVocals ? windowMean(vocalBar, out.chorus1Start, mainBars) : 0.0;
        out.build1Start = juce::jlimit(0, juce::jmax(0, nBars - buildBars), out.chorus1Start - buildBars);

        // 5) Chorus2（第二段副歌）：非重叠、能量≥82% 且特征相似度≥0.70；否则复用 Chorus1
        int bestC2Start = out.chorus1Start; double bestC2Score = -1.0e9, bestSim = 0.0, bestC2Energy = 0.0;
        bool foundC2 = false;
        {
            for (int s : chorusCands)
            {
                if (overlapsBars(s, mainBars, out.chorus1Start, mainBars)) continue;
                if (overlapsBars(s, mainBars, out.build1Start, buildBars)) continue;
                const double eAbs = windowMean(energyBar, s, mainBars);
                if (eAbs < 0.82 * out.chorus1Energy) continue;
                // 2.9.2：综合相似度 = 0.72 分轨特征 + 0.28 Chroma 和声轮廓，阈值 0.68
                const double sim = simWindows(out.chorus1Start, s, mainBars);
                if (sim < 0.68) continue;
                const double v = hasVocals ? windowMean(vocalBar, s, mainBars) : 0.0;
                double score = hasVocals ? (0.48 * (eAbs / juce::jmax(1.0e-9, out.chorus1Energy)) + 0.22 * v + 0.30 * sim)
                                               : (0.62 * (eAbs / juce::jmax(1.0e-9, out.chorus1Energy)) + 0.38 * sim);
                if (overlapsBars(s, mainBars, out.outroStart, mainBars)) score -= 0.08;
                if (score > bestC2Score || !foundC2)
                {
                    bestC2Score = score; bestC2Start = s; bestSim = sim; bestC2Energy = eAbs; foundC2 = true;
                }
            }
        }
        out.chorus2Reused = !foundC2;
        out.chorus2Start = foundC2 ? bestC2Start : out.chorus1Start;
        out.chorusSimilarity = foundC2 ? bestSim : 0.0;
        out.chorus2Energy = foundC2 ? bestC2Energy : out.chorus1Energy;
        out.chorus2Vocal = hasVocals ? windowMean(vocalBar, out.chorus2Start, mainBars) : 0.0;
        out.build1Start = juce::jlimit(0, juce::jmax(0, nBars - buildBars), out.chorus1Start - buildBars);
        out.build2Start = juce::jlimit(0, juce::jmax(0, nBars - buildBars), out.chorus2Start - buildBars);
        out.build1Start = juce::jlimit(0, juce::jmax(0, nBars - buildBars), out.build1Start);
        out.build2Start = juce::jlimit(0, juce::jmax(0, nBars - buildBars), out.build2Start);

        // 6) Verse（主歌）：避开副歌 / Build / Intro / Outro，能量最接近副歌 58% 且有人声的乐句
        {
            double bestV = -1.0e9; bool foundV = false;
            const double target = 0.58 * out.chorus1Energy;
            for (int s : chorusCands)
            {
                if (overlapsBars(s, mainBars, out.chorus1Start, mainBars)) continue;
                if (overlapsBars(s, mainBars, out.chorus2Start, mainBars)) continue;
                if (overlapsBars(s, mainBars, out.build1Start, buildBars)) continue;
                if (overlapsBars(s, mainBars, out.build2Start, buildBars)) continue;
                const double e = windowMean(energyBar, s, mainBars);
                const double v = hasVocals ? windowMean(vocalBar, s, mainBars) : 0.0;
                const double dr = windowMean(drumBar, s, mainBars);
                const double eScore = 1.0 - juce::jmin(1.0, std::abs(e - target) / juce::jmax(1.0e-9, target));
                const bool inIntroOutro = overlapsBars(s, mainBars, 0, mainBars) || overlapsBars(s, mainBars, out.outroStart, mainBars);
                const double chordSim = cosSim12(meanChroma(s, mainBars), meanChroma(out.chorus1Start, mainBars));
                double score = 0.50 * eScore + 0.34 * v + 0.10 * dr + 0.06 * chordSim;
                if (inIntroOutro) score -= 0.35;
                if (s + mainBars <= out.chorus1Start) score += 0.08;
                if (hasVocals && v < 0.08) score -= 0.15;
                if (score > bestV || !foundV) { bestV = score; out.verseStart = s; foundV = true; }
            }
            if (!foundV)
            {
                // 无合法乐句（极短音频）：退回副歌前一个窗口或 0
                out.verseStart = juce::jlimit(0, juce::jmax(0, nBars - mainBars), out.chorus1Start >= mainBars ? out.chorus1Start - mainBars : 0);
            }
            out.verseEnergy = windowMean(energyBar, out.verseStart, mainBars);
            out.verseVocal = hasVocals ? windowMean(vocalBar, out.verseStart, mainBars) : 0.0;
        }

        // 7) Bridge / 空灵 Breakdown：低能量 + 有人声，避开 Chorus / Verse / Build / Intro / Outro
        {
            double bestB = -1.0e9; bool foundB = false; int usedLevel = 0;
            auto scanBridge = [&](int level)
            {
                for (int s : chorusCands)
                {
                    if (overlapsBars(s, mainBars, out.chorus1Start, mainBars)) continue;
                    if (!out.chorus2Reused && overlapsBars(s, mainBars, out.chorus2Start, mainBars)) continue;
                    if (overlapsBars(s, mainBars, out.build1Start, buildBars)) continue;
                    if (!out.chorus2Reused && overlapsBars(s, mainBars, out.build2Start, buildBars)) continue;
                    if (level >= 2)
                    {
                        if (overlapsBars(s, mainBars, out.verseStart, mainBars)) continue;
                    }
                    if (level >= 3)
                    {
                        if (overlapsBars(s, mainBars, 0, mainBars)) continue;
                        if (overlapsBars(s, mainBars, out.outroStart, mainBars)) continue;
                    }
                    const double em = windowMean(energyBar, s, mainBars);
                    if (em > 0.85 * juce::jmax(1.0e-9, out.chorus1Energy)) continue; // 空灵桥段应是低能量窗口，排除高能副歌/Drop 区间
                    const double vm = hasVocals ? windowMean(vocalBar, s, mainBars) : 0.0;
                    if (hasVocals && vm < 0.05) continue;
                    const double eRatio = juce::jlimit(0.0, 1.6, em / juce::jmax(1.0e-9, out.chorus1Energy));
                    const double score = hasVocals ? (0.68 * vm + 0.32 * juce::jlimit(0.0, 1.0, 1.15 - eRatio * 0.9)) : (-em);
                    if (score > bestB || !foundB)
                    {
                        bestB = score; out.bridgeStart = s; foundB = true; usedLevel = level;
                        out.bridgeVocal = vm; out.bridgeEnergy = em;
                    }
                }
            };
            scanBridge(3);
            if (!foundB) scanBridge(2);
            if (!foundB) scanBridge(1);
            if (!foundB)
            {
                out.bridgeStart = out.verseStart;
                out.bridgeEnergy = windowMean(energyBar, out.bridgeStart, mainBars);
                out.bridgeVocal = hasVocals ? windowMean(vocalBar, out.bridgeStart, mainBars) : 0.0;
                out.bridgeRelaxed = true;
            }
            else
            {
                out.bridgeRelaxed = usedLevel < 3;
            }
        }

        // 8) 乐句标签与新颖度（供日志 / JSON 展示，2.9.2：乐句长度跟随 phraseStep）
        {
            double prevEnergy = 0.0; bool first = true;
            double diversitySum = 0.0; int diversityCnt = 0;
            std::vector<std::array<double, 12>> phraseChromas;
            for (int s : grid)
            {
                BarStructureAnalysis::PhraseInfo p;
                p.startBar = s;
                p.lenBars = juce::jmin(phraseStep, nBars - s);
                p.energy = windowMean(energyBar, s, p.lenBars);
                p.vocal = hasVocals ? windowMean(vocalBar, s, p.lenBars) : 0.0;
                p.drums = windowMean(drumBar, s, p.lenBars);
                const int prevStart = juce::jmax(0, s - phraseStep);
                const int prevLen = juce::jmin(phraseStep, s);
                p.novelty = first ? 0.0 : (1.0 - cosSim(meanFeat(prevStart, prevLen), meanFeat(s, p.lenBars)));
                p.chromaNovelty = first ? 0.0 : (1.0 - cosSim12(meanChroma(prevStart, prevLen), meanChroma(s, p.lenBars)));
                p.keyHint = out.keyName;
                const auto pcVec = meanChroma(s, p.lenBars);
                for (const auto& prev : phraseChromas)
                {
                    diversitySum += juce::jmax(0.0, 1.0 - cosSim12(prev, pcVec));
                    ++diversityCnt;
                }
                phraseChromas.push_back(pcVec);
                const bool isChorus = overlapsBars(s, p.lenBars, out.chorus1Start, mainBars)
                    || (!out.chorus2Reused && overlapsBars(s, p.lenBars, out.chorus2Start, mainBars));
                const bool isVerse = overlapsBars(s, p.lenBars, out.verseStart, mainBars);
                const bool isBuild = overlapsBars(s, p.lenBars, out.build1Start, buildBars)
                    || (out.build2Start != out.build1Start && overlapsBars(s, p.lenBars, out.build2Start, buildBars));
                const bool isBridge = overlapsBars(s, p.lenBars, out.bridgeStart, mainBars);
                const bool isIntro = s < out.introBars;
                const bool isOutro = overlapsBars(s, p.lenBars, out.outroStart, mainBars);
                if (isChorus) p.label = "chorus";
                else if (isVerse) p.label = "verse";
                else if (isBuild) p.label = "build";
                else if (isBridge) p.label = "breakdown";
                else if (isIntro) p.label = "intro";
                else if (isOutro) p.label = "outro";
                else p.label = (p.energy < 0.62 * out.chorus1Energy) ? "breakdown" : "verse";
                out.phrases.push_back(p);
                prevEnergy = p.energy; first = false; (void)prevEnergy;
            }
            out.chromaDiversity = diversityCnt > 0 ? juce::jlimit(0.0, 1.0, diversitySum / (double)diversityCnt) : 0.0;
        }
        // 2.9.2：结构综合置信度与低置信度保守编排开关
        {
            const double c2Score = out.chorus2Reused ? 0.30 : 1.0;
            const double bridgeScore = out.bridgeRelaxed ? 0.45 : 1.0;
            out.structureConfidence = juce::jlimit(0.0, 1.0,
                0.34 * out.barPhaseConfidence + 0.18 * out.keyConfidence + 0.18 * out.chromaDiversity
                + 0.15 * c2Score + 0.15 * bridgeScore);
            out.conservativeMode = (nBars < 12) || (out.barPhaseConfidence < 0.46 && out.chromaDiversity < 0.20);
        }

        const auto pct = [](double x) { return juce::String((int)std::llround(juce::jlimit(0.0, 1.0, x) * 100.0)); };
        const int c1e = out.chorus1Start + 1, c1f = juce::jmin(nBars, out.chorus1Start + mainBars);
        const int c2e = out.chorus2Start + 1, c2f = juce::jmin(nBars, out.chorus2Start + mainBars);
        const int ve = out.verseStart + 1, vf = juce::jmin(nBars, out.verseStart + mainBars);
        const int be = out.bridgeStart + 1, bf = juce::jmin(nBars, out.bridgeStart + mainBars);
        const int b1e = out.build1Start + 1, b1f = juce::jmin(nBars, out.build1Start + buildBars);
        const int b2e = out.build2Start + 1, b2f = juce::jmin(nBars, out.build2Start + buildBars);
        out.selectionBasis = "Chorus1=乐句窗口中能量/人声/鼓组综合得分最高；Chorus2="
            + (out.chorus2Reused ? juce::String("未找到能量≥82%且综合相似度（0.72 分轨 + 0.28 Chroma）≥0.68 的非重叠窗口，复用 Chorus1")
                                 : juce::String("非重叠窗口中能量≥82%、综合相似度（0.72 分轨 + 0.28 Chroma）≥0.68 且综合得分最高"))
            + "；Verse=避开 Drop/Build/Intro/Outro 后综合能量接近副歌 58%、人声与和声轮廓（Chroma）匹配最佳的乐句；Build=所选 Drop 边界前 "
            + juce::String(buildBars) + " 小节；Breakdown=优先避开 Drop/Verse/Build/Intro/Outro 的低能量有人声乐句，无独立桥段时按“不与 Verse 重叠 → 允许同源”逐级放宽";
        out.summary = "小节级结构识别：乐句网格 " + juce::String(phraseStep) + " 小节（相位偏移 " + juce::String(out.phraseOffset)
            + " 小节）· 首拍/小节相位置信度 " + pct(out.barPhaseConfidence) + "%（节拍网格 " + pct(out.beatGridConfidence)
            + "% / 首拍重音 " + pct(out.downbeatStrength) + "%）· 调性 " + out.keyName + "（置信度 "
            + juce::String(out.keyConfidence * 100.0, 0) + "%）· 和声多样性 " + juce::String(out.chromaDiversity * 100.0, 0)
            + "% · 结构置信度 " + pct(out.structureConfidence) + "%" + (out.conservativeMode ? juce::String("（保守编排）") : juce::String())
            + "；Chorus1 第 " + juce::String(c1e) + "–" + juce::String(c1f)
            + " 小节（能量 " + juce::String(out.chorus1Energy * 100.0, 0) + "%）"
            + (out.chorus2Reused ? juce::String("；Chorus2 复用 Chorus1")
                                 : ("；Chorus2 第 " + juce::String(c2e) + "–" + juce::String(c2f) + " 小节（相似度 "
                                    + juce::String(out.chorusSimilarity * 100.0, 0) + "%）"))
            + "；Verse 第 " + juce::String(ve) + "–" + juce::String(vf) + " 小节；Breakdown 第 " + juce::String(be) + "–" + juce::String(bf)
            + " 小节（人声 " + juce::String(out.bridgeVocal * 100.0, 0) + "% / 能量 " + juce::String(out.bridgeEnergy * 100.0, 0) + "%"
            + (out.bridgeRelaxed ? juce::String::fromUTF8("；无独立桥段可用，已放宽选源") : juce::String()) + "）；Build1 第 "
            + juce::String(b1e) + "–" + juce::String(b1f) + " 小节（Drop1 前 " + juce::String(buildBars) + " 小节）；Build2 第 "
            + juce::String(b2e) + "–" + juce::String(b2f) + " 小节";
        return out;
    }

    // =====================================================================
    //  阶段 3：本地客观评估报告 + 轻量结构 / Hook 规则统计打分器
    // =====================================================================
    struct SectionQualityMetric
    {
        juce::String name, type;
        float lufs = -120.0f, peakDb = -120.0f, rmsDb = -120.0f, crestDb = 0.0f;
        float centroidHz = 0.0f, lowRatio = 0.0f, stereoWidth = 0.0f, tailRmsDb = -120.0f;
        float boundaryJumpDb = 0.0f, boundaryStepRatio = 0.0f;
        float targetLufs = -14.0f, loudnessDeviation = 0.0f;
        int clipSamples = 0;
        double loudnessScore = 0.0;
    };

    // 2.9.2：编排/诊断指标（由 runDjRemix 在规划完成后统计，供质量评分器拆分 musicScore / mixScore）
    struct ArrangementDiagnostics
    {
        int candidatePlans = 1, selectedPlanIndex = 0;
        double selectedPlanScore = 0.0;
        juce::String candidateScores;
        int drop2DiffLayers = 0;
        int drop2AltSourceBar = -1; // 1-based for display; -1 none
        juce::String drop2AltLayers;
        int totalSourceBars = 0, uniqueSourceBars = 0;
        double duplicateSourceRatio = 0.0;
        double sourceDiversityScore = 100.0;
        int vocalCutChecked = 0, vocalCutSafe = 0;
        double vocalCutScore = 1.0;
        double keyConfidence = 0.0;
        double gridStability = 1.0, gridDriftMs = 0.0;
        double structureConfidence = 0.0;
        int downbeatRotation = 0;
        bool conservativeMode = false;
        int candidateEvaluations = 0, reassignedSections = 0;
        juce::String reassignmentDetail;
        juce::String keyName;
        // 2.9.2：AI 操作日志逐段展示所需的数据
        juce::String arrangementModeLabel;
    };

    struct RemixQualityReport
    {
        double overallScore = 0.0;
        double mixScore = 0.0, musicScore = 0.0;
        double loudnessScore = 0.0, dynamicsScore = 0.0, peakScore = 0.0;
        double transitionScore = 0.0, structureScore = 0.0, hookScore = 0.0;
        double sourceDiversityScore = 0.0, vocalCutScore = 0.0;
        double duplicateSourceRatio = 0.0, structureConfidence = 0.0;
        double dropGrooveLu = 0.0, dropEtherealLu = 0.0;
        double maxSectionLoudnessDeviation = 0.0;
        float maxBoundaryStepRatio = 0.0;
        float maxVocalJumpDb = 0.0f;
        int totalClipSamples = 0, boundaryClickCount = 0, phraseCount = 0, vocalBurstCount = 0;
        bool bridgeRelaxed = false;
        juce::String verdict, report;
        std::vector<SectionQualityMetric> sections;

        juce::var toJson() const
        {
            auto* o = new juce::DynamicObject();
            o->setProperty("score", overallScore);
            o->setProperty("mixScore", mixScore);
            o->setProperty("musicScore", musicScore);
            o->setProperty("verdict", verdict);
            o->setProperty("loudnessScore", loudnessScore);
            o->setProperty("sourceDiversityScore", sourceDiversityScore);
            o->setProperty("vocalCutScore", vocalCutScore);
            o->setProperty("duplicateSourceRatio", duplicateSourceRatio);
            o->setProperty("structureConfidence", structureConfidence);
            o->setProperty("dynamicsScore", dynamicsScore);
            o->setProperty("peakScore", peakScore);
            o->setProperty("transitionScore", transitionScore);
            o->setProperty("structureScore", structureScore);
            o->setProperty("hookScore", hookScore);
            o->setProperty("dropGrooveLu", dropGrooveLu);
            o->setProperty("dropEtherealLu", dropEtherealLu);
            o->setProperty("maxSectionLoudnessDeviation", maxSectionLoudnessDeviation);
            o->setProperty("maxBoundaryStepRatio", maxBoundaryStepRatio);
            o->setProperty("maxVocalJumpDb", maxVocalJumpDb);
            o->setProperty("vocalBurstCount", vocalBurstCount);
            o->setProperty("totalClipSamples", totalClipSamples);
            o->setProperty("boundaryClickCount", boundaryClickCount);
            o->setProperty("phraseCount", phraseCount);
            o->setProperty("bridgeRelaxed", bridgeRelaxed);
            o->setProperty("report", report);
            juce::Array<juce::var> sa;
            for (const auto& s : sections)
            {
                auto* so = new juce::DynamicObject();
                so->setProperty("name", s.name); so->setProperty("type", s.type);
                so->setProperty("lufs", s.lufs); so->setProperty("targetLufs", s.targetLufs);
                so->setProperty("loudnessDeviation", s.loudnessDeviation);
                so->setProperty("loudnessScore", s.loudnessScore);
                so->setProperty("peakDb", s.peakDb); so->setProperty("rmsDb", s.rmsDb); so->setProperty("crestDb", s.crestDb);
                so->setProperty("centroidHz", s.centroidHz); so->setProperty("lowRatio", s.lowRatio);
                so->setProperty("stereoWidth", s.stereoWidth); so->setProperty("tailRmsDb", s.tailRmsDb);
                so->setProperty("boundaryJumpDb", s.boundaryJumpDb); so->setProperty("boundaryStepRatio", s.boundaryStepRatio);
                so->setProperty("clipSamples", s.clipSamples);
                sa.add(juce::var(so));
            }
            o->setProperty("sections", sa);
            return juce::var(o);
        }
    };

    static RemixQualityReport evaluateRemixQuality(const std::array<OutTrack, kTrackCount>& tr,
                                                   const std::vector<MixSectionRange>& ranges,
                                                   const std::vector<float>& mixL, const std::vector<float>& mixR,
                                                   double sr, const RhythmAnalysis& rhythm,
                                                   const BarStructureAnalysis& structure, bool drumsRewritten,
                                                   const ArrangementDiagnostics& arr)
    {
        RemixQualityReport rep;
        const int N = (int)juce::jmin(mixL.size(), mixR.size());
        if (N <= 0 || ranges.empty()) return rep;
        rep.bridgeRelaxed = structure.bridgeRelaxed;
        rep.phraseCount = (int)structure.phrases.size();
        juce::dsp::FFT fft(10);
        const int fftSize = 1024, half = fftSize / 2;
        std::vector<float> window((size_t)fftSize), fftData((size_t)fftSize * 2, 0.0f);
        for (int i = 0; i < fftSize; ++i) window[(size_t)i] = 0.5f - 0.5f * (float)std::cos(2.0 * kPi * i / (fftSize - 1));
        auto avgRms = [&](int s0, int len) -> double
        {
            if (len <= 0) return 0.0;
            double sum = 0.0; int cnt = 0;
            for (int n = juce::jmax(0, s0); n < juce::jmin(N, s0 + len); ++n)
            {
                sum += (double)mixL[(size_t)n] * mixL[(size_t)n] + (double)mixR[(size_t)n] * mixR[(size_t)n];
                ++cnt;
            }
            return cnt > 0 ? std::sqrt(sum / (double)(cnt * 2)) : 0.0;
        };
        auto dbOf = [](double x) { return 20.0 * std::log10(juce::jmax(1.0e-6, x)); };
        float globalPeak = 0.0f;
        int dropIdx = -1, drop2Idx = -1, grooveIdx = -1, ethIdx = -1;
        for (size_t i = 0; i < ranges.size(); ++i)
        {
            const auto& rg = ranges[i];
            SectionQualityMetric met;
            met.name = rg.name; met.type = rg.type;
            const int s0 = juce::jlimit(0, N, rg.startSample);
            const int s1 = juce::jlimit(s0, N, rg.endSample);
            const int len = s1 - s0;
            if (len <= 0) { rep.sections.push_back(met); continue; }
            float peak = 0.0f; double sumSq = 0.0; int clips = 0;
            for (int n = s0; n < s1; ++n)
            {
                const float l = mixL[(size_t)n], r = mixR[(size_t)n];
                peak = juce::jmax(peak, juce::jmax(std::abs(l), std::abs(r)));
                sumSq += (double)l * l + (double)r * r;
                if (std::abs(l) >= 0.999f || std::abs(r) >= 0.999f) ++clips;
            }
            met.peakDb = (float)dbOf(peak);
            met.rmsDb = (float)dbOf(std::sqrt(sumSq / (double)(len * 2)));
            met.crestDb = met.peakDb - met.rmsDb;
            met.clipSamples = clips;
            globalPeak = juce::jmax(globalPeak, peak);
            rep.totalClipSamples += clips;
            met.lufs = measureSectionLufs(tr, s0, len, sr);

            // 频谱质心 / 低频占比（最多 12 帧平均）
            {
                double cAcc = 0.0, wAcc = 0.0, lowE = 0.0, totalE = 0.0;
                const int frames = 12;
                for (int k = 0; k < frames; ++k)
                {
                    const int pos = len > fftSize
                        ? s0 + (int)((double)(len - fftSize) * (double)k / (double)juce::jmax(1, frames - 1))
                        : s0;
                    std::fill(fftData.begin(), fftData.end(), 0.0f);
                    for (int i = 0; i < fftSize; ++i)
                    {
                        const int n = pos + i;
                        const float mono = n < s1 ? 0.5f * (mixL[(size_t)n] + mixR[(size_t)n]) : 0.0f;
                        fftData[(size_t)i] = mono * window[(size_t)i];
                    }
                    fft.performFrequencyOnlyForwardTransform(fftData.data());
                    for (int b = 1; b <= half; ++b)
                    {
                        const double freq = (double)b * sr / (double)fftSize;
                        const double mag = (double)fftData[(size_t)b];
                        const double e = mag * mag;
                        cAcc += freq * mag; wAcc += mag;
                        totalE += e;
                        if (freq < 150.0) lowE += e;
                    }
                }
                met.centroidHz = (float)(cAcc / (wAcc + 1.0e-9));
                met.lowRatio = (float)(lowE / (totalE + 1.0e-9));
            }
            // 立体声宽度（1 - 左右相关度）与段落尾 100ms RMS
            {
                double ll = 0.0, rr = 0.0, lr = 0.0;
                for (int n = s0; n < s1; ++n)
                {
                    const double l = mixL[(size_t)n], r = mixR[(size_t)n];
                    ll += l * l; rr += r * r; lr += l * r;
                }
                const double corr = lr / (std::sqrt(ll * rr) + 1.0e-12);
                met.stereoWidth = (float)juce::jlimit(0.0, 2.0, 1.0 - corr);
                const int tailLen = juce::jmin(len, (int)(0.10 * sr));
                met.tailRmsDb = (float)dbOf(avgRms(s1 - tailLen, tailLen));
            }
            // 边界跳变（响度差）与突变比（点击风险）
            if (i > 0 && s0 > 0)
            {
                const int w = juce::jmin((int)(0.10 * sr), len);
                const double rNew = avgRms(s0, w);
                const double rOld = avgRms(s0 - w, w);
                met.boundaryJumpDb = (float)std::abs(dbOf(rNew) - dbOf(rOld));
                float step = 0.0f;
                for (int k = 0; k < 8 && s0 + k < s1; ++k)
                    step = juce::jmax(step, juce::jmax(std::abs(mixL[(size_t)(s0 + k)] - mixL[(size_t)(s0 + k - 1)]),
                                                      std::abs(mixR[(size_t)(s0 + k)] - mixR[(size_t)(s0 + k - 1)])));
                const int localS0 = juce::jmax(0, s0 - (int)(0.02 * sr));
                const int localLen = juce::jmin(N, s0 + (int)(0.02 * sr)) - localS0;
                const double localRms = avgRms(localS0, localLen);
                met.boundaryStepRatio = (float)((double)step / (localRms + 1.0e-6));
                rep.maxBoundaryStepRatio = juce::jmax(rep.maxBoundaryStepRatio, met.boundaryStepRatio);
                if (met.boundaryStepRatio > 8.0f) ++rep.boundaryClickCount;
                // 边界人声突跳检测：人声轨 + 空灵湿声轨在边界前后各 200ms 的 RMS 差
                auto vocalBusRms = [&](int startSample, int windowLen) -> double
                {
                    const int a = juce::jmax(0, startSample);
                    const int b = juce::jmin(N, startSample + windowLen);
                    if (b <= a) return 0.0;
                    double sum = 0.0; int cnt = 0;
                    for (int ti : { kVocal, kVocalAir })
                    {
                        const auto& buf = tr[(size_t)ti].buf;
                        const float vol = tr[(size_t)ti].volume;
                        if (vol <= 0.0f) continue;
                        const int bn = juce::jmin(N, buf.getNumSamples());
                        const float* pl = buf.getReadPointer(0);
                        const float* pr = buf.getReadPointer(buf.getNumChannels() > 1 ? 1 : 0);
                        const int e = juce::jmin(b, bn);
                        for (int n = a; n < e; ++n)
                        {
                            sum += ((double)pl[n] * pl[n] + (double)pr[n] * pr[n]) * (double)vol * vol;
                            cnt += 2;
                        }
                    }
                    return cnt > 0 ? std::sqrt(sum / (double)cnt) : 0.0;
                };
                const int vw = juce::jmin((int)(0.20 * sr), juce::jmin(s0, N - s0));
                if (vw > 16)
                {
                    const double vOld = vocalBusRms(s0 - vw, vw);
                    const double vNew = vocalBusRms(s0, vw);
                    if (vOld > 1.0e-3 && vNew > 1.5e-3)
                    {
                        const double vj = dbOf(vNew) - dbOf(vOld);
                        rep.maxVocalJumpDb = juce::jmax(rep.maxVocalJumpDb, (float)vj);
                        if (vj > 5.5) ++rep.vocalBurstCount;
                    }
                }
            }
            // 分段 LUFS 目标与偏差
            float target = -14.0f, tol = 2.5f;
            if (rg.type == "intro") { target = -21.0f; tol = 2.5f; }
            else if (rg.type == "groove") { target = -17.2f; tol = 2.0f; }
            else if (rg.type == "build") { target = -14.0f; tol = 2.5f; }
            else if (rg.type == "drop") { target = rg.secondDrop ? -10.8f : -11.2f; tol = 1.8f; }
            else if (rg.type == "ethereal") { target = -20.0f; tol = 3.0f; }
            else if (rg.type == "outro") { target = -27.0f; tol = 12.0f; }
            met.targetLufs = target;
            met.loudnessDeviation = met.lufs - target;
            met.loudnessScore = 100.0 * juce::jlimit(0.0, 1.0, 1.0 - std::abs((double)met.loudnessDeviation) / (double)tol);
            rep.maxSectionLoudnessDeviation = juce::jmax(rep.maxSectionLoudnessDeviation, std::abs((double)met.loudnessDeviation));
            if (rg.type == "drop")
            {
                if (dropIdx < 0) dropIdx = (int)i;
                else if (drop2Idx < 0) drop2Idx = (int)i;
            }
            else if (rg.type == "groove" && grooveIdx < 0) grooveIdx = (int)i;
            else if (rg.type == "ethereal" && ethIdx < 0) ethIdx = (int)i;
            rep.sections.push_back(met);
        }

        // 1) 分段响度得分（各段平均）
        {
            double sum = 0.0; int cnt = 0;
            for (const auto& m : rep.sections) { if (m.lufs > -100.0f) { sum += m.loudnessScore; ++cnt; } }
            rep.loudnessScore = cnt > 0 ? sum / (double)cnt : 0.0;
        }
        // 2) 动态对比得分（Drop 相对 Groove / Ethereal 的 LU 差）
        {
            const float dropLufs = (dropIdx >= 0 && dropIdx < (int)rep.sections.size()) ? rep.sections[(size_t)dropIdx].lufs : -120.0f;
            const float grooveLufs = (grooveIdx >= 0 && grooveIdx < (int)rep.sections.size()) ? rep.sections[(size_t)grooveIdx].lufs : -120.0f;
            const float ethLufs = (ethIdx >= 0 && ethIdx < (int)rep.sections.size()) ? rep.sections[(size_t)ethIdx].lufs : -120.0f;
            double sc = 100.0;
            if (dropIdx >= 0 && grooveIdx >= 0)
            {
                rep.dropGrooveLu = (double)dropLufs - (double)grooveLufs;
                if (rep.dropGrooveLu < 4.0) sc -= (4.0 - rep.dropGrooveLu) * 15.0;
                else if (rep.dropGrooveLu > 8.5) sc -= (rep.dropGrooveLu - 8.5) * 15.0;
            }
            if (dropIdx >= 0 && ethIdx >= 0)
            {
                rep.dropEtherealLu = (double)dropLufs - (double)ethLufs;
                if (rep.dropEtherealLu < 6.0) sc -= (6.0 - rep.dropEtherealLu) * 12.0;
                else if (rep.dropEtherealLu > 14.0) sc -= (rep.dropEtherealLu - 14.0) * 5.0;
            }
            rep.dynamicsScore = juce::jlimit(0.0, 100.0, sc);
        }
        // 3) 峰值 / 干净度得分
        {
            double sc = 100.0;
            if (rep.totalClipSamples > 0) sc -= 40.0;
            const double pkDb = dbOf(globalPeak);
            if (pkDb > -0.8) sc -= (pkDb + 0.8) * 20.0;
            rep.peakScore = juce::jlimit(0.0, 100.0, sc);
        }
        // 4) 转场衔接得分（边界突变比 + 边界响度跳变）
        {
            double sc = 100.0;
            for (size_t i = 1; i < rep.sections.size(); ++i)
            {
                const auto& m = rep.sections[i];
                if (m.boundaryStepRatio > 8.0f) sc -= 18.0;
                else if (m.boundaryStepRatio > 5.0f) sc -= 5.0;
                if (m.boundaryJumpDb > 12.0f) sc -= 6.0;
                else if (m.boundaryJumpDb > 9.0f) sc -= 3.0;
            }
            if (rep.vocalBurstCount > 0) sc -= juce::jmin(12.0, 4.0 * (double)rep.vocalBurstCount);
            rep.transitionScore = juce::jlimit(0.0, 100.0, sc);
        }
        // 5) 结构置信得分（首拍相位 + 乐句覆盖 + 第二副歌 + 独立桥段）
        {
            const double phraseCoverage = juce::jlimit(0.0, 1.0, (double)rep.phraseCount / 6.0);
            const double c2Score = structure.chorus2Reused ? 0.55 : 1.0;
            const double bridgeScore = structure.bridgeRelaxed ? 0.40 : 1.0;
            rep.structureScore = 100.0 * juce::jlimit(0.0, 1.0,
                0.45 * structure.barPhaseConfidence + 0.25 * phraseCoverage + 0.15 * c2Score + 0.15 * bridgeScore);
        }
        // 6) Hook 潜力得分（规则统计：副歌人声 + 副歌能量 + 节奏感 + 小节相位）
        {
            const double v = juce::jlimit(0.0, 1.0, structure.chorus1Vocal);
            const double e = juce::jlimit(0.0, 1.0, structure.chorus1Energy);
            rep.hookScore = 100.0 * juce::jlimit(0.0, 1.0,
                0.40 * v + 0.25 * e + 0.20 * (double)rhythm.score + 0.15 * structure.barPhaseConfidence);
        }
        // 2.9.2：拆分为混音分 mixScore 与音乐编排分 musicScore（旧综合分公式保持不变便于基线对比）
        rep.sourceDiversityScore = arr.sourceDiversityScore;
        rep.vocalCutScore = arr.vocalCutScore * 100.0;
        rep.duplicateSourceRatio = arr.duplicateSourceRatio;
        rep.structureConfidence = structure.structureConfidence;
        rep.mixScore = juce::jlimit(0.0, 100.0, 0.30 * rep.loudnessScore + 0.20 * rep.dynamicsScore
            + 0.15 * rep.peakScore + 0.35 * rep.transitionScore);
        rep.musicScore = juce::jlimit(0.0, 100.0, 0.35 * rep.structureScore + 0.25 * rep.hookScore
            + 0.25 * rep.sourceDiversityScore + 0.15 * rep.vocalCutScore);
        rep.overallScore = 0.26 * rep.loudnessScore + 0.16 * rep.dynamicsScore + 0.14 * rep.peakScore
            + 0.14 * rep.transitionScore + 0.14 * rep.structureScore + 0.16 * rep.hookScore;
        rep.verdict = rep.overallScore >= 85.0 ? "优秀" : (rep.overallScore >= 75.0 ? "良好" : (rep.overallScore >= 65.0 ? "可用（有优化空间）" : "需检查"));

        auto f1 = [](double x) { return juce::String(x, 1); };
        auto f2 = [](double x) { return juce::String(x, 2); };
        juce::String r;
        r << "【DJ Remix 本地评估报告】综合 " << f1(rep.overallScore) << " / 100 · 评级：" << rep.verdict << "\n";
        r << "评分构成：分段响度 " << f1(rep.loudnessScore) << " / 动态对比 " << f1(rep.dynamicsScore)
          << " / 峰值干净度 " << f1(rep.peakScore) << " / 转场衔接 " << f1(rep.transitionScore)
          << " / 结构置信 " << f1(rep.structureScore) << " / Hook 潜力 " << f1(rep.hookScore) << "\n";
        r << "拆分评分：混音分 mixScore " << f1(rep.mixScore) << " / 100（响度/动态/峰值/转场）；音乐编排分 musicScore "
          << f1(rep.musicScore) << " / 100（结构 " << f1(rep.structureScore) << " + Hook " << f1(rep.hookScore)
          << " + 素材多样性 " << f1(rep.sourceDiversityScore) << " + 人声切点 " << f1(rep.vocalCutScore) << "）· 源素材重复率 "
          << f1(rep.duplicateSourceRatio * 100.0) << "% · 结构综合置信度 " << f1(rep.structureConfidence * 100.0) << "%"
          << " · 调性 " << arr.keyName << "（" << f1(arr.keyConfidence * 100.0) << "%）"
          << " · 网格漂移 " << f2(arr.gridDriftMs) << " ms / 稳定度 " << f2(arr.gridStability)
          << " · 首拍旋转 " << arr.downbeatRotation << " 拍 · " << (arr.conservativeMode ? "低置信度→保守编排" : "标准编排")
          << " · 重选源 " << arr.reassignedSections << " 段（评估 " << arr.candidateEvaluations << " 个候选）\n";
        r << "客观摘要：Drop-Groove " << (rep.dropGrooveLu >= 0 ? "+" : "") << f1(rep.dropGrooveLu) << " LU；Drop-Ethereal "
          << (rep.dropEtherealLu >= 0 ? "+" : "") << f1(rep.dropEtherealLu) << " LU；削波采样 " << rep.totalClipSamples
          << "；段落边界突变最大 " << f1(rep.maxBoundaryStepRatio) << "×（点击阈值 8×，边界点击 "
          << rep.boundaryClickCount << " 处）；边界人声突跳最大 +" << f1(juce::jmax(0.0f, rep.maxVocalJumpDb))
          << " dB（阈值 5.5 dB，突响 " << rep.vocalBurstCount << " 处）；副歌人声 " << f1(structure.chorus1Vocal * 100.0) << "% / 副歌能量 "
          << f1(structure.chorus1Energy * 100.0) << "%；节奏感 " << juce::String((int)std::llround(rhythm.score * 100.0f))
          << "/100；桥段独立：" << (structure.bridgeRelaxed ? "否（放宽选源）" : "是")
          << "；鼓组：" << (drumsRewritten ? "AI 重写" : "保留原曲") << "\n";
        r << "分段指标（LUFS / 目标 / 峰值 / Crest / 频谱质心 / 低频占比 / 立体声宽度 / 尾音RMS / 边界跳变 / 边界突变比 / 削波）：\n";
        for (size_t i = 0; i < rep.sections.size(); ++i)
        {
            const auto& m = rep.sections[i];
            r << " " << juce::String((int)i + 1).paddedLeft('0', 2) << " " << m.name << " | " << f1(m.lufs) << " LUFS / "
              << f1(m.targetLufs) << "（偏差 " << (m.loudnessDeviation >= 0 ? "+" : "") << f1(m.loudnessDeviation) << "，得分 " << f1(m.loudnessScore) << "）"
              << " | 峰值 " << f2(m.peakDb) << " dB | Crest " << f1(m.crestDb) << " dB | 质心 " << f1(m.centroidHz / 1000.0)
              << " kHz | 低频 " << f1(m.lowRatio * 100.0) << "% | 宽度 " << f2(m.stereoWidth) << " | 尾音 " << f1(m.tailRmsDb)
              << " dB | 边界 " << f1(m.boundaryJumpDb) << " dB / " << f1(m.boundaryStepRatio) << "× | 削波 " << m.clipSamples << "\n";
        }
        r << "说明：由本地轻量规则/统计打分器计算（纯 C++/JUCE、离线、无外部依赖）；结构与 Hook 为规则统计分，并非训练模型；"
             "若要真实训练结构/Hook 评分模型，需要 100–300 组人工标注对照数据，本版本不虚构训练集。";
        rep.report = r;
        return rep;
    }

// =====================================================================
    //  2.9.0 乐句切点分析（纯 CPU，直接复用 Demucs 的人声分轨）
    //  默认轻量模式：在人声轨上检测“能量谷”（字间/换气处的低能量瞬间），
    //  把段落源切点吸附到谷底，保证不在长音或字中间硬切；语义整句边界由可选 Whisper 精修。
    // =====================================================================
    struct VocalValley
    {
        double centerSec = 0.0, leftSec = 0.0, rightSec = 0.0, depthDb = 0.0;
    };

    struct VocalPhraseMap
    {
        std::vector<VocalValley> valleys;
        std::vector<double> whisperCuts;   // 2.9.0-2：Whisper 精修得到的语义乐句边界（秒）
        bool whisperRefined = false;
        bool valid = false;
        double totalSec = 0.0;

        bool isSafe(double t) const
        {
            for (const auto& v : valleys)
                if (t >= v.leftSec + 0.008 && t <= v.rightSec - 0.008) return true;
            return false;
        }
        const VocalValley* nearest(double t, double lo, double hi) const
        {
            const VocalValley* best = nullptr;
            double bestD = 1.0e9;
            for (const auto& v : valleys)
            {
                if (v.centerSec < lo || v.centerSec > hi) continue;
                const double d = std::fabs(v.centerSec - t) - juce::jmin(0.20, v.depthDb) * 0.010;
                if (d < bestD) { bestD = d; best = &v; }
            }
            return best;
        }
    };

    static VocalPhraseMap analyzeVocalPhraseMap(const juce::AudioBuffer<float>* vocal, double sr)
    {
        VocalPhraseMap map;
        if (!vocal || vocal->getNumSamples() <= 0) return map;
        const int N = vocal->getNumSamples();
        const int chs = juce::jmax(1, vocal->getNumChannels());
        const double hop = 0.01;
        const int hopN = juce::jmax(1, (int)std::llround(hop * sr));
        const int winN = juce::jmax(hopN, (int)std::llround(0.04 * sr));
        const int frames = N / hopN;
        if (frames < 100) return map;
        map.totalSec = (double)N / sr;

        // 40ms 滑窗 RMS（前缀和，3 分钟约 2 万帧，全程毫秒级）
        std::vector<double> pref((size_t)N + 1, 0.0);
        for (int i = 0; i < N; ++i)
        {
            double s = 0.0;
            for (int ch = 0; ch < chs; ++ch)
            {
                const float v = vocal->getSample(ch, i);
                s += (double)v * (double)v;
            }
            pref[(size_t)i + 1] = pref[(size_t)i] + s / (double)chs;
        }
        std::vector<float> env((size_t)frames, -90.0f);
        for (int f = 0; f < frames; ++f)
        {
            const int c = f * hopN + hopN / 2;
            const int a = juce::jlimit(0, N - 1, c - winN / 2);
            const int b = juce::jlimit(0, N, c + winN / 2);
            const double e = (b > a) ? (pref[(size_t)b] - pref[(size_t)a]) / (double)(b - a) : 0.0;
            env[(size_t)f] = (float)(20.0 * std::log10(std::sqrt(juce::jmax(0.0, e)) + 1.0e-7));
        }
        // 50ms 滑动平均，抹掉单帧抖动
        std::vector<float> sm((size_t)frames, -90.0f);
        for (int f = 0; f < frames; ++f)
        {
            float s = 0.0f; int c = 0;
            for (int k = -2; k <= 2; ++k)
            {
                const int j = f + k;
                if (j >= 0 && j < frames) { s += env[(size_t)j]; ++c; }
            }
            sm[(size_t)f] = s / (float)juce::jmax(1, c);
        }
        // 前后 0.75s 局部峰值（O(F*W)，3 分钟约 300 万次比较）
        const int W = (int)std::llround(0.75 / hop);
        std::vector<float> localMax((size_t)frames, -90.0f);
        for (int f = 0; f < frames; ++f)
        {
            float m = -120.0f;
            const int a = juce::jmax(0, f - W), b = juce::jmin(frames - 1, f + W);
            for (int j = a; j <= b; ++j) m = juce::jmax(m, sm[(size_t)j]);
            localMax[(size_t)f] = m;
        }
        // 候选能量谷：相对局部峰值下陷 ≥ 6 dB，±0.12s 内为局部最小，谷宽 ≥ 50ms
        struct Cand { int f = 0; float depth = 0.0f; int l = 0, r = 0; };
        std::vector<Cand> cands;
        const float kProminenceDb = 6.0f;
        for (int f = W; f < frames - W; ++f)
        {
            if (sm[(size_t)f] > localMax[(size_t)f] - kProminenceDb) continue;
            float nearMin = 1.0e9f;
            const int a = juce::jmax(0, f - 12), b = juce::jmin(frames - 1, f + 12);
            for (int j = a; j <= b; ++j) nearMin = juce::jmin(nearMin, sm[(size_t)j]);
            if (sm[(size_t)f] > nearMin + 0.05f) continue;
            const float thr = localMax[(size_t)f] - 3.0f;
            int l = f, r = f;
            while (l > 0 && sm[(size_t)(l - 1)] < thr && f - l < 45) --l;
            while (r < frames - 1 && sm[(size_t)(r + 1)] < thr && r - f < 45) ++r;
            if ((double)(r - l) * hop < 0.045) continue;
            cands.push_back({ f, localMax[(size_t)f] - sm[(size_t)f], l, r });
        }
        if (cands.size() < 3) return map;

        // 按深度做轻度非极大值抑制：0.12s 内只保留最深的谷；
        // 不能用 0.45s 这种大间隔，否则乐句边界附近的谷会被相邻音节里的深谷吃掉。
        std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.depth > b.depth; });
        std::vector<Cand> picked;
        for (const auto& c : cands)
        {
            bool clash = false;
            for (const auto& p : picked)
                if (std::abs(c.f - p.f) <= 12) { clash = true; break; }
            if (!clash) picked.push_back(c);
        }
        std::sort(picked.begin(), picked.end(), [](const Cand& a, const Cand& b) { return a.f < b.f; });
        for (const auto& c : picked)
        {
            VocalValley v;
            v.centerSec = ((double)c.f * (double)hopN + hopN * 0.5) / sr;
            v.leftSec = (double)c.l * hop;
            v.rightSec = (double)c.r * hop;
            v.depthDb = (double)c.depth;
            map.valleys.push_back(v);
        }
        map.valid = map.valleys.size() >= 3;
        return map;
    }

struct PhraseAlignResult
    {
        double startSec = 0.0, endSec = 0.0;
        double shiftSec = 0.0, trimSec = 0.0;
        bool aligned = false;
    };

    // 在目标时长 D 内找一对源切点 [s,e]：
    //  - 默认轻量模式：优先落在人声能量谷（depth/width 越大越安全）；
    //  - Whisper 精修模式：优先落在 Whisper 语义乐句边界，找不到再退回能量谷。
    static PhraseAlignResult alignToPhraseWindow(const VocalPhraseMap& map, double nominalStart, double nominalEnd,
                                                 double maxStartBack, double maxStartFwd,
                                                 double maxEndBack, double maxEndFwd,
                                                 double minLenRatio = 0.72)
    {
        PhraseAlignResult out;
        out.startSec = nominalStart; out.endSec = nominalEnd;
        if (!map.valid) return out;
        const double dur = juce::jmax(0.2, nominalEnd - nominalStart);
        const double minLen = dur * juce::jlimit(0.2, 1.0, minLenRatio);

        struct Cand { double t = 0.0, depth = 0.0; };
        auto solve = [&](const std::vector<Cand>& starts, const std::vector<Cand>& ends, bool& found,
                         double& outS, double& outE) -> double
        {
            found = false; outS = nominalStart; outE = nominalEnd;
            double bestScore = -1.0e18;
            for (const auto& s : starts)
            {
                for (const auto& e : ends)
                {
                    const double len = e.t - s.t;
                    if (len < minLen || len > dur + 0.06) continue;
                    const double trim = juce::jmax(0.0, dur - len);
                    const double score = len * 1.5 - std::fabs(s.t - nominalStart) * 2.0
                                       - std::fabs(e.t - nominalEnd) * 1.5 - trim * 1.3
                                       + juce::jmin(18.0, 0.5 * (s.depth + e.depth)) * 0.018;
                    if (score > bestScore) { bestScore = score; outS = s.t; outE = e.t; found = true; }
                }
            }
            return bestScore;
        };

        // 1) Whisper 语义乐句边界（如启用且解析成功）
        if (map.whisperRefined && map.whisperCuts.size() >= 2)
        {
            std::vector<Cand> starts, ends;
            for (double t : map.whisperCuts)
            {
                if (t >= nominalStart - maxStartBack && t <= nominalStart + maxStartFwd) starts.push_back({ t, 12.0 });
                if (t >= nominalEnd - maxEndBack && t <= nominalEnd + maxEndFwd) ends.push_back({ t, 12.0 });
            }
            bool found = false; double bs = 0.0, be = 0.0;
            if (!starts.empty() && !ends.empty())
                solve(starts, ends, found, bs, be);
            if (found)
            {
                out.startSec = bs; out.endSec = be;
                out.shiftSec = bs - nominalStart;
                out.trimSec = juce::jmax(0.0, dur - (be - bs));
                out.aligned = true;
                return out;
            }
        }

        // 2) 人声能量谷（默认轻量模式 / 精修窗口内没有乐句边界时的兜底）
        {
            std::vector<Cand> starts, ends;
            if (map.isSafe(nominalStart)) starts.push_back({ nominalStart, 8.0 });
            if (map.isSafe(nominalEnd)) ends.push_back({ nominalEnd, 8.0 });
            for (const auto& v : map.valleys)
            {
                if (v.centerSec >= nominalStart - maxStartBack && v.centerSec <= nominalStart + maxStartFwd)
                    starts.push_back({ v.centerSec, v.depthDb });
                if (v.centerSec >= nominalEnd - maxEndBack && v.centerSec <= nominalEnd + maxEndFwd)
                    ends.push_back({ v.centerSec, v.depthDb });
            }
            bool found = false; double bs = 0.0, be = 0.0;
            if (!starts.empty() && !ends.empty())
                solve(starts, ends, found, bs, be);
            if (found && be > bs + 0.15)
            {
                out.startSec = bs; out.endSec = be;
                out.shiftSec = bs - nominalStart;
                out.trimSec = juce::jmax(0.0, dur - (be - bs));
                out.aligned = true;
                return out;
            }
        }

        // 3) 实在找不到成对窗口时：起点吸附到最近谷底，终点也尽量吸附到最近谷底（允许略微缩短句尾留白），
        //    避免在长音/字中间硬切，也避免只对齐起点而句尾仍落在人声长音上。
        if (!map.isSafe(nominalStart))
        {
            if (const auto* v = map.nearest(nominalStart, nominalStart - maxStartBack, nominalStart + maxStartFwd))
            {
                const double s = v->centerSec;
                if (s < nominalEnd - dur * 0.5)
                {
                    double e = juce::jmin(nominalEnd, s + dur);
                    const auto* ev = map.nearest(e, e - maxEndBack, e + maxEndFwd);
                    if (ev != nullptr && ev->centerSec > s + dur * 0.5) e = ev->centerSec;
                    if (e > s + 0.15)
                    {
                        out.startSec = s; out.endSec = e;
                        out.shiftSec = s - nominalStart; out.trimSec = juce::jmax(0.0, dur - (e - s));
                        out.aligned = true;
                    }
                }
            }
        }
        // 3b) 起点已在安全谷底但终点不在：同样把终点吸附到最近谷底，保证句尾不硬切字
        if (!map.isSafe(nominalEnd))
        {
            const double e0 = out.aligned ? out.endSec : nominalEnd;
            if (const auto* ev = map.nearest(e0, e0 - maxEndBack, e0 + maxEndFwd))
            {
                const double s0 = out.aligned ? out.startSec : nominalStart;
                if (ev->centerSec > s0 + 0.15 && ev->centerSec <= nominalEnd + maxEndFwd)
                {
                    out.startSec = s0; out.endSec = ev->centerSec;
                    out.shiftSec = s0 - nominalStart;
                    out.trimSec = juce::jmax(0.0, dur - (out.endSec - out.startSec));
                    out.aligned = true;
                }
            }
        }
        (void)minLen;
        return out;
    }

    // ===================== 2.9.0-2：可选 Whisper 切点精修（默认关闭） =====================
    struct WhisperRefineInfo
    {
        bool ok = false;
        bool cacheHit = false;
        int cutCount = 0;
        double elapsedMs = 0.0;
        juce::String detail;
    };

    static bool whisperSegmentHasVocal(const juce::AudioBuffer<float>& v, double sr, double t0, double t1)
    {
        const int N = v.getNumSamples();
        const int a = juce::jlimit(0, juce::jmax(0, N - 1), (int)(t0 * sr));
        const int b = juce::jlimit(a + 1, N, (int)(t1 * sr));
        if (b <= a) return false;
        const int chs = juce::jmax(1, v.getNumChannels());
        const int stride = juce::jmax(1, (b - a) / 240);
        double sum = 0.0; int cnt = 0;
        for (int i = a; i < b; i += stride)
        {
            double m = 0.0;
            for (int c = 0; c < chs; ++c) { const double x = v.getSample(c, i); m += x * x; }
            sum += m / (double)chs; ++cnt;
        }
        const double rms = cnt > 0 ? std::sqrt(sum / (double)cnt) : 0.0;
        return rms > 0.0028; // 约 -51 dBFS 以下视为无人声，过滤纯伴奏段的 Whisper 幻觉
    }

    static bool isWhisperHallucinationText(const juce::String& text)
    {
        static const char* bad[] = { "作词", "作曲", "字幕", "订阅", "点赞", "谢谢", "请不吝", "翻译", "校对", "字幕由" };
        for (auto* b : bad)
            if (text.contains(juce::String::fromUTF8(b))) return true;
        return false;
    }

    static std::vector<double> parseWhisperCuts(const juce::File& jsonFile, const juce::AudioBuffer<float>& vocals, double sr, const std::vector<VocalValley>& valleys)
    {
        std::vector<double> raw;
        const auto root = juce::JSON::parse(jsonFile.loadFileAsString());
        const juce::var trVar = root.getProperty("transcription", juce::var());
        auto* arr = trVar.getArray();
        if (arr == nullptr) return raw;
        const double totalSec = (double)vocals.getNumSamples() / juce::jmax(1.0, sr);
        for (const auto& seg : *arr)
        {
            auto* o = seg.getDynamicObject();
            if (o == nullptr) continue;
            const auto offs = o->getProperty("offsets");
            const double from = (double)offs.getProperty("from", 0) * 0.001;
            const double to = (double)offs.getProperty("to", 0) * 0.001;
            const auto text = o->getProperty("text").toString().trim();
            if (text.isEmpty() || isWhisperHallucinationText(text)) continue;
            if (to - from < 0.08 || to - from > 20.0) continue;
            if (from < 0.3 || to > totalSec - 0.3) continue;
            if (!whisperSegmentHasVocal(vocals, sr, from, to)) continue;
            raw.push_back(from);
            raw.push_back(to);
        }
        std::sort(raw.begin(), raw.end());
        // Whisper base 的中文分段常落在词中，不能盲信其时间戳。
        // 只保留能吸附到人声能量谷（±0.35s）的分段边界，并落回谷底，避免切在字/词中间。
        std::vector<double> cuts;
        for (double t : raw)
        {
            if (t < 0.8 || t > totalSec - 0.8) continue;
            double best = -1.0, bestDist = 0.351;
            for (const auto& vv : valleys)
            {
                const double v = vv.centerSec;
                const double d = std::abs(v - t);
                if (d < bestDist) { bestDist = d; best = v; }
            }
            if (best < 0.0) continue;
            if (cuts.empty() || best - cuts.back() >= 0.15) cuts.push_back(best);
        }
        return cuts;
    }

    static bool refinePhraseMapWithWhisper(VocalPhraseMap& map, const juce::AudioBuffer<float>& vocals, double sr,
                                           const juce::File& cacheDirIn, const juce::File& modelsDir,
                                           WhisperRefineInfo& info, std::function<bool()> cancelled)
    {
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        info = WhisperRefineInfo();
        juce::File cacheDir = cacheDirIn;
        if (cacheDir.getFullPathName().isEmpty())
            cacheDir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                           .getChildFile("ShengLanStudio").getChildFile("remix_cache");
        cacheDir.createDirectory();

        // 以人声分轨内容做缓存键：源音频/分轨不变时，再次混音直接复用 Whisper 结果
        uint64_t h = 1469598103934665603ull;
        auto mixBytes = [&](const void* data, size_t n)
        {
            const auto* p = (const unsigned char*)data;
            for (size_t i = 0; i < n; ++i) { h ^= (uint64_t)p[i]; h *= 1099511628211ull; }
        };
        const int nSamples = vocals.getNumSamples();
        const int nCh = vocals.getNumChannels();
        mixBytes(&sr, sizeof(sr));
        mixBytes(&nSamples, sizeof(nSamples));
        mixBytes(&nCh, sizeof(nCh));
        for (int c = 0; c < nCh; ++c) mixBytes(vocals.getReadPointer(c), (size_t)nSamples * sizeof(float));
        const juce::String hashHex = juce::String::toHexString((juce::int64)h).paddedLeft('0', 16);

        const juce::File cacheFile = cacheDir.getChildFile("whisper_base_" + hashHex + ".json");
        if (cacheFile.existsAsFile())
        {
            const auto cuts = parseWhisperCuts(cacheFile, vocals, sr, map.valleys);
            if (cuts.size() >= 2)
            {
                map.whisperCuts = cuts; map.whisperRefined = true; map.valid = true;
                info.ok = true; info.cacheHit = true; info.cutCount = (int)cuts.size();
                info.elapsedMs = juce::Time::getMillisecondCounterHiRes() - t0;
                info.detail = "命中缓存";
                return true;
            }
        }

        const juce::File cli = modelsDir.getChildFile("whisper").getChildFile("whisper-cli.exe");
        const juce::File model = modelsDir.getChildFile("whisper").getChildFile("ggml-base.bin");
        if (!cli.existsAsFile() || !model.existsAsFile())
        {
            info.detail = "未找到 whisper-cli.exe / ggml-base.bin，已回退能量谷切点";
            return false;
        }

        const juce::File tmpDir = cacheDir.getChildFile("tmp");
        tmpDir.createDirectory();
        const juce::File wavFile = tmpDir.getChildFile("vocals_" + hashHex + ".wav");
        wavFile.deleteFile();
        {
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::FileOutputStream> os(wavFile.createOutputStream());
            if (os == nullptr)
            {
                info.detail = "无法写入人声临时 WAV，已回退能量谷切点";
                return false;
            }
            std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(
                os.get(), sr, (unsigned int)juce::jmax(1, nCh), 16, {}, 0));
            if (writer == nullptr)
            {
                info.detail = "无法创建人声临时 WAV 写入器，已回退能量谷切点";
                return false;
            }
            os.release();
            writer->writeFromAudioSampleBuffer(vocals, 0, nSamples);
        }

        const juce::File prefix = tmpDir.getChildFile("vocals_" + hashHex);
        const juce::File jsonOut(prefix.getFullPathName() + ".json");
        jsonOut.deleteFile();
        juce::StringArray cmd;
        cmd.add(cli.getFullPathName());
        cmd.add("-m"); cmd.add(model.getFullPathName());
        cmd.add("-f"); cmd.add(wavFile.getFullPathName());
        cmd.add("-t"); cmd.add(juce::String(juce::jlimit(2, 6, juce::jmax(1, (int)std::thread::hardware_concurrency()))));
        cmd.add("-l"); cmd.add("zh");
        cmd.add("-mc"); cmd.add("0");
        cmd.add("-np");
        cmd.add("-oj"); cmd.add("-ojf");
        cmd.add("-of"); cmd.add(prefix.getFullPathName());

        juce::ChildProcess proc;
        if (!proc.start(cmd))
        {
            info.detail = "Whisper 进程启动失败，已回退能量谷切点";
            wavFile.deleteFile();
            return false;
        }
        bool wasCancelled = false;
        while (proc.isRunning())
        {
            char drain[4096];
            while (proc.readProcessOutput(drain, (int)sizeof(drain)) > 0) {}
            if (cancelled && cancelled()) { proc.kill(); wasCancelled = true; break; }
            juce::Thread::sleep(100);
        }
        const bool exitOk = (!wasCancelled) && proc.getExitCode() == 0;
        std::vector<double> cuts;
        if (exitOk && jsonOut.existsAsFile())
            cuts = parseWhisperCuts(jsonOut, vocals, sr, map.valleys);

        if (cuts.size() >= 2)
        {
            if (!jsonOut.copyFileTo(cacheFile)) { /* 缓存写失败不影响本次结果 */ }
            if (jsonOut.existsAsFile()) jsonOut.deleteFile();
            wavFile.deleteFile();
            map.whisperCuts = cuts; map.whisperRefined = true; map.valid = true;
            info.ok = true; info.cacheHit = false; info.cutCount = (int)cuts.size();
            info.elapsedMs = juce::Time::getMillisecondCounterHiRes() - t0;
            info.detail = "Whisper base 已识别 " + juce::String((int)cuts.size()) + " 个乐句边界";
            return true;
        }
        // 失败时保留 WAV/JSON 供排查（下次运行会覆盖），不删除
        info.detail = wasCancelled ? juce::String("已取消")
                                   : juce::String("Whisper 未返回有效乐句边界（退出码 ")
                                         + juce::String((int)proc.getExitCode())
                                         + (jsonOut.existsAsFile() ? "，JSON 已生成但未解析出边界" : "，未生成 JSON 文件")
                                         + "，WAV=" + juce::String((int)wavFile.getSize())
                                         + "B，前缀=" + prefix.getFullPathName()
                                         + "），已回退能量谷切点";
        jsonOut.deleteFile();
        wavFile.deleteFile();
        return false;
    }

// ===================== 2.9.0-3：Demucs 四轨缓存（按源音频内容哈希复用） =====================
    static juce::File resolveRemixCacheDir(const juce::File& in)
    {
        if (in.getFullPathName().isNotEmpty()) return in;
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                   .getChildFile("ShengLanStudio").getChildFile("remix_cache");
    }

    static juce::String audioBufferHashHex(const juce::AudioBuffer<float>& buf, double sr)
    {
        uint64_t h = 1469598103934665603ull;
        auto mixBytes = [&](const void* data, size_t n)
        {
            const auto* p = (const unsigned char*)data;
            for (size_t i = 0; i < n; ++i) { h ^= (uint64_t)p[i]; h *= 1099511628211ull; }
        };
        const int nSamples = buf.getNumSamples();
        const int nCh = buf.getNumChannels();
        mixBytes(&sr, sizeof(sr));
        mixBytes(&nSamples, sizeof(nSamples));
        mixBytes(&nCh, sizeof(nCh));
        for (int c = 0; c < nCh; ++c) mixBytes(buf.getReadPointer(c), (size_t)nSamples * sizeof(float));
        return juce::String::toHexString((juce::int64)h).paddedLeft('0', 16);
    }

    static juce::File stemCacheDirFor(const juce::File& cacheDir, const juce::AudioBuffer<float>& stereo, double sr)
    {
        return resolveRemixCacheDir(cacheDir).getChildFile("stems").getChildFile("h_" + audioBufferHashHex(stereo, sr));
    }

    static bool loadStemCache(const juce::File& dir, int expectedSamples, std::map<juce::String, juce::AudioBuffer<float>>& stems)
    {
        if (!dir.getChildFile("complete.txt").existsAsFile()) return false;
        static const char* names[4] = { "drums", "bass", "other", "vocals" };
        std::map<juce::String, juce::AudioBuffer<float>> loaded;
        juce::WavAudioFormat wav;
        for (auto* n : names)
        {
            const auto f = dir.getChildFile(juce::String(n) + ".wav");
            if (!f.existsAsFile()) return false;
            std::unique_ptr<juce::FileInputStream> is(f.createInputStream());
            if (is == nullptr) return false;
            std::unique_ptr<juce::AudioFormatReader> r(wav.createReaderFor(is.release(), true));
            if (r == nullptr || (int)r->sampleRate != 44100 || r->numChannels < 2
                || (int)r->lengthInSamples != expectedSamples) return false;
            juce::AudioBuffer<float> b(2, expectedSamples);
            if (!r->read(&b, 0, expectedSamples, 0, true, true)) return false;
            loaded[juce::String(n)] = std::move(b);
        }
        stems = std::move(loaded);
        return true;
    }

    static bool saveStemCache(const juce::File& dir, const std::map<juce::String, juce::AudioBuffer<float>>& stems)
    {
        if (!dir.createDirectory()) return false;
        dir.getChildFile("complete.txt").deleteFile();
        static const char* names[4] = { "drums", "bass", "other", "vocals" };
        juce::WavAudioFormat wav;
        for (auto* n : names)
        {
            const auto it = stems.find(n);
            if (it == stems.end()) return false;
            const auto f = dir.getChildFile(juce::String(n) + ".wav");
            f.deleteFile();
            std::unique_ptr<juce::FileOutputStream> os(f.createOutputStream());
            if (os == nullptr) return false;
            std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(
                os.get(), 44100.0, (unsigned int)juce::jmax(1, it->second.getNumChannels()), 16, {}, 0));
            if (w == nullptr) return false;
            os.release();
            if (!w->writeFromAudioSampleBuffer(it->second, 0, it->second.getNumSamples())) return false;
        }
        dir.getChildFile("complete.txt").replaceWithText("shenglan-stem-cache v1\n");
        return true;
    }

} // anonymous namespace

    juce::String remixPresetDisplayName(const juce::String& presetId)
    {
        if (presetId == "ethereal") return "空灵氛围优先（延长 Breakdown）";
        if (presetId == "club") return "高能 Club（强化电子鼓组）";
        return "标准 DJ Drop（完整手法）";
    }

    static int remixMainBarsFor(int nBars)
    {
        if (nBars < 12) return 2;   // 短素材（如 8 小节）改用 2 小节段落，避免 4 小节块被反复整块复制
        if (nBars < 32) return 4;
        return 8;
    }

    static int remixBuildBarsFor(int nBars)
    {
        const int mb = remixMainBarsFor(nBars);
        return mb >= 8 ? 4 : (mb >= 4 ? 2 : 1);
    }

    RemixQuickAnalysis analyzeRemixBeats(const juce::AudioBuffer<float>& source, int sampleRate, double maxSeconds)
    {
        RemixQuickAnalysis res;
        if (source.getNumSamples() <= 0 || sampleRate <= 0) return res;
        juce::AudioBuffer<float> stereo = NeuralProcessor::resampleBuffer(source, sampleRate, (int)kRemixSr, 2);
        if (maxSeconds > 0.0)
        {
            const int cut = juce::jmin(stereo.getNumSamples(), (int)(maxSeconds * kRemixSr));
            juce::AudioBuffer<float> trimmed(2, cut);
            trimmed.clear();
            for (int ch = 0; ch < 2; ++ch) trimmed.copyFrom(ch, 0, stereo, ch, 0, cut);
            stereo = std::move(trimmed);
        }
        BeatAnalysis a;
        doBeatAnalysis(stereo, kRemixSr, a);
        res.ok = a.nBars >= 4;
        res.bpm = a.bpm; res.confidence = a.confidence; res.beatOffsetSec = a.beat0Sec;
        res.bars = a.nBars; res.durationSec = a.durationSec;
        const int mainBars = remixMainBarsFor(a.nBars);
        int bestStart = 0; double bestE = -1.0;
        for (int s = 0; s + mainBars <= a.nBars; ++s)
        {
            const double m = windowMean(a.barEnergy, s, mainBars);
            if (m > bestE) { bestE = m; bestStart = s; }
        }
        res.peakWindowStartBar = bestStart;
        res.peakBarEnergy = (float)bestE;
        return res;
    }

    RemixResult runDjRemix(const RemixRequest& request, ProjectStore& store, NeuralProcessor& neural,
                           std::function<void(const RemixEvent&)> onEvent, std::atomic<bool>* cancel)
    {
        RemixResult result;
        result.preset = request.preset;
        Emitter em;
        em.cb = onEvent;
        constexpr int kSteps = 7;
        auto cancelled = [&]() { return cancel != nullptr && cancel->load(); };
        auto fail = [&](const juce::String& msg, int step, float overall) -> RemixResult
        {
            result.ok = false; result.error = msg;
            em.progress(step, kSteps, 0.0f, overall, "DJ Remix 中止", msg, 2, true, "失败：" + msg);
            result.logs = em.lines;
            return result;
        };

        em.progress(0, kSteps, 0.02f, 0.01f, "解析音频与节拍",
                    "读取音频并重采样到 44.1 kHz", 0, true,
                    "开始 DJ Remix：" + (request.sourceName.isNotEmpty() ? request.sourceName : juce::String("未命名音频"))
                        + " · 预设：" + remixPresetDisplayName(request.preset));
        if (request.source.getNumSamples() <= 0 || request.sampleRate <= 0)
            return fail("音频源为空", 0, 0.01f);
        if (!neural.hasDemucsModel())
            return fail("找不到分轨模型 htdemucs_fp16weights.onnx，请确认 models 目录完整", 1, 0.12f);

        // ---------------- Step 0: 加载 / 重采样 ----------------
        juce::AudioBuffer<float> stereo = NeuralProcessor::resampleBuffer(request.source, request.sampleRate, (int)kRemixSr, 2);
        if (request.maxSeconds > 0.0)
        {
            const int cut = juce::jmin(stereo.getNumSamples(), (int)(request.maxSeconds * kRemixSr));
            juce::AudioBuffer<float> trimmed(2, cut); trimmed.clear();
            for (int ch = 0; ch < 2; ++ch) trimmed.copyFrom(ch, 0, stereo, ch, 0, cut);
            stereo = std::move(trimmed);
        }
        const double sourceDuration = (double)stereo.getNumSamples() / kRemixSr;
        em.progress(0, kSteps, 0.55f, 0.035f, "解析音频与节拍",
                    "音频 " + fmtDuration(sourceDuration) + "，开始提取频谱通量与节拍网格…", 0, true,
                    "音频已标准化：" + fmtDuration(sourceDuration) + " / 44.1 kHz / 立体声");
        if (cancelled()) { result.cancelled = true; return fail("已取消", 0, 0.05f); }

        // ---------------- Step 0 后半：节拍分析 ----------------
        BeatAnalysis analysis;
        doBeatAnalysis(stereo, kRemixSr, analysis);
        result.bpm = analysis.bpm;
        result.bpmConfidence = analysis.confidence;
        result.beatOffsetSec = analysis.beat0Sec;
        result.durationSec = sourceDuration;
        result.sampleRate = (int)kRemixSr;
        if (analysis.nBars < 4 || analysis.bpm < 40.0)
            return fail("音频太短或节拍不明显（至少需要 4 个完整小节）", 0, 0.06f);
        em.progress(0, kSteps, 0.80f, 0.055f, "解析音频与节拍",
                    "节拍网格锁定：BPM " + juce::String(analysis.bpm, 1) + " · 相位偏移 "
                        + juce::String(analysis.beat0Sec * 1000.0, 0) + " ms · 共 " + juce::String(analysis.nBars) + " 小节",
                    1, true,
                    "节拍检测完成：BPM " + juce::String(analysis.bpm, 1) + "（置信度 " + juce::String(analysis.confidence * 100.0f, 0)
                        + "%），共 " + juce::String(analysis.nBars) + " 个 4/4 小节，首拍相位 "
                        + juce::String(analysis.beat0Sec * 1000.0, 0) + " ms（首拍校验旋转 " + juce::String(analysis.downbeatRotation)
                        + " 拍 / 低频重音对比 " + juce::String(analysis.downbeatLowContrast, 2)
                        + "×）；网格漂移 " + juce::String(analysis.gridDriftBeats * analysis.beatSec * 1000.0, 0)
                        + " ms（稳定度 " + juce::String(analysis.gridStability, 2) + "）；调性 "
                        + keyNameFor(analysis.keyTonic, analysis.keyMajor) + "（置信度 "
                        + juce::String(analysis.keyConfidence * 100.0f, 0) + "%）");

        // ---------------- Step 1: Demucs 分轨 ----------------
        const int nBars = analysis.nBars;
        const bool longSong = nBars >= 32;
        const int mainBars = remixMainBarsFor(nBars);
        const int buildBars = remixBuildBarsFor(nBars);
        const int phrase = mainBars >= 8 ? 4 : 2;
        auto phraseCandidates = [&](int lengthBars)
        {
            std::vector<int> c;
            for (int s = 0; s + lengthBars <= nBars; s += phrase) c.push_back(s);
            if (c.empty())
                for (int s = 0; s + lengthBars <= nBars; ++s) c.push_back(s);
            return c;
        };

        // 先粗略找全曲主 Drop 窗口，用于分轨期间的日志
        int peakStart = 0; double peakMean = -1.0;
        for (int s : phraseCandidates(mainBars))
        {
            const double m = windowMean(analysis.barEnergy, s, mainBars);
            if (m > peakMean) { peakMean = m; peakStart = s; }
        }
        if (peakMean < 0.0) { peakStart = 0; peakMean = windowMean(analysis.barEnergy, 0, mainBars); }
        em.progress(1, kSteps, 0.01f, 0.075f, "分离人声与分轨",
                    "启动 HT-Demucs 神经网络：提取人声 / 鼓组 / 贝斯 / 其他", 0, true,
                    "启动 HT-Demucs 分轨：提取人声、鼓组、贝斯与其他乐器（首次运行需加载模型）");
        if (cancelled()) { result.cancelled = true; return fail("已取消", 1, 0.08f); }
std::map<juce::String, juce::AudioBuffer<float>> stems;
        juce::String sepErr;
        float lastSepP = -1.0f;
        bool sepOk = false;
        juce::String sepBackend;
        const juce::File stemDir = stemCacheDirFor(request.cacheDir, stereo, kRemixSr);
        if (request.useStemCache && loadStemCache(stemDir, stereo.getNumSamples(), stems))
        {
            sepOk = true;
            sepBackend = "分轨缓存";
            em.progress(1, kSteps, 0.99f, 0.54f, "分离人声与分轨",
                        "分轨缓存命中：按音频内容哈希复用上次 Demucs 四轨，跳过神经网络分轨", 1, true,
                        "分轨缓存命中（2.9.0-3）：音频内容哈希一致，直接复用上次 Demucs 四轨，跳过约 2 分钟神经网络分轨；缓存键 " + stemDir.getFileName());
        }
        else
        {
            sepOk = neural.separateStems(stereo, (int)kRemixSr, stems,
                [&](float p, const juce::String& msg)
                {
                    p = juce::jlimit(0.0f, 1.0f, p);
                    const float overall = 0.075f + 0.48f * p;
                    if (p - lastSepP >= 0.045f || p >= 0.999f)
                    {
                        lastSepP = p;
                        em.progress(1, kSteps, p, overall, "分离人声与分轨",
                                    "HT-Demucs 推理中 " + juce::String((int)std::llround(p * 100.0f)) + "% · " + msg, 0, false);
                    }
                    else if (onEvent)
                    {
                        RemixEvent e; e.step = 1; e.stepCount = kSteps; e.stepProgress = p; e.overallProgress = overall;
                        e.title = "分离人声与分轨";
                        e.detail = "HT-Demucs 推理中 " + juce::String((int)std::llround(p * 100.0f)) + "% · " + msg;
                        e.elapsedSec = juce::Time::getMillisecondCounterHiRes() * 0.001 - em.t0;
                        onEvent(e);
                    }
                }, sepErr, request.useGpu);
            sepBackend = neural.separationBackendInfo();
            if (sepOk)
            {
                bool cached = false;
                if (request.useStemCache)
                    cached = saveStemCache(stemDir, stems);
                em.progress(1, kSteps, 1.0f, 0.553f, "分离人声与分轨",
                            "分轨完成 · " + sepBackend, 1, true,
                            "分轨设备：" + sepBackend + "（" + (request.useGpu ? juce::String("已开启 GPU 加速，失败自动回退 CPU") : juce::String("CPU 模式"))
                                + "）" + (cached ? "；四轨已写入分轨缓存，下次同一音频直接复用"
                                                : (request.useStemCache ? "；分轨缓存写入失败（不影响本次结果）" : "；分轨缓存已关闭")));
            }
        }
        if (cancelled()) { result.cancelled = true; return fail("已取消", 1, 0.5f); }
        if (!sepOk)

            return fail("分轨失败：" + (sepErr.isNotEmpty() ? sepErr : juce::String("未知错误")), 1, 0.5f);
        if (const auto dumpDir = juce::SystemStats::getEnvironmentVariable("SHENGLAN_DUMP_STEMS", {}); dumpDir.isNotEmpty())
        {
            juce::File dir(dumpDir);
            dir.createDirectory();
            juce::WavAudioFormat dumpWav;
            for (auto& kv : stems)
            {
                auto outFile = dir.getChildFile(kv.first + ".wav");
                outFile.deleteFile();
                if (auto os = std::unique_ptr<juce::FileOutputStream>(outFile.createOutputStream()))
                {
                    if (auto w = std::unique_ptr<juce::AudioFormatWriter>(dumpWav.createWriterFor(
                            os.get(), (double)kRemixSr, (unsigned int)kv.second.getNumChannels(), 24, {}, 0)))
                    {
                        os.release();
                        w->writeFromAudioSampleBuffer(kv.second, 0, kv.second.getNumSamples());
                    }
                }
            }
        }

        const juce::AudioBuffer<float>* stemVocals = stems.count("vocals") ? &stems["vocals"] : nullptr;
        const juce::AudioBuffer<float>* stemDrums = stems.count("drums") ? &stems["drums"] : nullptr;
        const juce::AudioBuffer<float>* stemBass = stems.count("bass") ? &stems["bass"] : nullptr;
        const juce::AudioBuffer<float>* stemOther = stems.count("other") ? &stems["other"] : nullptr;
        const bool hasVocals = stemVocals && slicePeak(*stemVocals, 0, stemVocals->getNumSamples()) > 1.0e-4f;
        const bool hasDrums = stemDrums && slicePeak(*stemDrums, 0, stemDrums->getNumSamples()) > 1.0e-4f;
        const bool hasBass = stemBass && slicePeak(*stemBass, 0, stemBass->getNumSamples()) > 1.0e-4f;
        const bool hasOther = stemOther && slicePeak(*stemOther, 0, stemOther->getNumSamples()) > 1.0e-4f;
        // 2.9.0：轻量乐句切点分析（只读人声分轨，约几毫秒 CPU，不跑第二个神经网络）
        const auto phraseT0 = juce::Time::getMillisecondCounterHiRes();
        VocalPhraseMap phraseMap = hasVocals ? analyzeVocalPhraseMap(stemVocals, kRemixSr) : VocalPhraseMap();
        const double phraseMs = juce::Time::getMillisecondCounterHiRes() - phraseT0;
        // 2.9.0-2：可选 Whisper 精修（默认关闭；按人声内容缓存；失败自动回退能量谷）
        WhisperRefineInfo whisperInfo;
        if (hasVocals && request.refineWhisper)
        {
            const auto modelsDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                                       .getParentDirectory().getChildFile("models");
            refinePhraseMapWithWhisper(phraseMap, *stemVocals, kRemixSr, request.cacheDir, modelsDir,
                                       whisperInfo, [&] { return cancelled(); });
        }
        // 节奏感强度分析（统一判定标准：原曲鼓组/全曲的节奏感强不强，而不是“炸不炸”）
        RhythmAnalysis rhythm = analyzeRhythmStrength(hasDrums ? *stemDrums : stereo, analysis, kRemixSr);
        const bool rhythmStrong = rhythm.strong();
        const bool drumsRewritten = (!rhythmStrong) && request.addDrumLayer;
        result.rhythmScore = rhythm.score;
        result.rhythmBeatCoverage = rhythm.beatCoverage;
        result.rhythmGridAlignment = rhythm.gridAlignment;
        result.rhythmPulseClarity = rhythm.pulseClarity;
        result.drumsRewritten = drumsRewritten;
        const juce::String rhythmSummary = "节奏感 " + juce::String((int)std::llround(rhythm.score * 100.0f)) + "/100（拍点覆盖 "
            + juce::String((int)std::llround(rhythm.beatCoverage * 100.0f)) + "%，16 分网格对齐 "
            + juce::String((int)std::llround(rhythm.gridAlignment * 100.0f)) + "%，脉冲清晰度 "
            + juce::String((int)std::llround(rhythm.pulseClarity * 100.0f)) + "%，每拍低频击打 "
            + juce::String(rhythm.kickPerBeat, 2) + "）";
        const juce::String drumStrategy = drumsRewritten
            ? juce::String::fromUTF8("原曲节奏感不强 → AI 重写整套架子鼓鼓组（不再叠加 4/4 电子鼓）")
            : (rhythmStrong ? juce::String::fromUTF8("原曲节奏感强 → 保留原曲鼓组，不再叠固定电子鼓层")
                            : juce::String::fromUTF8("原曲节奏感不强，但界面已关闭鼓组重写 → 保留原曲鼓组"));
        em.progress(1, kSteps, 1.0f, 0.56f, "分离人声与分轨",
                    juce::String("四轨分离完成：") + (hasVocals ? "人声 ✓ " : "人声 未检出 ") + (hasDrums ? "鼓组 ✓ " : "鼓组 未检出 ")
                        + (hasBass ? "贝斯 ✓ " : "贝斯 未检出 ") + (hasOther ? "伴奏 ✓" : "伴奏 未检出"),
                    1, true,
                    "HT-Demucs 分轨完成：人声 " + juce::String(hasVocals ? "已提取" : "未检出")
                        + " / 鼓组 " + juce::String(hasDrums ? "已提取" : "未检出")
                        + " / 贝斯 " + juce::String(hasBass ? "已提取" : "未检出")
                        + " / 其他 " + juce::String(hasOther ? "已提取" : "未检出"));
        em.progress(1, kSteps, 1.0f, 0.562f, "分离人声与分轨",
                    rhythmSummary + " · " + drumStrategy,
                    0, true,
                    "节奏感判定：" + rhythmSummary + " · 阈值 " + juce::String((int)std::llround(0.56f * 100.0f))
                        + " 分；" + drumStrategy);
        em.progress(1, kSteps, 1.0f, 0.563f, "分离人声与分轨",
                    phraseMap.valid
                        ? ("人声切点检测：" + juce::String((int)phraseMap.valleys.size()) + " 个能量谷（纯 CPU，"
                            + juce::String(phraseMs, 0) + " ms）")
                        : juce::String("人声切点检测：人声起伏不明显，沿用节拍小节切点"),
                    0, true,
                    phraseMap.valid
                        ? ("人声切点检测（默认轻量模式，不调用额外模型）：人声轨检出 " + juce::String((int)phraseMap.valleys.size())
                            + " 个能量谷（字间/换气低点），耗时 " + juce::String(phraseMs, 0)
                            + " ms；段落切点将吸附到能量谷，避免长音和字中硬切")
                        : juce::String("人声切点检测：人声轨能量起伏不足以形成稳定切点，沿用原节拍小节切点"));
        if (request.refineWhisper)
        {
            em.progress(1, kSteps, 1.0f, 0.566f, "分离人声与分轨",
                        whisperInfo.ok
                            ? ("Whisper 精修切点：" + juce::String(whisperInfo.cutCount) + " 个乐句边界"
                                + (whisperInfo.cacheHit ? juce::String("（缓存命中）") : juce::String(" · 耗时 ") + juce::String(whisperInfo.elapsedMs / 1000.0, 1) + " s"))
                            : "Whisper 精修不可用，已回退能量谷切点",
                        0, true,
                        "Whisper 切点精修（默认关闭·手动开启）："
                            + (whisperInfo.ok
                                ? (juce::String(whisperInfo.cacheHit ? "命中缓存，未重复推理；" : "本次推理耗时 " + juce::String(whisperInfo.elapsedMs / 1000.0, 1) + " s；")
                                    + "得到 " + juce::String(whisperInfo.cutCount) + " 个语义乐句边界，段落切点将优先落在整句边界上")
                                : whisperInfo.detail));
        }
        if (cancelled()) { result.cancelled = true; return fail("已取消", 1, 0.56f); }

        // ---------------- Step 2: 小节级结构识别 / 段落选源 / 配方规划 ----------------
        em.progress(2, kSteps, 0.05f, 0.58f, "识别段落与情绪曲线", "扫描全曲小节特征与小节边界新颖度…", 0, true,
                    "扫描全曲 " + juce::String(nBars) + " 小节分轨特征（能量 / 人声 / 鼓组 / 贝斯 / 伴奏 / 起音），进行小节级结构识别…");
        BarStructureAnalysis structure = analyzeBarStructure(stereo, stemVocals, stemDrums, stemBass, stemOther,
                                                             analysis, rhythm, mainBars, buildBars, kRemixSr);

        // ---------------- Step 2A: 内置专项大模型分析段落、情绪与转场 ----------------
        struct AiRemixSection
        {
            juce::String id, role, emotion;
            int startBar = 0, endBar = 0;
            double startSec = 0.0, endSec = 0.0, energy = 0.0, vocal = 0.0, confidence = 0.0;
        };
        struct AiRemixTransition
        {
            juce::String from, to, type, fx, reason;
            double intensity = 0.0;
            int crossfadeMs = 0;
        };
        bool aiUsed = false;
        juce::String aiSummary, aiError;
        std::vector<AiRemixSection> aiSections;
        std::vector<AiRemixTransition> aiTransitions;
        int aiAnchorsApplied = 0;
        double aiRequestMs = 0.0;
        if (request.useSpecialistModel)
        {
            const double t0 = juce::Time::getMillisecondCounterHiRes();
            const double barDur = 4.0 * analysis.beatSec;
            SpecialistRuntime rt;
            if (!rt.isAvailable())
            {
                aiError = "未找到内置专项模型";
            }
            else
            {
                em.progress(2, kSteps, 0.50f, 0.61f, "识别段落与情绪曲线",
                            "内置专项大模型正在分析段落、情绪曲线与转场…", 0, true,
                            "调用内置专项模型 shenglan-specialist-1.5b（remix_arrangement）：输入 "
                                + juce::String(nBars) + " 小节能量摘要与候选边界…");
                auto energyAt = [&](int b0, int b1) -> double
                {
                    double s = 0.0; int cnt = 0;
                    for (int b = juce::jmax(0, b0); b < juce::jmin(nBars, b1); ++b)
                    {
                        s += (b < (int)analysis.barEnergy.size() ? (double)analysis.barEnergy[(size_t)b] : 0.0);
                        ++cnt;
                    }
                    return cnt > 0 ? juce::jlimit(0.05, 1.0, s / (double)cnt) : 0.5;
                };
                double maxVocalRms = 1.0e-9;
                if (hasVocals && stemVocals != nullptr)
                {
                    for (int b = 0; b < nBars; ++b)
                    {
                        const int s0 = juce::jlimit(0, stemVocals->getNumSamples(),
                            (int)std::llround((analysis.beat0Sec + (double)b * barDur) * kRemixSr));
                        const int len = juce::jmin(stemVocals->getNumSamples() - s0, (int)std::llround(barDur * kRemixSr));
                        if (len > 0) maxVocalRms = juce::jmax(maxVocalRms, (double)rangeRms(*stemVocals, s0, len));
                    }
                }
                auto vocalAt = [&](int b0, int b1) -> double
                {
                    if (!hasVocals || stemVocals == nullptr) return 0.0;
                    double s = 0.0; int cnt = 0;
                    for (int b = juce::jmax(0, b0); b < juce::jmin(nBars, b1); ++b)
                    {
                        const int s0 = juce::jlimit(0, stemVocals->getNumSamples(),
                            (int)std::llround((analysis.beat0Sec + (double)b * barDur) * kRemixSr));
                        const int len = juce::jmin(stemVocals->getNumSamples() - s0, (int)std::llround(barDur * kRemixSr));
                        if (len > 0) { s += rangeRms(*stemVocals, s0, len); ++cnt; }
                    }
                    return cnt > 0 ? juce::jlimit(0.0, 1.0, s / (double)cnt / maxVocalRms) : 0.0;
                };

                auto* input = new juce::DynamicObject();
                input->setProperty("title", request.sourceName.isNotEmpty() ? request.sourceName : juce::String("未命名音频"));
                input->setProperty("bpm", (int)std::llround(analysis.bpm));
                input->setProperty("bars", nBars);
                input->setProperty("time_signature", "4/4");
                input->setProperty("duration_sec", std::round(sourceDuration * 100.0) / 100.0);
                input->setProperty("bar_duration_sec", std::round(barDur * 10000.0) / 10000.0);
                input->setProperty("has_vocals", hasVocals);
                juce::Array<juce::var> es;
                const int summaryCount = 5;
                for (int k = 0; k < summaryCount; ++k)
                {
                    const int b0 = (int)std::floor((double)k * nBars / summaryCount);
                    const int b1 = juce::jmax(b0 + 1, (int)std::floor((double)(k + 1) * nBars / summaryCount));
                    const double e = energyAt(b0, b1);
                    auto* eo = new juce::DynamicObject();
                    eo->setProperty("start_bar", b0 + 1);
                    eo->setProperty("end_bar", juce::jmin(nBars, b1));
                    eo->setProperty("energy", std::round(e * 100.0) / 100.0);
                    eo->setProperty("vocal_activity", std::round(vocalAt(b0, b1) * 100.0) / 100.0);
                    eo->setProperty("rms_db", std::round((-30.0 + 24.0 * e) * 100.0) / 100.0);
                    eo->setProperty("brightness", std::round(juce::jlimit(0.12, 0.9, 0.25 + 0.55 * e) * 100.0) / 100.0);
                    es.add(juce::var(eo));
                }
                input->setProperty("energy_summary", es);
                juce::Array<juce::var> lyrics;
                if (hasVocals)
                {
                    // 未启用 ASR 时没有真实歌词文本：用人声乐句时标占位，让模型能按时间轴识别人声窗口。
                    const int lineCount = 4;
                    for (int k = 0; k < lineCount; ++k)
                    {
                        double st = 0.12 * sourceDuration + (double)k * 0.20 * sourceDuration;
                        if (phraseMap.valid && !phraseMap.valleys.empty())
                        {
                            const auto& v = phraseMap.valleys[(size_t)((k * (int)phraseMap.valleys.size()) / lineCount)];
                            st = v.centerSec;
                        }
                        st = juce::jlimit(0.0, juce::jmax(0.0, sourceDuration - 0.6), st);
                        const double en = juce::jmin(sourceDuration - 0.05, st + 1.7 * barDur);
                        if (en - st < 0.5) continue;
                        auto* lo = new juce::DynamicObject();
                        lo->setProperty("start_sec", std::round(st * 100.0) / 100.0);
                        lo->setProperty("end_sec", std::round(en * 100.0) / 100.0);
                        lo->setProperty("text", juce::String::fromUTF8("（人声乐句）"));
                        lyrics.add(juce::var(lo));
                    }
                }
                input->setProperty("lyric_lines", lyrics);
                juce::Array<juce::var> cands;
                {
                    const int step = juce::jmax(1, nBars / 8);
                    for (int b = step; b < nBars - 1; b += step)
                        cands.add(std::round((analysis.beat0Sec + (double)b * barDur) * 100.0) / 100.0);
                    if (cands.isEmpty() && nBars >= 4)
                        cands.add(std::round((analysis.beat0Sec + (double)(nBars / 2) * barDur) * 100.0) / 100.0);
                }
                input->setProperty("candidate_boundaries_sec", cands);
                const auto inputJson = juce::JSON::toString(juce::var(input), true);
                juce::String outText, reqErr;
                const bool reqOk = rt.requestPlan("remix_arrangement", inputJson, outText, reqErr);
                aiRequestMs = juce::Time::getMillisecondCounterHiRes() - t0;
                if (!reqOk)
                {
                    aiError = reqErr.isNotEmpty() ? reqErr : juce::String("专项模型无响应");
                }
                else
                {
                    auto parsed = juce::JSON::parse(outText);
                    auto* secArr = parsed.getProperty("sections", juce::var()).getArray();
                    if (secArr == nullptr || secArr->isEmpty())
                    {
                        aiError = "专项模型返回结构不符合预期";
                    }
                    else
                    {
                        static const juce::StringArray allowedRoles { "intro", "verse", "pre_chorus", "chorus", "bridge", "ethereal", "instrumental", "outro" };
                        for (auto& v : *secArr)
                        {
                            AiRemixSection s;
                            s.role = v.getProperty("role", juce::var()).toString().toLowerCase();
                            if (!allowedRoles.contains(s.role)) continue;
                            s.id = v.getProperty("id", juce::var()).toString();
                            s.emotion = v.getProperty("emotion", juce::var()).toString();
                            s.startSec = juce::jlimit(0.0, sourceDuration, (double)v.getProperty("start_sec", 0.0));
                            s.endSec = juce::jlimit(0.0, sourceDuration, (double)v.getProperty("end_sec", 0.0));
                            if (s.endSec <= s.startSec + 0.25) continue;
                            s.startBar = juce::jlimit(0, nBars, (int)std::llround((s.startSec - analysis.beat0Sec) / barDur));
                            s.endBar = juce::jlimit(0, nBars, (int)std::llround((s.endSec - analysis.beat0Sec) / barDur));
                            if (s.endBar <= s.startBar) s.endBar = juce::jmin(nBars, s.startBar + 1);
                            s.energy = (double)v.getProperty("energy", 0.5);
                            s.vocal = (double)v.getProperty("vocal_intensity", 0.0);
                            s.confidence = (double)v.getProperty("confidence", 0.0);
                            if (s.id.isEmpty()) s.id = "s" + juce::String((int)aiSections.size() + 1);
                            aiSections.push_back(s);
                        }
                        std::sort(aiSections.begin(), aiSections.end(), [](const AiRemixSection& a, const AiRemixSection& b) { return a.startSec < b.startSec; });
                        if (auto* trArr = parsed.getProperty("transitions", juce::var()).getArray())
                        {
                            for (auto& v : *trArr)
                            {
                                AiRemixTransition tr;
                                tr.from = v.getProperty("from_section", juce::var()).toString();
                                tr.to = v.getProperty("to_section", juce::var()).toString();
                                bool fromOk = false, toOk = false;
                                for (const auto& sec : aiSections)
                                {
                                    if (sec.id == tr.from) fromOk = true;
                                    if (sec.id == tr.to) toOk = true;
                                }
                                if (!fromOk || !toOk) continue; // 丢弃模型幻觉出的不存在段落引用
                                tr.type = v.getProperty("type", juce::var()).toString();
                                tr.reason = v.getProperty("reason", juce::var()).toString();
                                tr.intensity = (double)v.getProperty("intensity", 0.5);
                                tr.crossfadeMs = juce::jlimit(60, 800, (int)v.getProperty("crossfade_ms", 260));
                                if (auto* fxArr = v.getProperty("fx", juce::var()).getArray())
                                {
                                    for (const auto& fxItem : *fxArr)
                                    {
                                        const auto fxStr = fxItem.toString();
                                        if (fxStr.isEmpty()) continue;
                                        if (tr.fx.isNotEmpty()) tr.fx << ", ";
                                        tr.fx << fxStr;
                                    }
                                }
                                aiTransitions.push_back(tr);
                            }
                        }
                        if (aiSections.size() >= 2)
                        {
                            aiUsed = true;
                            struct AnchorPick { int start = -1, len = 0; };
                            auto roleSpan = [&](const juce::String& role, int which) -> AnchorPick
                            {
                                AnchorPick p;
                                int seen = 0;
                                for (const auto& s : aiSections)
                                {
                                    if (s.role != role) continue;
                                    if (seen == which)
                                    {
                                        const int len = juce::jlimit(2, mainBars, s.endBar - s.startBar);
                                        const int st = juce::jlimit(0, juce::jmax(0, nBars - len), s.startBar);
                                        p.start = st; p.len = len; return p;
                                    }
                                    ++seen;
                                }
                                return p;
                            };
                            AnchorPick c1 = roleSpan("chorus", 0);
                            if (c1.start >= 1)
                            {
                                structure.chorus1Start = c1.start;
                                structure.chorus1Len = c1.len;
                                structure.chorus1Energy = windowMean(analysis.barEnergy, c1.start, mainBars);
                                structure.chorus1Vocal = vocalAt(c1.start, mainBars);
                                ++aiAnchorsApplied;
                            }
                            AnchorPick c2 = roleSpan("chorus", 1);
                            if (c2.start >= 1)
                            {
                                structure.chorus2Start = c2.start;
                                structure.chorus2Reused = false;
                                structure.chorus2Energy = windowMean(analysis.barEnergy, c2.start, mainBars);
                                structure.chorus2Vocal = vocalAt(c2.start, mainBars);
                                ++aiAnchorsApplied;
                            }
                            else
                            {
                                structure.chorus2Start = structure.chorus1Start;
                                structure.chorus2Reused = true;
                            }
                            AnchorPick vp = roleSpan("verse", 0);
                            if (vp.start >= 1) { structure.verseStart = vp.start; structure.verseEnergy = windowMean(analysis.barEnergy, vp.start, mainBars); structure.verseVocal = vocalAt(vp.start, mainBars); ++aiAnchorsApplied; }
                            AnchorPick bp = roleSpan("ethereal", 0);
                            if (bp.start < 1) bp = roleSpan("bridge", 0);
                            if (bp.start >= 1) { structure.bridgeStart = bp.start; structure.bridgeEnergy = windowMean(analysis.barEnergy, bp.start, mainBars); structure.bridgeVocal = vocalAt(bp.start, mainBars); ++aiAnchorsApplied; }
                            AnchorPick op = roleSpan("outro", 0);
                            if (op.start >= 1) { structure.outroStart = op.start; ++aiAnchorsApplied; }
                            structure.build1Start = juce::jlimit(0, juce::jmax(0, nBars - buildBars), structure.chorus1Start - buildBars);
                            structure.build2Start = juce::jlimit(0, juce::jmax(0, nBars - buildBars), structure.chorus2Start - buildBars);
                            structure.summary << juce::String::fromUTF8("；专项大模型：") << (int)aiSections.size()
                                << juce::String::fromUTF8(" 段 / ") << (int)aiTransitions.size()
                                << juce::String::fromUTF8(" 个转场，写入 ") << aiAnchorsApplied << juce::String::fromUTF8(" 个段落锚点");
                            aiSummary = "专项模型完成：" + juce::String((int)aiSections.size()) + " 段 / "
                                + juce::String((int)aiTransitions.size()) + " 个转场，" + juce::String(aiAnchorsApplied)
                                + " 个锚点已采用（耗时 " + juce::String(aiRequestMs / 1000.0, 1) + "s）";
                        }
                        else
                        {
                            aiError = "专项模型返回有效段落不足";
                        }
                    }
                }
            }
            if (aiUsed)
                em.progress(2, kSteps, 0.55f, 0.615f, "识别段落与情绪曲线", aiSummary, 1, true,
                            "专项模型编排分析：" + aiSummary);
            else
                em.progress(2, kSteps, 0.55f, 0.612f, "识别段落与情绪曲线",
                            "专项模型不可用，已回退 DSP 规则分析", 2, true,
                            "专项模型未采用：" + (aiError.isNotEmpty() ? aiError : juce::String("未启用")) + "；回退到 DSP 规则结构分析");
        }
        peakStart = structure.chorus1Start;
        peakMean = windowMean(analysis.barEnergy, peakStart, mainBars);
        const int drop2Start = structure.chorus2Start;
        const int grooveStart = structure.verseStart;
        const int buildSrc = structure.build1Start;
        const int build2Src = structure.build2Start;
        const int outroStart = structure.outroStart;
        const int vocalHookStart = structure.chorus1Start;
        const int etherealStart = structure.bridgeStart;
        const double etherealVocalMean = structure.bridgeVocal;
        const double etherealEnergyMean = structure.bridgeEnergy;
        auto overlapsBars = [](int a, int alen, int b, int blen) { return a < b + blen && b < a + alen; };
        const bool overlapDrop = overlapsBars(etherealStart, mainBars, peakStart, mainBars)
            || overlapsBars(etherealStart, mainBars, drop2Start, mainBars);
        const juce::String etherealNote = "空灵 Breakdown 选源：原曲第 " + juce::String(etherealStart + 1) + "–"
            + juce::String(juce::jmin(nBars, etherealStart + mainBars)) + " 小节（"
            + (hasVocals ? ("人声能量 " + juce::String(etherealVocalMean * 100.0, 0) + "% / ") : juce::String("纯器乐铺底 / "))
            + "曲目能量 " + juce::String(juce::jlimit(0.0, 1.0, etherealEnergyMean / juce::jmax(1.0e-9, structure.chorus1Energy)) * 100.0, 0)
            + "%，" + (overlapDrop ? juce::String::fromUTF8("与 Drop 仍有重叠（无可用备选）") : juce::String::fromUTF8("与 Drop 零重叠"))
            + (structure.bridgeRelaxed ? juce::String::fromUTF8("；无独立桥段可用，放宽选源") : juce::String::fromUTF8("；独立桥段"))
            + "）";
        em.progress(2, kSteps, 0.40f, 0.595f, "识别段落与情绪曲线",
                    "小节结构：" + juce::String(structure.phrases.size()) + " 个乐句，首拍/小节相位置信度 "
                        + juce::String((int)std::llround(structure.barPhaseConfidence * 100.0)) + "%；Chorus1 第 "
                        + juce::String(structure.chorus1Start + 1) + " 小节",
                    0, true, structure.summary + "；" + structure.selectionBasis);
        em.progress(2, kSteps, 0.55f, 0.605f, "识别段落与情绪曲线",
                    "Chorus 副歌（Drop1）位于原曲第 " + juce::String(peakStart + 1) + " 小节；Drop 2 "
                        + (drop2Start == peakStart ? juce::String("复用 Chorus1") : ("使用 Chorus2 第 " + juce::String(drop2Start + 1) + " 小节"))
                        + "；Verse 主歌（Groove）第 " + juce::String(grooveStart + 1) + " 小节",
                    0, true,
                    "段落选源：Chorus1 第 " + juce::String(peakStart + 1) + "–" + juce::String(juce::jmin(nBars, peakStart + mainBars))
                        + " 小节（能量 " + juce::String(peakMean * 100.0, 0) + "%）；Chorus2 "
                        + (structure.chorus2Reused ? juce::String("复用 Chorus1")
                                                   : ("第 " + juce::String(drop2Start + 1) + "–" + juce::String(juce::jmin(nBars, drop2Start + mainBars))
                                                      + " 小节，与 Chorus1 相似度 " + juce::String(structure.chorusSimilarity * 100.0, 0) + "%"))
                        + "；Verse 第 " + juce::String(grooveStart + 1) + "–" + juce::String(juce::jmin(nBars, grooveStart + mainBars))
                        + " 小节；Build1 取原曲第 " + juce::String(buildSrc + 1) + "–" + juce::String(juce::jmin(nBars, buildSrc + buildBars))
                        + " 小节（Drop1 前 " + juce::String(buildBars) + " 小节）；Build2 取第 " + juce::String(build2Src + 1) + "–"
                        + juce::String(juce::jmin(nBars, build2Src + buildBars)) + " 小节");
        em.progress(2, kSteps, 0.80f, 0.62f, "识别段落与情绪曲线",
                    hasVocals ? ("空灵源窗口 = 原曲第 " + juce::String(etherealStart + 1) + "–" + juce::String(juce::jmin(nBars, etherealStart + mainBars)) + " 小节")
                              : juce::String("未检出明显人声：空灵段将改用低通 + 长混响伴奏铺底"),
                    0, true, etherealNote);

        // 生成时间线段落（2.9.2 阶段 2：双候选编排 + Drop2 分层素材差异）
        struct PlanSec
        {
            juce::String name, type;
            int lengthBars, srcBar, timelineBar;
            double srcShiftSec = 0.0, srcLimitSec = 0.0;
            int altSrcBar = -1;              // Drop2 人声/伴奏备选分层源（0-based）
            double altShiftSec = 0.0, altLimitSec = 0.0;
            bool altVocal = false, altOther = false;
            int diffLayers = 0;              // Drop2 相对 Drop1 不同的素材层数
            juce::String altLayers;
            // 3.0 专项大模型：本段情绪/能量与入口转场建议（用于日志、计划 JSON 与交叉淡化参数）
            juce::String aiEmotion, aiTransition, aiFx, aiReason;
            int aiCrossfadeMs = 0;
            double aiEnergy = -1.0, aiIntensity = 0.0;
        };
        std::vector<PlanSec> plan;
        int timelineBar = 0;
        auto addSec = [&](const juce::String& name, const juce::String& type, int lenBars, int srcBar)
        {
            srcBar = juce::jlimit(0, juce::jmax(0, nBars - lenBars), srcBar);
            PlanSec ps;
            ps.name = name; ps.type = type; ps.lengthBars = lenBars; ps.srcBar = srcBar; ps.timelineBar = timelineBar;
            plan.push_back(ps);
            timelineBar += lenBars;
        };
        addSec(juce::String::fromUTF8("开场 · 淡入与滤波扫频"), "intro", mainBars, 0);
        addSec(juce::String::fromUTF8("律动段 · Groove"), "groove", mainBars, grooveStart);
        addSec(juce::String::fromUTF8("Build-up 1 · 蓄力"), "build", buildBars, buildSrc);
        addSec(juce::String::fromUTF8("Drop 1 · 引爆"), "drop", mainBars, peakStart);
        if (request.preset == "ethereal")
        {
            addSec(juce::String::fromUTF8("空灵 Breakdown A · 抽离"), "ethereal", mainBars, etherealStart);
            addSec(juce::String::fromUTF8("空灵 Breakdown B · 延展"), "ethereal", mainBars, etherealStart);
        }
        else
        {
            addSec(juce::String::fromUTF8("空灵 Breakdown · 抽离"), "ethereal", mainBars, etherealStart);
        }
        addSec(juce::String::fromUTF8("Build-up 2 · 再蓄力"), "build", buildBars, build2Src);
        addSec(juce::String::fromUTF8("Drop 2 · 回归爆发"), "drop", mainBars, drop2Start);
        addSec(juce::String::fromUTF8("Outro · 淡出与尾韵"), "outro", mainBars, outroStart);

        // 2.9.2：多候选选源 + 素材去重；阶段 2 起生成 A/B 两套完整候选编排，静态评分择优后只渲染选中方案。
        ArrangementDiagnostics arr;
        arr.keyName = keyNameFor(analysis.keyTonic, analysis.keyMajor);
        arr.keyConfidence = analysis.keyConfidence;
        arr.gridStability = analysis.gridStability;
        arr.gridDriftMs = analysis.gridDriftBeats * analysis.beatSec * 1000.0;
        arr.downbeatRotation = analysis.downbeatRotation;
        arr.structureConfidence = structure.structureConfidence;
        arr.conservativeMode = structure.conservativeMode;
        arr.arrangementModeLabel = structure.conservativeMode ? "低置信度保守编排（均匀分散素材、避免重复）" : "标准编排（结构驱动 + 双候选择优）";
        auto barOverlapFn = [](int a0, int alen, int b0, int blen) -> int
        {
            const int lo = juce::jmax(a0, b0), hi = juce::jmin(a0 + alen, b0 + blen);
            return juce::jmax(0, hi - lo);
        };
        auto meanChromaAtFn = [&](int start, int len) -> std::array<double, 12>
        {
            std::array<double, 12> m { };
            if (analysis.barChroma.size() >= (size_t)nBars)
            {
                for (int b = juce::jmax(0, start); b < juce::jmin(nBars, start + len); ++b)
                    for (int pc = 0; pc < 12; ++pc) m[(size_t)pc] += (double)analysis.barChroma[(size_t)b][(size_t)pc];
            }
            double n = 0.0;
            for (double x : m) n += x * x;
            n = std::sqrt(n);
            if (n > 1.0e-9) for (auto& x : m) x /= n;
            return m;
        };
        auto chromaCosFn = [](const std::array<double, 12>& x, const std::array<double, 12>& y) -> double
        {
            double dot = 0.0, nx = 0.0, ny = 0.0;
            for (int d = 0; d < 12; ++d)
            {
                dot += x[(size_t)d] * y[(size_t)d];
                nx += x[(size_t)d] * x[(size_t)d];
                ny += y[(size_t)d] * y[(size_t)d];
            }
            return dot / (std::sqrt(nx * ny) + 1.0e-9);
        };
        const auto chorusChromaVal = meanChromaAtFn(structure.chorus1Start, mainBars);
        {
            auto typePriority = [](const juce::String& t) -> int
            {
                if (t == "intro") return 0;
                if (t == "outro") return 1;
                if (t == "groove") return 2;
                if (t == "ethereal") return 3;
                if (t == "build") return 4;
                return 100; // drop 锚点保持不动
            };
            const int candStep = mainBars >= 8 ? 4 : 2;
            auto sectionPrefFn = [&](const juce::String& type, int c, int len, double e) -> double
            {
                if (type == "intro") return -0.45 * e + 0.16 * (1.0 - (double)c / (double)juce::jmax(1, nBars));
                if (type == "outro") return -0.30 * e + 0.30 * ((double)c / (double)juce::jmax(1, nBars));
                if (type == "ethereal") return -0.85 * e;
                if (type == "groove") return -std::abs(e - 0.58 * structure.chorus1Energy);
                if (type == "build") return -0.18 * e;
                return 0.0;
            };
            auto optimizePlan = [&](std::vector<PlanSec> work, bool alternative, juce::String& detail, int& reassigned, int& evals) -> std::vector<PlanSec>
            {
                auto overlapWithOthers = [&](int idx, int cand, int len) -> int
                {
                    int ov = 0;
                    for (int j = 0; j < (int)work.size(); ++j)
                        if (j != idx) ov += barOverlapFn(cand, len, work[(size_t)j].srcBar, work[(size_t)j].lengthBars);
                    return ov;
                };
                for (int pass = 0; pass < 5; ++pass)
                {
                    for (int i = 0; i < (int)work.size(); ++i)
                    {
                        auto& p = work[(size_t)i];
                        if (typePriority(p.type) != pass) continue;
                        const int len = p.lengthBars;
                        const int curOv = overlapWithOthers(i, p.srcBar, len);
                        if (!alternative && curOv <= juce::jmax(1, (int)(len * 0.24))) continue; // A：允许 ≤1 小节/≤24% 自然重叠
                        int bestCand = -1, bestOv = curOv;
                        double bestScore = -1.0e18;
                        const int step = len <= 1 ? 1 : candStep;
                        for (int c = 0; c + len <= nBars; c += step)
                        {
                            // 非 Intro 段落避开原曲第 0 小节：一方面首小节常是弱起/静音，另一方面 srcStart=0 时无法为
                            // 进入本段做预卷交叉淡化（2.9.1 会退化为 30ms 短收口 + 35ms 淡入，听感像断档）。
                            if (p.type != "intro" && c < 1) continue;
                            if (alternative && c == p.srcBar) continue;
                            const int ov = overlapWithOthers(i, c, len);
                            if (!alternative && ov >= curOv) continue;
                            if (alternative && ov > curOv + 1) continue; // B：和声/对比优先，但重叠不能明显变差
                            const double e = windowMean(analysis.barEnergy, c, len);
                            const double pref = sectionPrefFn(p.type, c, len, e);
                            double chord = 0.0;
                            if (analysis.barChroma.size() >= (size_t)nBars && c + len <= nBars)
                                chord = chromaCosFn(meanChromaAtFn(c, len), chorusChromaVal);
                            const double score = alternative ? (-6.0 * (double)ov + 0.90 * pref + 0.32 * chord)
                                                             : (-8.0 * (double)ov + pref + 0.10 * chord);
                            ++evals;
                            if (score > bestScore) { bestScore = score; bestCand = c; bestOv = ov; }
                        }
                        if (bestCand >= 0 && bestCand != p.srcBar)
                        {
                            if (detail.isNotEmpty()) detail << "；";
                            detail << (alternative ? "候选B " : "候选A ") << p.type << " 源小节 " << (p.srcBar + 1) << "→" << (bestCand + 1)
                                   << "（重叠 " << curOv << "→" << bestOv << " 小节）";
                            p.srcBar = bestCand;
                            ++reassigned;
                        }
                    }
                }
                return work;
            };
            struct PlanScore
            {
                double total = 0.0, diversity = 0.0, fit = 0.0, harmony = 0.0, dropDiff = 0.0;
                double vocalScore = 100.0, vocalMaxJump = 0.0;
                int vocalUnsafe = 0;
                int uniqueBars = 0; double dupRatio = 0.0;
            };
            // 2.9.2：候选评分加入“人声安全度”——切点是否靠近乐句停顿 + 边界入口原始人声跳变。
            // 避免候选 B 为了更高的段落能量契合，选到“空灵段尾很安静 → 蓄力段一上来就大声唱”的窗口，
            // 这种原始素材跳变即便母带平滑也只能压暗入口，听感仍突兀。
            auto vocalRmsAtSec = [&](double tStart, double winSec) -> double
            {
                if (!stemVocals) return 0.0;
                const int total = stemVocals->getNumSamples();
                const int a = juce::jlimit(0, total, (int)std::llround(tStart * kRemixSr));
                const int b = juce::jlimit(0, total, a + (int)std::llround(winSec * kRemixSr));
                if (b <= a) return 0.0;
                const int chN = stemVocals->getNumChannels();
                double sum = 0.0; int cnt = 0;
                for (int ch = 0; ch < chN; ++ch)
                {
                    const float* p = stemVocals->getReadPointer(ch);
                    for (int n = a; n < b; ++n) { sum += (double)p[n] * p[n]; }
                    cnt += (b - a);
                }
                return cnt > 0 ? std::sqrt(sum / (double)cnt) : 0.0;
            };
            auto cutNearPhrase = [&](double t) -> bool
            {
                if (phraseMap.isSafe(t)) return true;
                const double tolV = 0.30 * 4.0 * analysis.beatSec;
                for (const auto& v : phraseMap.valleys) if (std::abs(v.centerSec - t) <= tolV) return true;
                const double tolW = phraseMap.whisperRefined ? 0.45 * 4.0 * analysis.beatSec : 0.05;
                for (double c : phraseMap.whisperCuts) if (std::abs(c - t) <= tolW) return true;
                return false;
            };
            auto dropDiffForPlan = [&](const std::vector<PlanSec>& pl) -> int
            {
                int d1 = -1, d2 = -1;
                for (int i = 0; i < (int)pl.size(); ++i)
                    if (pl[(size_t)i].type == "drop") { if (d1 < 0) d1 = i; else if (d2 < 0) d2 = i; }
                if (d1 < 0 || d2 < 0) return 4;
                const int len = pl[(size_t)d2].lengthBars;
                const int ov = barOverlapFn(pl[(size_t)d2].srcBar, len, pl[(size_t)d1].srcBar, pl[(size_t)d1].lengthBars);
                if (ov <= 0) return 4;
                if (ov < len / 2) return 2;
                return pl[(size_t)d2].srcBar != pl[(size_t)d1].srcBar ? 2 : 0;
            };
            auto scorePlan = [&](const std::vector<PlanSec>& pl) -> PlanScore
            {
                PlanScore ps;
                std::vector<bool> used((size_t)juce::jmax(1, nBars), false);
                int total = 0;
                for (const auto& p : pl)
                {
                    total += p.lengthBars;
                    for (int b = p.srcBar; b < juce::jmin(nBars, p.srcBar + p.lengthBars); ++b) if (b >= 0) used[(size_t)b] = true;
                }
                int u = 0; for (bool x : used) if (x) ++u;
                ps.uniqueBars = juce::jmin(u, total);
                ps.dupRatio = total > 0 ? juce::jlimit(0.0, 1.0, 1.0 - (double)ps.uniqueBars / (double)total) : 0.0;
                ps.diversity = 100.0 * juce::jlimit(0.0, 1.0, 1.0 - ps.dupRatio * 1.15);
                const double chorusE = juce::jmax(1.0e-9, windowMean(analysis.barEnergy, structure.chorus1Start, mainBars));
                double fitSum = 0.0, harmSum = 0.0; int fitCnt = 0, harmCnt = 0;
                for (const auto& p : pl)
                {
                    const double e = windowMean(analysis.barEnergy, p.srcBar, p.lengthBars);
                    double target = 0.5 * chorusE;
                    if (p.type == "intro") target = 0.32 * chorusE;
                    else if (p.type == "groove") target = 0.62 * chorusE;
                    else if (p.type == "build") target = 0.62 * chorusE;
                    else if (p.type == "drop") target = chorusE;
                    else if (p.type == "ethereal") target = 0.25 * chorusE;
                    else if (p.type == "outro") target = 0.25 * chorusE;
                    fitSum += 1.0 - std::min(1.0, std::abs(e - target) / juce::jmax(0.08, target * 0.9));
                    ++fitCnt;
                    if (p.type != "intro" && p.type != "outro" && analysis.barChroma.size() >= (size_t)nBars)
                    {
                        harmSum += chromaCosFn(meanChromaAtFn(p.srcBar, p.lengthBars), chorusChromaVal);
                        ++harmCnt;
                    }
                }
                ps.fit = fitCnt > 0 ? 100.0 * fitSum / (double)fitCnt : 0.0;
                ps.harmony = harmCnt > 0 ? 100.0 * harmSum / (double)harmCnt : 0.0;
                ps.dropDiff = (double)dropDiffForPlan(pl);
                // 人声安全度（仅当人声与乐句图都可用时评估）
                double vocalPenalty = 0.0;
                if (hasVocals && phraseMap.valid)
                {
                    int unsafe = 0;
                    for (size_t i = 0; i < pl.size(); ++i)
                    {
                        const auto& p = pl[i];
                        if (p.type == "intro") continue;
                        const double t0 = analysis.beat0Sec + (double)p.srcBar * 4.0 * analysis.beatSec;
                        const double t1 = t0 + (double)p.lengthBars * 4.0 * analysis.beatSec;
                        if (!cutNearPhrase(t0)) ++unsafe;
                        if (!cutNearPhrase(t1)) ++unsafe;
                    }
                    ps.vocalUnsafe = unsafe;
                    vocalPenalty += 4.0 * (double)unsafe;
                    auto lvlFactor = [](const juce::String& type) -> double
                    {
                        if (type == "ethereal") return 0.55;
                        if (type == "intro") return 0.80;
                        if (type == "outro") return 0.70;
                        if (type == "groove") return 0.95;
                        return 1.0;
                    };
                    for (size_t i = 1; i < pl.size(); ++i)
                    {
                        const auto& prev = pl[i - 1];
                        const auto& cur = pl[i];
                        const double tNew = analysis.beat0Sec + (double)cur.srcBar * 4.0 * analysis.beatSec + 0.20;
                        const double tOld = analysis.beat0Sec + (double)(prev.srcBar + prev.lengthBars) * 4.0 * analysis.beatSec;
                        const double vNew = vocalRmsAtSec(tNew, 0.20) * lvlFactor(cur.type);
                        const double vOld = vocalRmsAtSec(tOld - 0.20, 0.20) * lvlFactor(prev.type);
                        if (vOld > 1.0e-3 && vNew > 1.5e-3)
                        {
                            const double jump = 20.0 * std::log10(vNew / vOld);
                            ps.vocalMaxJump = juce::jmax(ps.vocalMaxJump, jump);
                            if (jump > 5.5) vocalPenalty += juce::jmin(24.0, (jump - 5.5) * 0.85);
                        }
                    }
                    ps.vocalScore = juce::jlimit(0.0, 100.0, 100.0 - juce::jmin(85.0, vocalPenalty));
                }
                ps.total = 0.31 * ps.diversity + 0.20 * ps.fit + 0.14 * ps.harmony
                         + 0.13 * (100.0 * ps.dropDiff / 4.0) + 0.22 * ps.vocalScore;
                return ps;
            };
            PlanScore scoreA, scoreB;
            juce::String detailA, detailB;
            int reassignedA = 0, reassignedB = 0, evalsA = 0, evalsB = 0;
            auto planA = optimizePlan(plan, false, detailA, reassignedA, evalsA);
            auto planB = optimizePlan(planA, true, detailB, reassignedB, evalsB);
            scoreA = scorePlan(planA);
            scoreB = scorePlan(planB);
            // 候选 B 必须明显优于 A 才替换：静态分优势至少 1.5，且人声安全度不能变差；避免为微小契合提升引入整段换源风险。
            const bool preferB = detailB.isNotEmpty() && (scoreB.total > scoreA.total + 1.5)
                && (scoreB.vocalScore >= scoreA.vocalScore - 3.0)
                && (scoreB.vocalUnsafe <= scoreA.vocalUnsafe + 1);
            if (preferB) plan = planB; else plan = planA;
            if (aiUsed && !plan.empty())
            {
                // 把大模型识别的情绪/能量写回段落，并按源小节边界匹配转场建议。
                for (auto& p : plan)
                {
                    int bestOverlap = 0;
                    for (const auto& s : aiSections)
                    {
                        const int ov = juce::jmax(0, juce::jmin(p.srcBar + p.lengthBars, s.endBar)
                                                     - juce::jmax(p.srcBar, s.startBar));
                        if (ov > bestOverlap)
                        {
                            bestOverlap = ov;
                            p.aiEmotion = s.emotion;
                            p.aiEnergy = s.energy;
                        }
                    }
                }
                for (size_t pi = 1; pi < plan.size(); ++pi)
                {
                    const int cutBar = plan[pi].srcBar;
                    const juce::String targetType = plan[pi].type;
                    juce::String wantRole;
                    if (targetType == "groove") wantRole = "verse";
                    else if (targetType == "build") wantRole = "pre_chorus";
                    else if (targetType == "drop") wantRole = "chorus";
                    else if (targetType == "ethereal") wantRole = "bridge";
                    else if (targetType == "intro") wantRole = "intro";
                    else if (targetType == "outro") wantRole = "outro";

                    auto compatible = [&](const juce::String& trType) -> bool
                    {
                        if (targetType == "drop") return trType == "build_into_chorus" || trType == "drop_impact";
                        if (targetType == "ethereal") return trType == "wash_to_ethereal" || trType == "soft_fade" || trType == "outro_tail" || trType == "phrase_crossfade";
                        if (targetType == "outro") return trType == "outro_tail" || trType == "soft_fade" || trType == "phrase_crossfade";
                        if (targetType == "build") return trType == "build_into_chorus" || trType == "phrase_crossfade" || trType == "soft_fade";
                        return trType == "phrase_crossfade" || trType == "soft_fade" || trType == "outro_tail";
                    };
                    struct Cand { int dist = 1000; const AiRemixTransition* tr = nullptr; };
                    Cand bestRole, bestCompat;
                    for (const auto& tr : aiTransitions)
                    {
                        if (!compatible(tr.type)) continue;
                        int fromEndBar = 0, toStartBar = 0;
                        juce::String toRole;
                        for (const auto& s : aiSections)
                        {
                            if (s.id == tr.from) fromEndBar = s.endBar;
                            if (s.id == tr.to) { toStartBar = s.startBar; toRole = s.role; }
                        }
                        const int dist = std::abs(toStartBar - cutBar);
                        const int dFrom = std::abs(fromEndBar - cutBar);
                        const int effDist = juce::jmin(dist, dFrom);
                        const bool roleMatch = (wantRole == "bridge") ? (toRole == "bridge" || toRole == "ethereal") : (!wantRole.isEmpty() && toRole == wantRole);
                        if (roleMatch && effDist < bestRole.dist) { bestRole.dist = effDist; bestRole.tr = &tr; }
                        if (effDist < bestCompat.dist) { bestCompat.dist = effDist; bestCompat.tr = &tr; }
                    }
                    const AiRemixTransition* pick = nullptr;
                    if (bestRole.tr != nullptr) pick = bestRole.tr;
                    else if (bestCompat.tr != nullptr && bestCompat.dist <= 2) pick = bestCompat.tr;
                    if (pick != nullptr)
                    {
                        plan[pi].aiTransition = pick->type;
                        plan[pi].aiCrossfadeMs = pick->crossfadeMs;
                        plan[pi].aiFx = pick->fx;
                        plan[pi].aiReason = pick->reason;
                        plan[pi].aiIntensity = pick->intensity;
                    }
                }
                juce::String trLog;
                for (size_t pi = 1; pi < plan.size(); ++pi)
                {
                    const auto& p = plan[pi];
                    if (p.aiTransition.isEmpty() && p.aiEmotion.isEmpty()) continue;
                    if (trLog.isNotEmpty()) trLog << "；";
                    trLog << plan[pi - 1].type << "→" << p.type;
                    if (p.aiTransition.isNotEmpty()) trLog << "[" << p.aiTransition;
                    if (p.aiTransition.isNotEmpty()) trLog << " " << p.aiCrossfadeMs << "ms]";
                    if (p.aiReason.isNotEmpty()) trLog << " " << p.aiReason;
                }
                if (trLog.isNotEmpty())
                    em.progress(2, kSteps, 0.82f, 0.622f, "识别段落与情绪曲线",
                                "专项模型转场建议已接入：" + juce::String((int)aiTransitions.size()) + " 条", 0, true,
                                "专项模型转场映射：" + trLog);
            }
            arr.candidatePlans = 2;
            arr.selectedPlanIndex = preferB ? 1 : 0;
            arr.selectedPlanScore = preferB ? scoreB.total : scoreA.total;
            arr.reassignedSections = preferB ? reassignedB : reassignedA;
            arr.reassignmentDetail = preferB ? detailB : detailA;
            arr.candidateEvaluations = evalsA + evalsB;
            auto scoreText = [](const PlanScore& ps, bool hasVoc) -> juce::String
            {
                juce::String s = "总分 " + juce::String(ps.total, 1) + "（多样性 " + juce::String(ps.diversity, 0)
                    + " / 段落契合 " + juce::String(ps.fit, 0) + " / 和声 " + juce::String(ps.harmony, 0)
                    + " / Drop2 差异 " + juce::String((int)ps.dropDiff) + " 层";
                if (hasVoc)
                    s << " / 人声安全 " << juce::String(ps.vocalScore, 0) << "（不安全切点 " << ps.vocalUnsafe
                      << " / 预估最大入口跳变 " << juce::String(ps.vocalMaxJump, 1) << "dB）";
                return s + "）";
            };
            arr.candidateScores = "A: " + scoreText(scoreA, hasVocals) + "；B: " + scoreText(scoreB, hasVocals)
                + "；选用 " + (preferB ? "B" : "A");
        }

        // 阶段 2：Drop2 至少两层素材不同于 Drop1。若 Drop1/Drop2 源窗口重叠 ≥50%（例如 Chorus2 复用），
        // 从非 Drop1 的高能量、和声接近、有人声的窗口中选 Drop2 人声+伴奏的备选分层源；鼓组/贝斯保持 Drop2 原窗口。
        int drop1Idx = -1, drop2Idx = -1;
        for (int i = 0; i < (int)plan.size(); ++i)
            if (plan[(size_t)i].type == "drop") { if (drop1Idx < 0) drop1Idx = i; else if (drop2Idx < 0) drop2Idx = i; }
        if (drop1Idx >= 0 && drop2Idx >= 0)
        {
            auto& d1 = plan[(size_t)drop1Idx];
            auto& d2 = plan[(size_t)drop2Idx];
            const int len = d2.lengthBars;
            const int ov = barOverlapFn(d2.srcBar, len, d1.srcBar, d1.lengthBars);
            int layers = ov <= 0 ? 4 : (ov < len / 2 ? 2 : 0);
            if (ov >= juce::jmax(1, len / 2))
            {
                double bestScore = -1.0e18; int bestCand = -1;
                const int candStep = mainBars >= 8 ? 4 : 2;
                for (int c = 0; c + len <= nBars; c += candStep)
                {
                    if (c < 1) continue; // 避开原曲第 0 小节弱起/静音
                    if (barOverlapFn(c, len, d1.srcBar, d1.lengthBars) > juce::jmax(0, len / 4)) continue;
                    const double e = windowMean(analysis.barEnergy, c, len);
                    const double chord = analysis.barChroma.size() >= (size_t)nBars ? chromaCosFn(meanChromaAtFn(c, len), chorusChromaVal) : 0.0;
                    double vocalHint = 0.0;
                    if (hasVocals)
                        for (const auto& ph : structure.phrases)
                            if (ph.startBar < c + len && ph.startBar + ph.lenBars > c) vocalHint = juce::jmax(vocalHint, ph.vocal);
                    const double score = 1.0 * e + 0.35 * chord + (hasVocals ? 0.25 * vocalHint : 0.0);
                    if (score > bestScore) { bestScore = score; bestCand = c; }
                }
                if (bestCand >= 0)
                {
                    d2.altSrcBar = bestCand;
                    d2.altVocal = true; d2.altOther = true;
                    d2.diffLayers = 2;
                    d2.altLayers = juce::String::fromUTF8("人声+伴奏换源（原曲第 ") + juce::String(bestCand + 1) + juce::String::fromUTF8(" 小节；鼓组/贝斯沿用 Drop2 源）");
                    layers = 2;
                }
            }
            d2.diffLayers = juce::jmax(d2.diffLayers, layers);
            if (d2.altLayers.isEmpty())
                d2.altLayers = d2.diffLayers >= 4 ? juce::String::fromUTF8("整段源不同（人声/鼓组/贝斯/伴奏 4 层均与 Drop1 不同）")
                              : (d2.diffLayers > 0 ? juce::String::fromUTF8("部分层次不同") : juce::String::fromUTF8("无可用备选源，沿用 Drop1 素材"));
            arr.drop2DiffLayers = d2.diffLayers;
            arr.drop2AltSourceBar = d2.altSrcBar >= 0 ? d2.altSrcBar + 1 : -1;
            arr.drop2AltLayers = d2.altLayers;
        }
        if (arr.reassignmentDetail.isNotEmpty() || arr.candidatePlans > 1)
            em.progress(2, kSteps, 0.86f, 0.625f, "识别段落与情绪曲线",
                        "双候选编排：" + arr.candidateScores + "；重选源 " + juce::String(arr.reassignedSections) + " 段",
                        0, true, "双候选编排评分：" + arr.candidateScores + "；重选源明细：" + (arr.reassignmentDetail.isNotEmpty() ? arr.reassignmentDetail : juce::String("无"))
                            + "；Drop2 层次差异：" + juce::String(arr.drop2DiffLayers) + "/4（" + arr.drop2AltLayers + "）");
        // 源小节覆盖率 / 重复率（按 1 小节粒度取并集，基于最终选中方案重新统计）
        {
            std::vector<bool> used((size_t)juce::jmax(1, nBars), false);
            int totalBarsPlanned = 0;
            for (const auto& p : plan)
            {
                totalBarsPlanned += p.lengthBars;
                for (int b = p.srcBar; b < juce::jmin(nBars, p.srcBar + p.lengthBars); ++b)
                    if (b >= 0) used[(size_t)b] = true;
            }
            int uniq = 0;
            for (bool u : used) if (u) ++uniq;
            arr.totalSourceBars = totalBarsPlanned;
            arr.uniqueSourceBars = juce::jmin(uniq, totalBarsPlanned);
            arr.duplicateSourceRatio = totalBarsPlanned > 0
                ? juce::jlimit(0.0, 1.0, 1.0 - (double)arr.uniqueSourceBars / (double)totalBarsPlanned) : 0.0;
            arr.sourceDiversityScore = 100.0 * juce::jlimit(0.0, 1.0, 1.0 - arr.duplicateSourceRatio * 1.15);
        }
        const int totalBars = timelineBar;
        const double beatSec = analysis.beatSec;
        const double secPerBeat = beatSec;
        const double barSec = 4.0 * beatSec;

        // 2.9.0：把每个段落的「源窗口起止点」吸附到完整乐句边界/句间停顿；
        // 输出时间线仍保持小节网格（目标小节数不变），只微调源音频切片，避免切在字中间。
        int phraseAlignedCount = 0;
        double phraseMaxShiftMs = 0.0, phraseMaxTrimMs = 0.0;
        juce::String phraseAlignDetail;
        int vocalCutChecked = 0, vocalCutSafe = 0;
        auto isVocalCutSafe = [&](double t) -> bool
        {
            if (phraseMap.isSafe(t)) return true;
            if (phraseMap.whisperRefined)
                for (double c : phraseMap.whisperCuts)
                    if (std::abs(c - t) <= 0.05) return true;
            return false;
        };
        for (size_t pi = 0; pi < plan.size(); ++pi)
        {
            auto& p = plan[pi];
            const double dur = (double)p.lengthBars * 4.0 * beatSec;
            p.srcShiftSec = 0.0;
            p.srcLimitSec = dur;
            p.altShiftSec = 0.0;
            p.altLimitSec = dur;
            if (!phraseMap.valid || p.type == "intro") continue;
            const double nomStart = analysis.beat0Sec + (double)p.srcBar * 4.0 * beatSec;
            const double nomEnd = nomStart + dur;
            const bool isDrop = (p.type == "drop");
            const double maxShift = (phraseMap.whisperRefined ? 0.45 : 0.30) * barSec;
            const double sb = maxShift, sf = maxShift, eb = maxShift, ef = maxShift;
            const auto ar = alignToPhraseWindow(phraseMap, nomStart, nomEnd, sb, sf, eb, ef, isDrop ? 0.80 : 0.72);
            if (hasVocals)
            {
                vocalCutChecked += 2;
                vocalCutSafe += (isVocalCutSafe(ar.startSec) ? 1 : 0) + (isVocalCutSafe(ar.endSec) ? 1 : 0);
            }
            if (ar.aligned)
            {
                p.srcShiftSec = ar.shiftSec;
                p.srcLimitSec = juce::jlimit(0.25 * dur, dur, ar.endSec - ar.startSec);
                const double shiftMs = ar.shiftSec * 1000.0, trimMs = ar.trimSec * 1000.0;
                phraseMaxShiftMs = juce::jmax(phraseMaxShiftMs, std::fabs(shiftMs));
                phraseMaxTrimMs = juce::jmax(phraseMaxTrimMs, trimMs);
                if (std::fabs(shiftMs) > 15.0 || trimMs > 15.0)
                {
                    ++phraseAlignedCount;
                    if (phraseAlignDetail.isNotEmpty()) phraseAlignDetail << "；";
                    phraseAlignDetail << p.name << " 起点" << (shiftMs >= 0 ? "+" : "") << juce::String(shiftMs, 0)
                                      << "ms / 句尾留白" << juce::String(trimMs, 0) << "ms";
                }
            }
            // Drop2 备选分层窗口同样吸附乐句边界，保证人声+伴奏换源后仍切在句间停顿。
            if (p.altSrcBar >= 0)
            {
                const double nomAltStart = analysis.beat0Sec + (double)p.altSrcBar * 4.0 * beatSec;
                const double nomAltEnd = nomAltStart + dur;
                const auto arAlt = alignToPhraseWindow(phraseMap, nomAltStart, nomAltEnd, sb, sf, eb, ef, 0.80);
                if (hasVocals)
                {
                    vocalCutChecked += 2;
                    vocalCutSafe += (isVocalCutSafe(arAlt.startSec) ? 1 : 0) + (isVocalCutSafe(arAlt.endSec) ? 1 : 0);
                }
                if (arAlt.aligned)
                {
                    p.altShiftSec = arAlt.shiftSec;
                    p.altLimitSec = juce::jlimit(0.25 * dur, dur, arAlt.endSec - arAlt.startSec);
                    phraseMaxShiftMs = juce::jmax(phraseMaxShiftMs, std::fabs(arAlt.shiftSec * 1000.0));
                    phraseMaxTrimMs = juce::jmax(phraseMaxTrimMs, arAlt.trimSec * 1000.0);
                }
            }
        }
        // 阶段 3：标记各段入口是否为安全人声切点（能量谷/Whisper 边界），供母带人声呼吸式短淡入使用。
        std::vector<char> entryCutSafe(plan.size(), 0);
        for (size_t pi = 0; pi < plan.size(); ++pi)
        {
            const auto& p = plan[pi];
            if (p.type == "intro" || !hasVocals) { entryCutSafe[pi] = 1; continue; }
            const double secStart = analysis.beat0Sec + (double)p.srcBar * 4.0 * beatSec + p.srcShiftSec;
            bool ok = isVocalCutSafe(secStart);
            if (p.altSrcBar >= 0)
            {
                const double altStart = analysis.beat0Sec + (double)p.altSrcBar * 4.0 * beatSec + p.altShiftSec;
                ok = ok && isVocalCutSafe(altStart);
            }
            entryCutSafe[pi] = ok ? 1 : 0;
        }
        arr.vocalCutChecked = vocalCutChecked;
        arr.vocalCutSafe = vocalCutSafe;
        arr.vocalCutScore = vocalCutChecked > 0 ? juce::jlimit(0.0, 1.0, (double)vocalCutSafe / (double)vocalCutChecked)
                                                 : (hasVocals ? 0.5 : 1.0);
        if (phraseMap.valid)
        {
            const juce::String alignHead = (phraseMap.whisperRefined
                    ? juce::String("乐句边界对齐（2.9.0 精修模式·Whisper 语义乐句 + 能量谷兜底）：") + juce::String((int)phraseMap.whisperCuts.size()) + " 个乐句边界；"
                    : juce::String("人声切点对齐（2.9.0 默认流程·纯 CPU）：") + juce::String((int)phraseMap.valleys.size()) + " 个能量谷；")
                + juce::String(phraseAlignedCount) + " 个段落切点做了微调（最大位移 "
                + juce::String(phraseMaxShiftMs, 0) + " ms，最大句尾留白 " + juce::String(phraseMaxTrimMs, 0) + " ms）";
            em.progress(2, kSteps, 0.50f, 0.60f, "识别段落与情绪曲线",
                        "人声切点对齐：" + juce::String(phraseAlignedCount) + " 个段落切点已吸附到能量谷（最大位移 "
                            + juce::String(phraseMaxShiftMs, 0) + " ms）",
                        0, true,
                        alignHead + (phraseAlignDetail.isNotEmpty() ? ("；" + phraseAlignDetail) : juce::String("；所有切点原本就在能量谷内")));
        }

        const double totalBeats = (double)totalBars * 4.0;
        const double remixDurationSec = totalBeats * beatSec;
        const int totalSamples = juce::jmax(1, (int)std::llround(remixDurationSec * kRemixSr));
        result.durationBeats = totalBeats;
        result.sections.clear();
        juce::String planStr;
        for (size_t i = 0; i < plan.size(); ++i)
        {
            const auto& p = plan[i];
            RemixSection s;
            s.name = p.name; s.type = p.type; s.startBar = p.timelineBar; s.lengthBars = p.lengthBars;
            s.sourceStartBar = p.srcBar; s.altSourceStartBar = p.altSrcBar >= 0 ? p.altSrcBar : -1;
            s.drop2DiffLayers = p.diffLayers; s.drop2AltLayers = p.altLayers;
            s.startBeats = (double)p.timelineBar * 4.0; s.lengthBeats = (double)p.lengthBars * 4.0;
            result.sections.push_back(s);
            if (i > 0) planStr << " → ";
            planStr << p.name << "(" << p.lengthBars << ")";
        }
        em.progress(2, kSteps, 1.0f, 0.63f, "识别段落与情绪曲线",
                    "结构规划完成：共 " + juce::String(totalBars) + " 小节，预计 " + fmtDuration(remixDurationSec), 1, true,
                    "目标结构：" + planStr + "，合计 " + juce::String(totalBars) + " 小节（" + fmtDuration(remixDurationSec) + " @ "
                        + juce::String(analysis.bpm, 1) + " BPM）");
        if (cancelled()) { result.cancelled = true; return fail("已取消", 2, 0.63f); }

        // ---------------- Step 3: 手法库（Recipe）编排 ----------------
        em.progress(3, kSteps, 0.10f, 0.65f, "编排 DJ 手法库", "正在组合 Recipe：淡入扫频 / Build-up / Ethereal / Drop / 尾部淡出…", 0, true,
                    "载入 Recipe 手法库（v2.8.1）：FadeIn+Sweep / BuildUpRoll+Riser / RhythmAdaptiveDrumKit / EtherealVocal+Tail / FadeOutTail");
        const float drumKitScale = request.preset == "club" ? 1.12f : (request.preset == "ethereal" ? 0.88f : 1.0f);
        em.progress(3, kSteps, 0.35f, 0.665f, "编排 DJ 手法库",
                    "Recipe [IntroLift]：低通 280→18k Hz 扫频 + 4 拍淡入，低频逐步进入", 0, true,
                    "应用 [IntroLift]：开场 " + juce::String(mainBars) + " 小节，伴奏/鼓组/贝斯低通扫频 + 4 拍淡入，段落边界等功率交叉淡化");
        em.progress(3, kSteps, 0.50f, 0.675f, "编排 DJ 手法库",
                    drumsRewritten ? "Recipe [BuildUp]：去贝斯 + 重写鼓组前半轻律动 / 后半推进 + 军鼓滚奏 + 噪声 Riser + 反向镲"
                                   : "Recipe [BuildUp]：去贝斯 + 后半去原曲底鼓 + 军鼓滚奏 + 噪声 Riser + 反向镲",
                    0, true,
                    drumsRewritten ? "应用 [BuildUp]：Build " + juce::String(buildBars) + " 小节，重写鼓组前半轻律动、后半加强并接 2 拍军鼓滚奏 + Riser + 反向镲；去贝斯"
                                   : "应用 [BuildUp]：Build " + juce::String(buildBars) + " 小节，保留原曲鼓前半，后半高通 180→620 Hz 去底鼓保留军鼓/踩镲律动；贝斯前半保留（高通 28→380 Hz）后 2 拍淡出；2 拍军鼓滚奏 + Riser + 反向镲");
        em.progress(3, kSteps, 0.64f, 0.685f, "编排 DJ 手法库",
                    drumsRewritten ? "Recipe [DropImpact]：Sub Impact 落地 + AI 重写架子鼓鼓组（四踩/半拍 Kick / Clap / Snare / Hat）"
                                   : "Recipe [DropImpact]：Sub Impact 落地 + 保留原曲鼓组（节奏感强，不叠固定电子鼓）",
                    0, true,
                    drumsRewritten ? "应用 [DropImpact + AI DrumKit]：原曲节奏感 " + juce::String((int)std::llround(rhythm.score * 100.0f))
                                        + "/100（不强）→ Drop 使用 AI 重写整套架子鼓，增益倍数 " + juce::String(drumKitScale, 2)
                                   : "应用 [DropImpact]：原曲节奏感 " + juce::String((int)std::llround(rhythm.score * 100.0f))
                                        + "/100（强）→ 保留原曲鼓组，不叠加固定电子鼓层");
        em.progress(3, kSteps, 0.78f, 0.695f, "编排 DJ 手法库",
                    "Recipe [EtherealBreakdown]：抽离主唱 → 高通 200 Hz + 拍点延迟 + 长混响 72% 湿声 + 尾音延展 1 拍/2 秒；伴奏 900→350 Hz 低通铺底；去鼓去贝斯",
                    0, true,
                    "应用 [EtherealBreakdown]：去鼓/去贝斯，湿人声 HP 200 Hz + 轻低通 6.5k + 立体声延迟（反馈 0.45）+ 长混响（72% 湿/28% 干），段落内等功率淡出 + Build 预卷 1 拍交棒；Drop→Ethereal/Outro 取 Drop 最后 2 拍做 2.2 kHz 低通长混响尾音跨界承接，填满段落交界；伴奏低通铺底比人声低 4–6 dB"
                        + juce::String(hasVocals ? "" : "（无人声，使用纯器乐铺底）"));
        em.progress(3, kSteps, 0.92f, 0.705f, "编排 DJ 手法库",
                    "Recipe [MasterChain]：分段响度目标 + 鼓组侧链闪避 + 1.6:1 温和总线压缩 + 前视限幅", 0, true,
                    "应用 [MasterChain]：Intro -23→-19 / Groove -17.2 / Build -16.2→-11.8 / Drop1 -11.2 / Drop2 -10.8 / Ethereal -19.5→-20.5 / Outro -12→-42 LUFS；侧链由鼓组低频触发压低贝斯与伴奏；压缩后按段对齐 LUFS，最后前视限幅 -1 dBFS");
        em.progress(3, kSteps, 0.98f, 0.708f, "编排 DJ 手法库",
                    "Recipe [OutroTail]：全轨渐弱 + Crash 尾音", 0, true,
                    "应用 [OutroTail]：Outro 渐弱淡出，底鼓/贝斯提前收束；Drop→Outro 用 Drop 最后 2 拍混响尾音垫 1.5s；按平均目标 -27 LUFS 统一修正（不再用 -12→-42 增益斜坡反推高开头）");
        em.progress(3, kSteps, 1.0f, 0.71f, "编排 DJ 手法库",
                    "Recipe 组合完成，进入多轨渲染", 1, true,
                    "Recipe 编排完成：" + juce::String((int)plan.size()) + " 个段落、7 种手法，开始多轨离线渲染（不会改动当前工程）");

        // ---------------- Step 4: 多轨渲染 ----------------
        std::array<OutTrack, kTrackCount> tr;
        tr[kRef] = { juce::String::fromUTF8("原始参考 · 原始曲目（静音 A/B）"), "import", "#38BDF8", 0.80f, true, {} };
        tr[kVocal] = { juce::String::fromUTF8("人声 · 主唱"), "vocal", "#FB923C", 0.90f, false, {} };
        tr[kVocalAir] = { juce::String::fromUTF8("空灵氛围 · 湿人声/铺底（含尾音）"), "atmos", "#60A5FA", 0.95f, false, {} };
        tr[kDrums] = { drumsRewritten ? juce::String::fromUTF8("鼓组 · AI 重写架子鼓（节奏感弱）")
                                       : juce::String::fromUTF8("鼓组 · 原曲保留（节奏感强）"),
                       "drums", "#F5A524", drumsRewritten ? 0.86f : 0.80f, false, {} };
        tr[kBass] = { juce::String::fromUTF8("贝斯 · 原曲"), "bass", "#22D3EE", 0.80f, false, {} };
        tr[kOther] = { juce::String::fromUTF8("伴奏 · 其他乐器"), "other", "#34D399", 0.80f, false, {} };
        tr[kAiDrums] = { juce::String::fromUTF8("AI 鼓组 · 滚奏/过门层"), "drums", "#F97316", 0.55f, false, {} };
        tr[kFx] = { juce::String::fromUTF8("Build-up & FX · 氛围音效"), "atmos", "#A78BFA", 0.55f, false, {} };
        for (int i = 0; i < kTrackCount; ++i) { tr[(size_t)i].buf.setSize(2, totalSamples, false, true, false); tr[(size_t)i].buf.clear(); }
        if (request.keepReference)
        {
            tr[kRef].buf.setSize(2, stereo.getNumSamples(), false, true, false);
            for (int ch = 0; ch < 2; ++ch) tr[kRef].buf.copyFrom(ch, 0, stereo, ch, 0, stereo.getNumSamples());
        }
        const auto* vocalSrc = hasVocals ? stemVocals : nullptr;
        const auto* drumSrc = hasDrums ? stemDrums : nullptr;
        const auto* bassSrc = hasBass ? stemBass : nullptr;
        const auto* otherSrc = hasOther ? stemOther : nullptr;

        auto sectionSamples = [&](const PlanSec& p, int& dstStart, int& n, int& srcStart, int& srcN)
        {
            dstStart = (int)std::llround((double)p.timelineBar * 4.0 * beatSec * kRemixSr);
            n = (int)std::llround((double)p.lengthBars * 4.0 * beatSec * kRemixSr);
            n = juce::jmin(n, totalSamples - dstStart);
            srcStart = (int)std::llround((analysis.beat0Sec + (double)p.srcBar * 4.0 * beatSec + p.srcShiftSec) * kRemixSr);
            if (srcStart < 0) srcStart = 0;
            // 只取到完整乐句的句尾（+ 安全余量）；剩余时间留给混响/交叉淡化尾音，不硬切下一句
            const double lim = p.srcLimitSec > 0.0 ? p.srcLimitSec : (double)p.lengthBars * 4.0 * beatSec;
            srcN = juce::jlimit(0, n, (int)std::llround(lim * kRemixSr));
        };

        struct SecPos { int dstStart = 0, n = 0, srcStart = 0, srcN = 0, altSrcStart = 0, altSrcN = 0; };
        std::vector<SecPos> secPos(plan.size());
        for (size_t i = 0; i < plan.size(); ++i)
        {
            SecPos sp; sectionSamples(plan[i], sp.dstStart, sp.n, sp.srcStart, sp.srcN);
            if (plan[i].altSrcBar >= 0)
            {
                const double altStartSec = analysis.beat0Sec + (double)plan[i].altSrcBar * 4.0 * beatSec + plan[i].altShiftSec;
                sp.altSrcStart = juce::jmax(0, (int)std::llround(altStartSec * kRemixSr));
                const double limAlt = plan[i].altLimitSec > 0.0 ? plan[i].altLimitSec : (double)plan[i].lengthBars * 4.0 * beatSec;
                sp.altSrcN = juce::jlimit(0, sp.n, (int)std::llround(limAlt * kRemixSr));
                sp.altSrcN = juce::jmin(sp.altSrcN, juce::jmax(0, stereo.getNumSamples() - sp.altSrcStart));
            }
            secPos[i] = sp;
        }
        const int beatSamples = juce::jmax(1, (int)std::llround(beatSec * kRemixSr));
        auto xfadeSamplesFor = [&](const PlanSec& A, const PlanSec& B) -> int
        {
            if (B.type == "drop") return 0;
            if (A.type == "drop" && B.type == "ethereal") return 0;          // Drop→Ethereal 改由空灵段尾音承接，不再硬淡出留真空
            if (B.aiCrossfadeMs > 0 && B.type != "ethereal" && B.type != "outro"
                && !(A.type == "ethereal" && B.type == "build"))
            {
                const int aiXf = (int)std::llround((double)juce::jlimit(60, 800, B.aiCrossfadeMs) * 0.001 * kRemixSr);
                return juce::jlimit((int)std::llround(0.06 * kRemixSr), (int)std::llround(0.65 * kRemixSr), aiXf);
            }
            if (A.type == "ethereal" && B.type == "build") return beatSamples * 2; // 空灵→Build：2 拍等功率交叉淡化（湿尾音淡出 / 干声淡入）
            if (A.type == "ethereal" || B.type == "ethereal") return beatSamples / 2;
            if (A.type == "intro" && B.type == "groove") return beatSamples;
            if (A.type == "groove" && B.type == "build") return beatSamples;
            if (B.type == "outro") return beatSamples * 2;
            return beatSamples;
        };
        std::vector<int> xfOut(plan.size(), 0), xfIn(plan.size(), 0);
        for (size_t i = 0; i + 1 < plan.size(); ++i)
        {
            int xf = xfadeSamplesFor(plan[i], plan[i + 1]);
            if (xf > 0) xf = juce::jmin(xf, secPos[i].n / 4, secPos[i + 1].n / 4);
            xfOut[i] = juce::jmax(0, xf);
            const auto& A = plan[i];
            const auto& B = plan[i + 1];
            // 空灵→Build 也允许 Build 预卷 1 拍：干声在主音拍前淡入，与空灵湿尾音形成互补交叉淡化
            const bool allowPre = (B.type == "intro" || B.type == "groove" || B.type == "build" || B.type == "outro")
                && (A.type != "ethereal" || B.type == "build");
            xfIn[i + 1] = allowPre ? juce::jmax(0, xf) : 0;
        }
        // 2.9.1：有些段落的源起点就在 0（例如短素材 Groove 从第 0 小节开始），无法向前预卷采样。
        // 此时改用“前段尾音只做 30ms 防爆音收口 + 后段段首 35ms 平滑淡入”，避免前段淡到静音后后段瞬间顶满造成 30dB+ 跳变，
        // 也避免长淡出/长淡入在边界叠成能量真空；进入 Groove 前另加短 riser/反向镲/crash 做听感引导。
        std::vector<int> preActual(plan.size(), 0), postFadeIn(plan.size(), 0), shortOutFade(plan.size(), 0);
        for (size_t i = 1; i < plan.size(); ++i)
            preActual[i] = juce::jlimit(0, juce::jmax(0, juce::jmin(secPos[i].srcStart, secPos[i].dstStart)), xfIn[i]);
        for (size_t i = 0; i + 1 < plan.size(); ++i)
        {
            if (xfOut[i] <= 0) continue;
            if (preActual[i + 1] < xfOut[i] / 2)
            {
                // 无预卷空间时无法做“边界前重叠”，改用 30ms 防爆音收口 + 35ms 段首淡入（配合 riser/反向镲与 crash），
                // 避免长淡出/长淡入在边界叠成能量真空或电平落差。
                shortOutFade[i] = juce::jmin(xfOut[i], (int)std::llround(0.03 * kRemixSr));
                postFadeIn[i + 1] = juce::jmin(secPos[i + 1].n / 3, (int)std::llround(0.035 * kRemixSr));
            }
        }
        int lastEtherealIndex = -1;
        for (size_t i = 0; i < plan.size(); ++i)
            if (plan[i].type == "ethereal") lastEtherealIndex = (int)i;
        const int etherealTailSamples = (int)std::llround(juce::jmin(2.0, 4.0 * beatSec) * kRemixSr);
        std::vector<int> secTail(plan.size(), 0);
        // 仅当空灵段是全曲最后一段时才向段外延展尾音；有后续段落时尾音限制在本段内并用等功率交叉淡化交棒
        if (lastEtherealIndex >= 0 && lastEtherealIndex == (int)plan.size() - 1)
        {
            const auto& sp = secPos[(size_t)lastEtherealIndex];
            secTail[(size_t)lastEtherealIndex] = juce::jlimit(0, juce::jmax(0, totalSamples - (sp.dstStart + sp.n)), etherealTailSamples);
        }
        // 把上一段 Drop 的最后 2 拍做成低通 + 长混响的跨界尾音，铺到目标段开头（空灵段 / Outro 段）
        auto addDropReverbWash = [&](size_t prevIdx, int targetStart, int maxTailSamples, float gain)
        {
            if (prevIdx >= secPos.size() || prevIdx >= plan.size() || plan[prevIdx].type != "drop") return;
            const int preLen = juce::jmin(secPos[prevIdx].n, (int)std::llround(beatSec * 2.0 * kRemixSr));
            const int tailLen = juce::jmin(maxTailSamples, totalSamples - targetStart);
            if (preLen <= 32 || tailLen <= 32 || targetStart < 0) return;
            juce::AudioBuffer<float> wash(2, preLen + tailLen); wash.clear();
            for (int ti : { kVocal, kBass, kDrums, kOther })
            {
                const auto& srcBuf = tr[(size_t)ti].buf;
                const int bn = srcBuf.getNumSamples();
                const int end = juce::jmin(bn, secPos[prevIdx].dstStart + secPos[prevIdx].n);
                const int start = end - preLen;
                if (start < 0 || end <= start) continue;
                const float w = (ti == kDrums || ti == kBass) ? 0.72f : 0.92f;
                const int chs = srcBuf.getNumChannels();
                for (int ch = 0; ch < 2; ++ch)
                {
                    const int sc = juce::jmin(ch, chs - 1);
                    const float* p = srcBuf.getReadPointer(sc);
                    float* d = wash.getWritePointer(ch);
                    for (int i = 0; i < preLen; ++i) d[i] += p[start + i] * w;
                }
            }
            applyLowPass(wash, kRemixSr, 2200.0, 0.7);
            applyReverb(wash, kRemixSr, 0.93f, 0.38f, 0.86f, 0.10f, 1.0f);
            juce::AudioBuffer<float> tail(2, tailLen);
            for (int ch = 0; ch < 2; ++ch) tail.copyFrom(ch, 0, wash, ch, preLen, tailLen);
            applyFade(tail, kRemixSr, 0.015, 0.0, 1.0f);
            applyEqualPowerFadeOut(tail, tailLen);
            addBufferTo(tr[kVocalAir].buf, tail, targetStart, gain);
        };

        for (size_t pi = 0; pi < plan.size(); ++pi)
        {
            if (cancelled()) { result.cancelled = true; return fail("已取消", 4, 0.71f + 0.17f * ((float)pi / (float)plan.size())); }
            const auto& p = plan[pi];
            const auto& sp = secPos[pi];
            const int dstStart = sp.dstStart, n = sp.n, srcStart = sp.srcStart, srcN = sp.srcN;
            if (n <= 0) continue;
            const int pre = xfIn[pi];
            const int outXf = xfOut[pi];
            const float stepP = (float)pi / (float)juce::jmax(1, (int)plan.size());
            em.progress(4, kSteps, stepP, 0.71f + 0.17f * stepP, "渲染多轨音频",
                        "渲染段落 " + juce::String((int)pi + 1) + "/" + juce::String((int)plan.size()) + "：" + p.name, 0, false);
            auto copyX = [&](int ti, const juce::AudioBuffer<float>* src, float gain, int preRoll, int fadeOutSamples)
            {
                // 2.9.0：只复制完整乐句覆盖的源长度 srcN；句尾之后留白由尾音/交叉淡化承接
                copySliceEq(tr[(size_t)ti].buf, src, srcStart, dstStart, juce::jmin(n, srcN), gain, kRemixSr, preRoll, fadeOutSamples);
            };
            auto copyXAlt = [&](int ti, const juce::AudioBuffer<float>* src, float gain, int preRoll, int fadeOutSamples)
            {
                const int len = juce::jmin(n, sp.altSrcN);
                if (!src || len <= 32) return;
                copySliceEq(tr[(size_t)ti].buf, src, sp.altSrcStart, dstStart, len, gain, kRemixSr, preRoll, fadeOutSamples);
            };
            auto boundaryFadeOut = [&](double fallbackSec) -> int
            {
                if (outXf > 0)
                {
                    // 无预卷余量时改用 30ms 短防爆音收口，避免前段淡成静音造成边界能量凹谷/大跳变
                    if (pi < shortOutFade.size() && shortOutFade[pi] > 0)
                        return shortOutFade[pi];
                    return outXf;
                }
                return juce::jmax(1, (int)std::llround(fallbackSec * kRemixSr));
            };

            if (p.type == "intro")
            {
                const int fadeInSamples = juce::jmin(n / 2, beatSamples * 4);
                const int fo = boundaryFadeOut(0.03);
                const double foSec = (double)fo / kRemixSr;
                copySliceSweep(tr[kOther].buf, otherSrc, srcStart, dstStart, n, 0.92f, kRemixSr, (double)fadeInSamples / kRemixSr, foSec, true, 260.0, 18000.0);
                copySliceSweep(tr[kBass].buf, bassSrc, srcStart, dstStart, n, 0.80f, kRemixSr, (double)fadeInSamples / kRemixSr, foSec, true, 240.0, 5000.0);
                if (drumsRewritten)
                    renderSynthKitSection(tr[kDrums].buf, dstStart, n, beatSec, kRemixSr, "intro", request.preset, drumKitScale, 1.0f, 1.0f, 1100u + (juce::uint32)pi);
                else
                    copySliceSweep(tr[kDrums].buf, drumSrc, srcStart, dstStart, n, 0.85f, kRemixSr, (double)fadeInSamples / kRemixSr, foSec, true, 280.0, 16000.0);
            }
            else if (p.type == "groove")
            {
                const int fo = boundaryFadeOut(0.02);
                // 2.9.1：进入 Groove 前加短 riser + 反向镲 + 轻 crash，给段首一个自然“吸气”而不是干硬切入
                if (pi > 0)
                {
                    const int lead = juce::jmin(dstStart, beatSamples * 2);
                    if (lead > 32)
                    {
                        addRiser(tr[kFx].buf, dstStart - lead, lead, kRemixSr, 0.22f, 701u + (juce::uint32)pi);
                        addReverseCymbal(tr[kFx].buf, dstStart, lead, kRemixSr, 0.30f, 711u + (juce::uint32)pi);
                        addCrash(tr[kFx].buf, dstStart, kRemixSr, 0.12f, 721u + (juce::uint32)pi, 0.85, 6.2);
                    }
                }
                copyX(kVocal, vocalSrc, 0.94f, pre, fo);
                copyX(kBass, bassSrc, 0.86f, pre, fo);
                copyX(kOther, otherSrc, 0.88f, pre, fo);
                if (drumsRewritten)
                    renderSynthKitSection(tr[kDrums].buf, dstStart, n, beatSec, kRemixSr, "groove", request.preset, drumKitScale, 1.0f, 1.0f, 1200u + (juce::uint32)pi);
                else
                    copyX(kDrums, drumSrc, 0.88f, pre, fo);
            }
            else if (p.type == "build")
            {
                const int fo = boundaryFadeOut(0.02);
                copyX(kVocal, vocalSrc, 0.96f, pre, fo);
                copyX(kOther, otherSrc, 0.90f, pre, fo);
                const int half = n / 2;
                // 贝斯：前半保留并高通渐扫 + 淡出到中点，避免 Groove→Build 低频瞬间消失
                if (bassSrc)
                {
                    const int preBass = juce::jmin(pre, juce::jmin(srcStart, dstStart));
                    const int bassLen = juce::jmin(half + preBass, preBass + srcN);
                    const int bassFadeOut = juce::jmin(bassLen, (int)std::llround(beatSec * 2.0 * kRemixSr));
                    if (bassLen > preBass + 32)
                        copySliceSweepEnv(tr[kBass].buf, bassSrc, srcStart - preBass, dstStart - preBass, bassLen, 0.74f, kRemixSr,
                                          preBass > 0 ? preBass : (int)std::llround(0.02 * kRemixSr), bassFadeOut,
                                          false, 28.0, 380.0);
                }
                if (drumsRewritten)
                {
                    renderSynthKitSection(tr[kDrums].buf, dstStart, n, beatSec, kRemixSr, "build", request.preset, drumKitScale, 1.0f, 1.0f, 1300u + (juce::uint32)pi);
                }
                else
                {
                    if (drumSrc)
                    {
                        const int halfSrc = juce::jmin(half, srcN);
                        const int edge = juce::jmin(halfSrc / 2, (int)std::llround(beatSec * 0.10 * kRemixSr));
                        if (halfSrc > 32)
                            copySliceEq(tr[kDrums].buf, drumSrc, srcStart, dstStart, halfSrc, 0.86f, kRemixSr, pre, edge);
                        // 后半：高通渐扫去掉底鼓，但保留军鼓/踩镲的连续律动并渐隐，不再整轨断档
                        const int tailStart = srcStart + half;
                        const int tailLen = juce::jmin(n - half, juce::jmax(0, srcN - half), drumSrc->getNumSamples() - tailStart);
                        if (tailLen > 32)
                            copySliceSweepEnv(tr[kDrums].buf, drumSrc, tailStart, dstStart + half, tailLen, 0.66f, kRemixSr,
                                              (int)std::llround(0.02 * kRemixSr), (int)std::llround(beatSec * 0.5 * kRemixSr),
                                              false, 180.0, 620.0);
                    }
                    addSnareRoll(tr[kAiDrums].buf, dstStart + half, n - half, beatSec, kRemixSr, 0.20f, 0.46f, 101u + (juce::uint32)pi);
                }
                addRiser(tr[kFx].buf, dstStart, n, kRemixSr, 0.44f, 201u + (juce::uint32)pi);
                addReverseCymbal(tr[kFx].buf, dstStart + n, juce::jmin(n, beatSamples * 4), kRemixSr, 0.50f, 301u + (juce::uint32)pi);
            }
            else if (p.type == "drop")
            {
                const bool isSecondDrop = ((int)pi == drop2Idx) || (drop2Idx < 0 && pi > plan.size() / 2);
                const bool nextIsEthereal = (pi + 1 < plan.size() && plan[pi + 1].type == "ethereal");
                // 进入空灵段时 Drop 只做 5ms 防爆音收尾，后续由空灵段开头的低通尾音承接，避免 0.3–0.5s 真空
                const int fo = nextIsEthereal ? (int)std::llround(0.005 * kRemixSr) : boundaryFadeOut(0.02);
                const bool useAltLayers = (p.altSrcBar >= 0 && sp.altSrcN > 32);
                if (useAltLayers)
                {
                    // 阶段 2：Drop2 的人声+伴奏换成独立备选源（至少 2 层与 Drop1 不同），鼓组/贝斯仍沿用本段源，保持律动连续。
                    copyXAlt(kVocal, vocalSrc, 0.96f, 0, fo);
                    copyX(kBass, bassSrc, 0.88f, 0, fo);
                    copyXAlt(kOther, otherSrc, 0.88f, 0, fo);
                }
                else
                {
                    copyX(kVocal, vocalSrc, 0.96f, 0, fo);
                    copyX(kBass, bassSrc, 0.88f, 0, fo);
                    copyX(kOther, otherSrc, 0.88f, 0, fo);
                }
                if (drumsRewritten)
                    renderSynthKitSection(tr[kDrums].buf, dstStart, n, beatSec, kRemixSr, "drop", request.preset, drumKitScale, 1.0f, 1.0f, 1400u + (juce::uint32)pi);
                else
                    copyX(kDrums, drumSrc, 0.88f, 0, fo);
                addImpact(tr[kFx].buf, dstStart, kRemixSr, isSecondDrop ? 0.58f : 0.50f, 401u + (juce::uint32)pi);
                addCrash(tr[kFx].buf, dstStart, kRemixSr, isSecondDrop ? 0.28f : 0.22f, 451u + (juce::uint32)pi, 0.9, 5.8);
            }
            else if (p.type == "ethereal")
            {
                const int tail = secTail[pi];
                const int workLen = juce::jmin(n + tail, totalSamples - dstStart);
                if (workLen <= 0) continue;
                const bool vocalHere = vocalSrc && srcN > 0 && slicePeak(*vocalSrc, srcStart, srcN) > 1.0e-4f;
                // 有后续段落时空灵段在段尾等功率淡出（与下一段预卷交叉淡化），不再把尾音漏到下一段
                const int fadeOutLen = tail > 0 ? tail
                    : (outXf > 0 ? outXf : (int)std::llround(0.22 * kRemixSr));
                // Drop→Ethereal：把上一段 Drop 最后 2 拍做低通 + 长混响，只取跨界后的混响尾音铺在空灵段开头，
                // 承接 Drop 余韵并填满原来的 0.4–0.5s 真空（不再硬截断或重放 Drop 源曲）。
                if (pi > 0 && pi - 1 < plan.size() && plan[pi - 1].type == "drop")
                    addDropReverbWash(pi - 1, dstStart, juce::jmin((int)std::llround(beatSec * 4.0 * kRemixSr), workLen), 0.80f);
                if (vocalHere)
                {
                    juce::AudioBuffer<float> wet(2, workLen); wet.clear();
                    copySlice(wet, vocalSrc, srcStart, 0, juce::jmin(n, srcN), 1.0f, kRemixSr, 0.025, 0.10);
                    applyHighPass(wet, kRemixSr, 200.0, 0.7);
                    applyLowPass(wet, kRemixSr, 6500.0, 0.7);
                    const int dL = (int)std::llround(beatSec * 0.75 * kRemixSr);
                    const int dR = (int)std::llround(beatSec * 0.50 * kRemixSr);
                    applyStereoDelay(wet, kRemixSr, dL, dR, 0.45f, 0.40f);
                    applyReverb(wet, kRemixSr, 0.95f, 0.40f, 0.72f, 0.28f, 1.0f);
                    applyFade(wet, kRemixSr, 0.035, 0.0, 1.0f);
                    applyEqualPowerFadeOut(wet, fadeOutLen);
                    addBufferTo(tr[kVocalAir].buf, wet, dstStart, 0.98f);
                }
                const bool otherHere = otherSrc && srcN > 0 && slicePeak(*otherSrc, srcStart, srcN) > 1.0e-5f;
                const juce::AudioBuffer<float>* padSrc = otherHere ? otherSrc : &stereo;
                if (padSrc)
                {
                    juce::AudioBuffer<float> pad(2, workLen); pad.clear();
                    copySliceSweep(pad, padSrc, srcStart, 0, juce::jmin(n, srcN), otherHere ? 0.52f : 0.38f, kRemixSr, 0.08, 0.20, true, 900.0, 350.0);
                    applyLowPass(pad, kRemixSr, 5200.0, 0.7);
                    applyReverb(pad, kRemixSr, 0.90f, 0.42f, 0.46f, 0.82f, 1.0f);
                    applyFade(pad, kRemixSr, 0.05, 0.0, vocalHere ? 0.55f : 0.92f);
                    applyEqualPowerFadeOut(pad, fadeOutLen);
                    addBufferTo(tr[kVocalAir].buf, pad, dstStart, 1.0f);
                }
                addReverseCymbal(tr[kFx].buf, dstStart, juce::jmin(dstStart, beatSamples * 2), kRemixSr, 0.24f, 511u + (juce::uint32)pi);
                addReverseCymbal(tr[kFx].buf, dstStart + n, juce::jmin(n, beatSamples * 4), kRemixSr, 0.32f, 501u + (juce::uint32)pi);
            }
            else if (p.type == "outro")
            {
                const double fadeOut = (double)n / kRemixSr * 0.62;
                // Drop→Outro：用 Drop 最后 2 拍的混响尾音垫住 Outro 开头 1.5s，避免副歌人声/鼓组突然蒸发
                if (pi > 0 && plan[pi - 1].type == "drop")
                    addDropReverbWash(pi - 1, dstStart, (int)std::llround(beatSec * 3.0 * kRemixSr), 0.78f);
                copySliceEq(tr[kVocal].buf, vocalSrc, srcStart, dstStart, n, 0.86f, kRemixSr, pre, juce::jmin(n / 2, (int)std::llround(fadeOut * 0.90 * kRemixSr)));
                copySliceEq(tr[kOther].buf, otherSrc, srcStart, dstStart, n, 0.82f, kRemixSr, pre, juce::jmin(n / 2, (int)std::llround(fadeOut * kRemixSr)));
                copySliceEq(tr[kBass].buf, bassSrc, srcStart, dstStart, n, 0.78f, kRemixSr, pre, juce::jmin(n / 2, (int)std::llround(fadeOut * 0.82 * kRemixSr)));
                if (drumsRewritten)
                    renderSynthKitSection(tr[kDrums].buf, dstStart, n, beatSec, kRemixSr, "outro", request.preset, drumKitScale, 1.0f, 0.35f, 1500u + (juce::uint32)pi);
                else
                    copySliceEq(tr[kDrums].buf, drumSrc, srcStart, dstStart, n, 0.80f, kRemixSr, pre, juce::jmin(n / 2, (int)std::llround(fadeOut * 0.72 * kRemixSr)));
                addCrash(tr[kFx].buf, dstStart, kRemixSr, 0.20f, 601u + (juce::uint32)pi, 1.0, 4.8);
            }
            // 2.9.1：无预卷余量的段落入口做 35ms 防爆音平滑淡入，与前段 30ms 短收口共同避免静音缝隙
            if (pi < postFadeIn.size() && postFadeIn[pi] > 0)
            {
                const int pf = juce::jmin(postFadeIn[pi], totalSamples - dstStart);
                if (pf > 32)
                {
                    for (int ti = 1; ti < kTrackCount; ++ti)
                    {
                        auto& buf = tr[(size_t)ti].buf;
                        const int bn = juce::jmin(totalSamples, buf.getNumSamples());
                        const int len = juce::jmin(pf, bn - dstStart);
                        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                        {
                            float* ptr = buf.getWritePointer(ch) + dstStart;
                            for (int k = 0; k < len; ++k)
                                ptr[k] *= smoothStep((float)(k + 1) / (float)pf);
                        }
                    }
                }
            }
        }

        // 合成层相对电平
        scaleBufferDown(tr[kAiDrums].buf, 0.86f);
        scaleBufferDown(tr[kFx].buf, 0.88f);
        if (cancelled()) { result.cancelled = true; return fail("已取消", 4, 0.88f); }
        em.progress(4, kSteps, 1.0f, 0.88f, "渲染多轨音频", "全部 " + juce::String((int)plan.size()) + " 个段落渲染完成，进入分段响度与母带处理…", 1, true,
                    "多轨离线渲染完成：" + juce::String(totalSamples) + " 采样点 / " + fmtDuration(remixDurationSec)
                        + "；2.9.1 过渡处理：等功率交叉淡化 + 无预卷段尾首防爆音短收口/短淡入 + Groove 前短 riser/反向镲；开始分段响度 / 侧链 / 母带链与人声入口平滑处理");

        // 分段响度目标 + 侧链闪避 + 2:1 总线压缩 + 前视限幅（-1 dBFS）
        std::vector<MixSectionRange> mixRanges;
        for (size_t i = 0; i < plan.size(); ++i)
        {
            const auto& p = plan[i];
            const auto& sp = secPos[i];
            if (sp.n <= 0) continue;
            MixSectionRange rg;
            rg.name = p.name; rg.type = p.type;
            rg.startSample = sp.dstStart; rg.endSample = sp.dstStart + sp.n;
            rg.secondDrop = (p.type == "drop" && sp.dstStart > totalSamples / 2);
            mixRanges.push_back(rg);
        }
        const float sidechainDepth = request.preset == "club" ? 0.42f : (request.preset == "ethereal" ? 0.30f : 0.36f);
        const float limiterCeiling = 0.885f;
        MasterMixResult master = finalizeMixMaster(tr, mixRanges, totalSamples, kRemixSr, sidechainDepth, limiterCeiling, entryCutSafe);
        result.mixPeakDb = master.finalPeakDb;
        result.mixLufs = master.finalLufs;
        juce::String sectionMetricText;
        for (size_t i = 0; i < master.sections.size(); ++i)
        {
            const auto& m = master.sections[i];
            if (i > 0) sectionMetricText << " · ";
            sectionMetricText << m.name << " " << juce::String(m.lufsAfter, 1) << " LUFS / "
                              << juce::String(m.peakDb, 1) << " dB";
        }
        em.progress(4, kSteps, 1.0f, 0.885f, "渲染多轨音频",
                    "母带链完成：分段响度对齐 · 侧链 -" + juce::String(-master.sidechainDepthDb, 1) + " dB · 压缩 GR "
                        + juce::String(master.compMaxGrDb, 1) + " dB · 限幅 GR " + juce::String(master.limMaxGrDb, 1)
                        + " dB · 峰值 " + juce::String(master.finalPeakDb, 2) + " dBFS · 整体 "
                        + juce::String(master.finalLufs, 1) + " LUFS",
                    1, true,
                    "母带总线完成：分段响度曲线（Intro -23→-19 / Groove -17.2 / Build -16.2→-11.8 / Drop -11.2 / Drop2 -10.8 / Ethereal -19.5→-20.5 / Outro -12→-42 LUFS 目标）；鼓组低频侧链压低贝斯/伴奏 "
                        + juce::String(-master.sidechainDepthDb, 1) + " dB；总线压缩最大 GR " + juce::String(master.compMaxGrDb, 1)
                        + " dB；前视限幅最大 GR " + juce::String(master.limMaxGrDb, 1) + " dB（ceiling -1 dBFS）；整体 "
                        + juce::String(master.finalLufs, 1) + " LUFS / RMS " + juce::String(master.finalRmsDb, 1)
                        + " dBFS / 峰值 " + juce::String(master.finalPeakDb, 2) + " dBFS；边界人声入口平滑 "
                        + juce::String(master.vocalBoundarySmoothCount) + " 处");
        em.progress(4, kSteps, 1.0f, 0.887f, "渲染多轨音频", "分段响度实测完成", 0, true,
                    "分段响度实测：" + sectionMetricText);

        // 阶段 3：重建母带后终混，生成本地客观评估报告与轻量结构/Hook打分
        std::vector<float> finalMixL, finalMixR;
        mixDownTracks(tr, finalMixL, finalMixR, totalSamples);
        const RemixQualityReport quality = evaluateRemixQuality(tr, mixRanges, finalMixL, finalMixR, kRemixSr, rhythm, structure, drumsRewritten, arr);
        result.qualityScore = (float)quality.overallScore;
        result.qualityReport = quality.report;
        em.progress(4, kSteps, 1.0f, 0.888f, "渲染多轨音频", "本地评估完成", 1, true,
                    "本地评估报告：综合 " + juce::String(quality.overallScore, 1) + " / 100（" + quality.verdict
                        + "）；混音分 " + juce::String(quality.mixScore, 1) + " / 音乐编排分 " + juce::String(quality.musicScore, 1)
                        + "；分段响度 " + juce::String(quality.loudnessScore, 1) + " / 动态对比 " + juce::String(quality.dynamicsScore, 1)
                        + " / 峰值干净度 " + juce::String(quality.peakScore, 1) + " / 转场衔接 " + juce::String(quality.transitionScore, 1)
                        + " / 结构置信 " + juce::String(quality.structureScore, 1) + " / Hook 潜力 " + juce::String(quality.hookScore, 1)
                        + " / 素材多样性 " + juce::String(quality.sourceDiversityScore, 1) + " / 人声切点 " + juce::String(quality.vocalCutScore, 1)
                        + "；削波采样 " + juce::String(quality.totalClipSamples) + "，边界突变最大 "
                        + juce::String(quality.maxBoundaryStepRatio, 1) + "×");

        // 生成片段规格（每个段落按需切片，指向同一整轨 asset）
        std::vector<ClipSpec> clips;
        for (int ti = 1; ti < kTrackCount; ++ti)
        {
            for (size_t pi = 0; pi < plan.size(); ++pi)
            {
                const auto& p = plan[pi];
                const auto& sp = secPos[pi];
                const int dstStart = sp.dstStart;
                const int n = sp.n;
                if (n <= 0) continue;
                const int clipN = juce::jmin(n + (ti == kVocalAir ? secTail[pi] : 0), totalSamples - dstStart);
                if (clipN <= 0) continue;
                if (slicePeak(tr[(size_t)ti].buf, dstStart, clipN) < 1.0e-4f) continue;
                ClipSpec c;
                c.trackIndex = ti;
                c.name = p.name + " · " + tr[(size_t)ti].name;
                c.startBeats = (double)p.timelineBar * 4.0;
                c.lengthBeats = (double)clipN / (beatSec * kRemixSr);
                c.offsetSec = (double)dstStart / kRemixSr;
                c.durationSec = (double)clipN / kRemixSr;
                clips.push_back(c);
            }
        }

        // ---------------- Step 5: 生成 .aistudio 工程 ----------------
        em.progress(5, kSteps, 0.02f, 0.90f, "生成 .aistudio 工程", "正在把渲染好的分轨写入素材库并打包工程…", 0, true,
                    "开始生成工程：新建独立 .aistudio 工程文件，不覆盖当前工程");
        Project proj;
        proj.id = newId("p");
        const juce::String cleanSource = request.sourceName.trim().isNotEmpty() ? request.sourceName.trim() : juce::String("未命名音频");
        juce::String baseProjectName = cleanSource + juce::String::fromUTF8(" · DJ Remix");
        if (baseProjectName.length() > 64) baseProjectName = baseProjectName.substring(0, 64);
        proj.name = baseProjectName;
        proj.key = juce::String::fromUTF8("未分析");
        proj.bpm = analysis.bpm;
        proj.timeSigNum = 4; proj.timeSigDen = 4;
        proj.masterVolume = 0.86f;
        proj.loopEnabled = false;
        proj.loopStartBeats = 0.0;
        proj.loopEndBeats = totalBeats;
        proj.schemaVersion = 1;

        auto addAssetAndTrack = [&](int ti, const std::vector<ClipSpec>& trackClips, const juce::String& clipNameForRef) -> bool
        {
            auto& ot = tr[(size_t)ti];
            if (ti != kRef && trackClips.empty()) return true;
            if (bufferPeak(ot.buf) < 1.0e-5f) return true;
            Asset a;
            const juce::String assetId = store.storeAudioBufferAsAsset(ot.buf, (int)kRemixSr, ot.name, "remix", ot.role, a);
            if (assetId.isEmpty()) return false;
            a.id = assetId;
            a.name = ot.name;
            a.kind = "remix";
            a.role = ot.role;
            a.durationSec = (double)ot.buf.getNumSamples() / kRemixSr;
            a.sampleRate = (int)kRemixSr;
            a.channels = 2;
            proj.assets[a.id] = a;
            Track t;
            t.id = newId("track");
            t.name = ot.name; t.kind = "audio"; t.role = ot.role; t.color = ot.color;
            t.volume = ot.volume; t.pan = 0.0f; t.muted = ot.muted;
            if (ti == kRef)
            {
                Clip c;
                c.id = newId("clip"); c.name = clipNameForRef.isNotEmpty() ? clipNameForRef : juce::String::fromUTF8("原始参考（静音）");
                c.kind = "audio"; c.assetId = a.id;
                c.startBeats = 0.0; c.lengthBeats = a.durationSec / secPerBeat;
                c.offsetSec = 0.0; c.durationSec = a.durationSec;
                c.gain = 1.0f; c.fadeInSec = 0.0; c.fadeOutSec = 0.0;
                t.clips.push_back(c);
            }
            else
            {
                for (const auto& cs : trackClips)
                {
                    Clip c;
                    c.id = newId("clip"); c.name = cs.name; c.kind = "audio"; c.assetId = a.id;
                    c.startBeats = cs.startBeats; c.lengthBeats = cs.lengthBeats;
                    c.offsetSec = cs.offsetSec; c.durationSec = cs.durationSec;
                    c.gain = 1.0f; c.fadeInSec = 0.0; c.fadeOutSec = 0.0;
                    t.clips.push_back(c);
                }
            }
            proj.tracks.push_back(t);
            return true;
        };

        // 轨道顺序：原始参考（静音）→ 人声 → 空灵氛围 → 鼓组 → 贝斯 → 伴奏 → AI 鼓组 → FX
        std::vector<int> assetTrackOrder { kRef, kVocal, kVocalAir, kDrums, kBass, kOther, kAiDrums, kFx };
        bool assetOk = true;
        for (size_t k = 0; k < assetTrackOrder.size(); ++k)
        {
            const int ti = assetTrackOrder[k];
            std::vector<ClipSpec> trackClips;
            for (const auto& c : clips) if (c.trackIndex == ti) trackClips.push_back(c);
            if (ti == kRef && !request.keepReference) continue;
            if (!addAssetAndTrack(ti, trackClips, {})) assetOk = false;
            em.progress(5, kSteps, 0.10f + 0.55f * ((float)(k + 1) / (float)assetTrackOrder.size()), 0.91f + 0.045f * ((float)(k + 1) / (float)assetTrackOrder.size()),
                        "生成 .aistudio 工程",
                        "写入素材 " + juce::String((int)k + 1) + "/" + juce::String((int)assetTrackOrder.size()) + "：" + tr[(size_t)ti].name,
                        0, false);
        }
        if (!assetOk)
            return fail("工程生成失败：写入分轨素材失败（请检查数据目录磁盘空间与权限）", 5, 0.93f);
        if (proj.tracks.empty())
            return fail("工程生成失败：没有可用的渲染轨道", 5, 0.92f);

        const juce::File projectDir = request.outputDir.getFullPathName().isNotEmpty()
                                         ? request.outputDir : store.projectsDir();
        if (!projectDir.isDirectory()) projectDir.createDirectory();
        const juce::String safeBase = juce::File::createLegalFileName(baseProjectName);
        juce::File outFile = projectDir.getChildFile(safeBase + ".aistudio");
        int suffix = 2;
        while (outFile.existsAsFile()) outFile = projectDir.getChildFile(safeBase + " " + juce::String(suffix++) + ".aistudio");
        juce::String saveErr;
        const bool saved = store.saveProjectFile(proj, outFile, &saveErr);
        if (!saved)
            return fail("工程保存失败：" + (saveErr.isNotEmpty() ? saveErr : juce::String("未知错误")), 5, 0.96f);
        result.projectFile = outFile;
        int totalClipCount = 0;
        for (const auto& t : proj.tracks) totalClipCount += (int)t.clips.size();
        result.trackCount = (int)proj.tracks.size();
        result.clipCount = totalClipCount;
        em.progress(5, kSteps, 1.0f, 0.96f, "生成 .aistudio 工程",
                    "工程已保存：" + outFile.getFileName() + "（" + juce::String(result.trackCount) + " 轨 / "
                        + juce::String(result.clipCount) + " 片段）",
                    1, true,
                    "工程已生成：" + outFile.getFileName() + " · " + juce::String(result.trackCount) + " 条轨道 / "
                        + juce::String(result.clipCount) + " 个可编辑 Clip");
        if (cancelled()) { result.cancelled = true; return fail("已取消", 5, 0.96f); }

        // ---------------- Step 6: 写入日志与计划 JSON ----------------
        em.progress(6, kSteps, 0.15f, 0.97f, "写入 AI 操作日志", "保存逐条操作日志与 Recipe 编排计划，方便复盘…", 0, true,
                    "写入 AI 操作日志与编排计划 JSON…");
        juce::String summary = juce::String(analysis.bpm, 1) + " BPM · " + juce::String(totalBars) + " 小节 · "
            + fmtDuration(remixDurationSec) + " · " + juce::String(result.trackCount) + " 轨 · " + juce::String(result.clipCount) + " 片段";
        result.summary = summary;
        result.title = baseProjectName;
        result.specialistUsed = aiUsed;
        result.specialistSummary = aiUsed ? aiSummary : aiError;
        const double mixPeak = dbToGain(master.finalPeakDb);
        const double mixRms = dbToGain(master.finalRmsDb);
        const juce::String drumModeStr = drumsRewritten ? "rewrite" : (rhythmStrong ? "preserve" : "preserve_disabled");

        const juce::String ts = juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S");
        const juce::File logDir = request.logDir.isDirectory() ? request.logDir : store.dataDir().getChildFile("remix_logs");
        if (!logDir.isDirectory()) logDir.createDirectory();
        juce::String logBase = ts + "_" + juce::File::createLegalFileName(cleanSource);
        if (logBase.length() > 90) logBase = logBase.substring(0, 90);
        const juce::File logFile = logDir.getChildFile(logBase + ".log");
        const juce::File planFile = logDir.getChildFile(logBase + ".json");
        result.logFile = logFile;
        result.planFile = planFile;

        // 构建计划 JSON
        auto* planObj = new juce::DynamicObject();
        planObj->setProperty("title", baseProjectName);
        planObj->setProperty("source", cleanSource);
        planObj->setProperty("preset", request.preset);
        planObj->setProperty("presetName", remixPresetDisplayName(request.preset));
        planObj->setProperty("bpm", analysis.bpm);
        planObj->setProperty("bpmConfidence", (double)analysis.confidence);
        planObj->setProperty("bars", totalBars);
        planObj->setProperty("durationSec", remixDurationSec);
        planObj->setProperty("projectFile", outFile.getFullPathName());
        planObj->setProperty("trackCount", result.trackCount);
        planObj->setProperty("clipCount", result.clipCount);
        planObj->setProperty("mixPeak", mixPeak);
        planObj->setProperty("mixRms", mixRms);
        planObj->setProperty("hasVocals", hasVocals);
        planObj->setProperty("specialistModelEnabled", request.useSpecialistModel);
        planObj->setProperty("specialistUsed", aiUsed);
        planObj->setProperty("specialistSummary", aiUsed ? aiSummary : aiError);
        planObj->setProperty("specialistRequestMs", aiRequestMs);
        {
            auto* sp = new juce::DynamicObject();
            sp->setProperty("task", "remix_arrangement");
            sp->setProperty("used", aiUsed);
            sp->setProperty("error", aiUsed ? juce::String() : aiError);
            sp->setProperty("anchorsApplied", aiAnchorsApplied);
            sp->setProperty("requestMs", aiRequestMs);
            juce::Array<juce::var> sa;
            for (const auto& s : aiSections)
            {
                auto* so = new juce::DynamicObject();
                so->setProperty("id", s.id);
                so->setProperty("role", s.role);
                so->setProperty("startSec", s.startSec);
                so->setProperty("endSec", s.endSec);
                so->setProperty("startBar", s.startBar + 1);
                so->setProperty("endBar", s.endBar);
                so->setProperty("emotion", s.emotion);
                so->setProperty("energy", s.energy);
                so->setProperty("vocalIntensity", s.vocal);
                so->setProperty("confidence", s.confidence);
                sa.add(juce::var(so));
            }
            sp->setProperty("sections", sa);
            juce::Array<juce::var> ta;
            for (const auto& tr : aiTransitions)
            {
                auto* to = new juce::DynamicObject();
                to->setProperty("from", tr.from);
                to->setProperty("to", tr.to);
                to->setProperty("type", tr.type);
                to->setProperty("intensity", tr.intensity);
                to->setProperty("crossfadeMs", tr.crossfadeMs);
                to->setProperty("fx", tr.fx);
                to->setProperty("reason", tr.reason);
                ta.add(juce::var(to));
            }
            sp->setProperty("transitions", ta);
            planObj->setProperty("specialist", sp);
        }
        planObj->setProperty("rhythmScore", (double)rhythm.score);
        planObj->setProperty("rhythmBeatCoverage", (double)rhythm.beatCoverage);
        planObj->setProperty("rhythmGridAlignment", (double)rhythm.gridAlignment);
        planObj->setProperty("rhythmPulseClarity", (double)rhythm.pulseClarity);
        planObj->setProperty("rhythmKickPerBeat", (double)rhythm.kickPerBeat);
        planObj->setProperty("drumsRewritten", drumsRewritten);
        planObj->setProperty("drumMode", drumModeStr);
        planObj->setProperty("mixLufs", (double)master.finalLufs);
        planObj->setProperty("mixRmsDb", (double)master.finalRmsDb);
        planObj->setProperty("mixPeakDb", (double)master.finalPeakDb);
        {
            auto* ro = new juce::DynamicObject();
            ro->setProperty("score", (double)rhythm.score);
            ro->setProperty("beatCoverage", (double)rhythm.beatCoverage);
            ro->setProperty("gridAlignment", (double)rhythm.gridAlignment);
            ro->setProperty("pulseClarity", (double)rhythm.pulseClarity);
            ro->setProperty("contrast", (double)rhythm.contrast);
            ro->setProperty("kickPerBeat", (double)rhythm.kickPerBeat);
            ro->setProperty("threshold", 0.56);
            ro->setProperty("strong", rhythmStrong);
            ro->setProperty("drumMode", drumModeStr);
            planObj->setProperty("rhythm", ro);
        }
        {
            auto* mo = new juce::DynamicObject();
            mo->setProperty("finalPeakDb", (double)master.finalPeakDb);
            mo->setProperty("finalRmsDb", (double)master.finalRmsDb);
            mo->setProperty("finalLufs", (double)master.finalLufs);
            mo->setProperty("compMaxGrDb", (double)master.compMaxGrDb);
            mo->setProperty("limMaxGrDb", (double)master.limMaxGrDb);
            mo->setProperty("sidechainDepthDb", (double)master.sidechainDepthDb);
            mo->setProperty("limiterCeilingDb", -1.0);
            planObj->setProperty("master", mo);
        }
        planObj->setProperty("qualityScore", quality.overallScore);
        planObj->setProperty("musicScore", quality.musicScore);
        planObj->setProperty("mixScore", quality.mixScore);
        planObj->setProperty("qualityReport", quality.report);
        planObj->setProperty("quality", quality.toJson());
        planObj->setProperty("keyName", arr.keyName);
        planObj->setProperty("keyTonic", analysis.keyTonic);
        planObj->setProperty("keyMajor", analysis.keyMajor);
        planObj->setProperty("keyConfidence", (double)analysis.keyConfidence);
        planObj->setProperty("gridStability", analysis.gridStability);
        planObj->setProperty("gridDriftMs", arr.gridDriftMs);
        planObj->setProperty("downbeatRotation", analysis.downbeatRotation);
        planObj->setProperty("barPhaseConfidence", structure.barPhaseConfidence);
        planObj->setProperty("structureConfidence", structure.structureConfidence);
        planObj->setProperty("chromaDiversity", structure.chromaDiversity);
        planObj->setProperty("phraseStep", structure.phraseBars);
        planObj->setProperty("conservativeMode", structure.conservativeMode);
        {
            auto* vo = new juce::DynamicObject();
            vo->setProperty("boundarySmoothCount", master.vocalBoundarySmoothCount);
            vo->setProperty("breathSafeCount", master.vocalBreathSafeCount);
            vo->setProperty("repairCount", master.vocalRepairCount);
            planObj->setProperty("vocalBreath", vo);
        }
        {
            auto* ao = new juce::DynamicObject();
            ao->setProperty("mode", structure.conservativeMode ? "conservative" : "standard");
            ao->setProperty("modeLabel", arr.arrangementModeLabel);
            ao->setProperty("candidatePlans", arr.candidatePlans);
            ao->setProperty("selectedPlanIndex", arr.selectedPlanIndex);
            ao->setProperty("selectedPlanScore", arr.selectedPlanScore);
            ao->setProperty("candidateScores", arr.candidateScores);
            ao->setProperty("drop2DiffLayers", arr.drop2DiffLayers);
            ao->setProperty("drop2AltSourceBar", arr.drop2AltSourceBar);
            ao->setProperty("drop2AltLayers", arr.drop2AltLayers);
            ao->setProperty("candidateEvaluations", arr.candidateEvaluations);
            ao->setProperty("reassignedSections", arr.reassignedSections);
            ao->setProperty("reassignmentDetail", arr.reassignmentDetail);
            ao->setProperty("totalSourceBars", arr.totalSourceBars);
            ao->setProperty("uniqueSourceBars", arr.uniqueSourceBars);
            ao->setProperty("duplicateSourceRatio", arr.duplicateSourceRatio);
            ao->setProperty("sourceDiversityScore", arr.sourceDiversityScore);
            ao->setProperty("vocalCutChecked", arr.vocalCutChecked);
            ao->setProperty("vocalCutSafe", arr.vocalCutSafe);
            ao->setProperty("vocalCutScore", arr.vocalCutScore);
            planObj->setProperty("arrangement", ao);
        }
        juce::Array<juce::var> secArr;
        for (const auto& s : result.sections)
        {
            auto* so = new juce::DynamicObject();
            so->setProperty("name", s.name); so->setProperty("type", s.type);
            so->setProperty("startBar", s.startBar); so->setProperty("lengthBars", s.lengthBars);
            so->setProperty("sourceStartBar", s.sourceStartBar);
            so->setProperty("altSourceStartBar", s.altSourceStartBar);
            so->setProperty("drop2DiffLayers", s.drop2DiffLayers);
            so->setProperty("drop2AltLayers", s.drop2AltLayers);
            so->setProperty("startBeats", s.startBeats); so->setProperty("lengthBeats", s.lengthBeats);
            if ((size_t)(&s - result.sections.data()) < plan.size())
            {
                const auto& p = plan[(size_t)(&s - result.sections.data())];
                so->setProperty("aiEmotion", p.aiEmotion);
                so->setProperty("aiEnergy", p.aiEnergy);
                so->setProperty("aiTransition", p.aiTransition);
                so->setProperty("aiCrossfadeMs", p.aiCrossfadeMs);
                so->setProperty("aiFx", p.aiFx);
                so->setProperty("aiReason", p.aiReason);
            }
            secArr.add(juce::var(so));
        }
        planObj->setProperty("structure", structure.toJson());
        planObj->setProperty("sections", secArr);
        juce::Array<juce::var> mixMetricsArr;
        for (size_t mi = 0; mi < master.sections.size(); ++mi)
        {
            const auto& m = master.sections[mi];
            auto* mo = new juce::DynamicObject();
            mo->setProperty("name", m.name); mo->setProperty("type", m.type);
            if (mi < result.sections.size())
            {
                mo->setProperty("sourceStartBar", result.sections[mi].sourceStartBar);
                mo->setProperty("lengthBars", result.sections[mi].lengthBars);
            }
            mo->setProperty("rawLufs", (double)m.rawLufs);
            mo->setProperty("lufsAfter", (double)m.lufsAfter);
            mo->setProperty("peakDb", (double)m.peakDb);
            mo->setProperty("trimStartDb", (double)m.trimStartDb);
            mo->setProperty("trimEndDb", (double)m.trimEndDb);
            mixMetricsArr.add(juce::var(mo));
        }
        planObj->setProperty("sectionMetrics", mixMetricsArr);
        juce::Array<juce::var> recipes;
        recipes.add("IntroLift：低通扫频 280→18k Hz + 4 拍淡入 + 段落等功率交叉淡化");
        recipes.add(drumsRewritten ? "RhythmAdaptiveDrumKit：节奏感不足 → AI 重写整套架子鼓（Kick/Clap/Snare/Hat），Build 后半军鼓滚奏"
                                   : "RhythmAdaptiveDrumKit：节奏感强 → 保留原曲鼓组；Build 后半去底鼓 + 军鼓滚奏");
        recipes.add("DropImpact：Sub Impact + Crash + 重写/保留鼓组（不再固定叠加 4/4 电子鼓层）");
        recipes.add("EtherealBreakdown：低能量人声桥段选源 + 湿人声 HP200/延迟/长混响 72% + 尾音缓冲区延长；伴奏低通铺底");
        recipes.add("MasterChain：分段 LUFS 目标 + 鼓组低频侧链 + 1.6:1 温和总线压缩 + 压缩后分段对齐 + 前视限幅 -1 dBFS");
        recipes.add("OutroTail：渐弱淡出 + Crash 尾韵");
        recipes.add("Humanize / A-B：独立静音原始参考轨，可按段落人工微调");
        planObj->setProperty("recipes", recipes);
        juce::Array<juce::var> logArr;
        for (const auto& l : em.lines) logArr.add(l);
        planObj->setProperty("logs", logArr);
        planObj->setProperty("summary", summary);
        planObj->setProperty("diagnostics",
            juce::String("nBars=") + juce::String(nBars) + " mainBars=" + juce::String(mainBars)
                + " peakStart=" + juce::String(peakStart) + " drop2=" + juce::String(drop2Start)
                + " groove=" + juce::String(grooveStart) + " vocalHook=" + juce::String(vocalHookStart)
                + " ethereal=" + juce::String(etherealStart) + " outro=" + juce::String(outroStart)
                + " barPhase=" + juce::String(structure.barPhaseConfidence, 2)
                + " chorus1=" + juce::String(structure.chorus1Start) + " chorus2=" + juce::String(structure.chorus2Start)
                + " chorusReused=" + juce::String(structure.chorus2Reused ? 1 : 0)
                + " verse=" + juce::String(structure.verseStart) + " bridge=" + juce::String(structure.bridgeStart)
                + " build1=" + juce::String(structure.build1Start) + " build2=" + juce::String(structure.build2Start)
                + " rhythmScore=" + juce::String(rhythm.score, 2) + " drumMode=" + drumModeStr
                + " mixPeak=" + juce::String(master.finalPeakDb, 2) + "dBFS"
                + " mixRms=" + juce::String(master.finalRmsDb, 2) + "dBFS"
                + " mixLufs=" + juce::String(master.finalLufs, 2) + "LUFS"
                + " compGR=" + juce::String(master.compMaxGrDb, 2) + "dB"
                + " limGR=" + juce::String(master.limMaxGrDb, 2) + "dB"
                + " sidechain=" + juce::String(master.sidechainDepthDb, 2) + "dB"
                + " qualityScore=" + juce::String(quality.overallScore, 1)
                + " musicScore=" + juce::String(quality.musicScore, 1)
                + " mixScore=" + juce::String(quality.mixScore, 1)
                + " key=" + arr.keyName + "(" + juce::String(arr.keyConfidence, 2) + ")"
                + " keyConfidence=" + juce::String(arr.keyConfidence, 2)
                + " gridStability=" + juce::String(arr.gridStability, 2)
                + " gridDriftMs=" + juce::String(arr.gridDriftMs, 0)
                + " downbeatRotation=" + juce::String(arr.downbeatRotation)
                + " structureConfidence=" + juce::String(arr.structureConfidence, 2)
                + " conservative=" + juce::String(arr.conservativeMode ? 1 : 0)
                + " sourceDiversity=" + juce::String(arr.sourceDiversityScore, 1)
                + " duplicateSourceRatio=" + juce::String(arr.duplicateSourceRatio, 2)
                + " uniqueSourceBars=" + juce::String(arr.uniqueSourceBars) + "/" + juce::String(arr.totalSourceBars)
                + " vocalCutScore=" + juce::String(arr.vocalCutScore, 2)
                + " vocalCutSafe=" + juce::String(arr.vocalCutSafe) + "/" + juce::String(arr.vocalCutChecked)
                + " candidateEvals=" + juce::String(arr.candidateEvaluations)
                + " reassigned=" + juce::String(arr.reassignedSections)
                + " clipSamples=" + juce::String(quality.totalClipSamples)
                + " boundaryStepMax=" + juce::String(quality.maxBoundaryStepRatio, 1)
                + " totalBeats=" + juce::String(totalBeats, 1) + " sections=" + juce::String((int)plan.size())
                + " specialistUsed=" + juce::String(aiUsed ? 1 : 0)
                + " specialistAnchors=" + juce::String(aiAnchorsApplied)
                + " specialistSections=" + juce::String((int)aiSections.size())
                + " specialistTransitions=" + juce::String((int)aiTransitions.size())
                + " specialistMs=" + juce::String(aiRequestMs, 0));
        result.diagnostics = planObj->getProperty("diagnostics").toString();

        // 日志正文
        juce::String logText;
        logText << "声澜 Studio · AI DJ Remix 操作日志\n";
        logText << "工程：" << baseProjectName << "\n";
        logText << "源音频：" << cleanSource << "\n";
        logText << "预设：" << remixPresetDisplayName(request.preset) << "\n";
        logText << "BPM：" << juce::String(analysis.bpm, 2) << "（置信度 " << juce::String(analysis.confidence * 100.0f, 0) << "%）\n";
        logText << "时长：" << fmtDuration(remixDurationSec) << " / " << juce::String(totalBars) << " 小节\n";
        logText << "输出：" << outFile.getFullPathName() << "\n";
        logText << "汇总：" << summary << "\n";
        logText << structure.summary << "\n";
        logText << "选源依据：" << structure.selectionBasis << "\n";
        logText << "调性与网格：调性 " << arr.keyName << "（置信度 " << juce::String(arr.keyConfidence * 100.0, 0)
                << "%）· 首拍校验旋转 " << juce::String(arr.downbeatRotation) << " 拍 · 网格稳定度 "
                << juce::String(arr.gridStability, 2) << "（最大漂移 " << juce::String(arr.gridDriftMs, 0)
                << " ms）· 结构综合置信度 " << juce::String(arr.structureConfidence * 100.0, 0) << "%\n";
        logText << "编排策略：" << arr.arrangementModeLabel << " · 源素材去重 " << juce::String(arr.uniqueSourceBars)
                << "/" << juce::String(arr.totalSourceBars) << " 小节（重复率 " << juce::String(arr.duplicateSourceRatio * 100.0, 0)
                << "%，多样性得分 " << juce::String(arr.sourceDiversityScore, 1) << "）· 人声切点安全 " << juce::String(arr.vocalCutSafe)
                << "/" << juce::String(arr.vocalCutChecked) << (arr.reassignmentDetail.isNotEmpty() ? " · 重选源：" + arr.reassignmentDetail : juce::String()) << "\n";
        logText << "专项模型分析：" << (aiUsed ? aiSummary : (juce::String("未采用（") + (aiError.isNotEmpty() ? aiError : juce::String("未启用")) + "）")) << "\n";
        if (aiUsed)
        {
            juce::String aiSecLine;
            for (const auto& s : aiSections)
                aiSecLine << s.role << "[" << juce::String(s.startSec, 0) << "–" << juce::String(s.endSec, 0) << "s"
                          << (s.emotion.isNotEmpty() ? "·" + s.emotion : juce::String()) << "] ";
            logText << "专项模型识别段落：" << aiSecLine.trimEnd() << "\n";
            juce::String aiTrLine;
            for (size_t pi = 1; pi < plan.size(); ++pi)
            {
                const auto& p = plan[pi];
                if (p.aiTransition.isEmpty()) continue;
                aiTrLine << plan[pi - 1].type << "→" << p.type << " " << p.aiTransition
                         << "(" << p.aiCrossfadeMs << "ms" << (p.aiFx.isNotEmpty() ? " · " + p.aiFx : juce::String())
                         << (p.aiReason.isNotEmpty() ? " · " + p.aiReason : juce::String()) << ")；";
            }
            if (aiTrLine.isNotEmpty()) logText << "专项模型转场：" << aiTrLine.trimEnd() << "\n";
        }
        logText << "节奏感判定：" << juce::String((int)std::llround(rhythm.score * 100.0f)) << "/100（拍点覆盖 "
                << juce::String((int)std::llround(rhythm.beatCoverage * 100.0f)) << "% / 网格对齐 "
                << juce::String((int)std::llround(rhythm.gridAlignment * 100.0f)) << "% / 脉冲清晰度 "
                << juce::String((int)std::llround(rhythm.pulseClarity * 100.0f)) << "%）· 阈值 56 分\n";
        logText << "鼓组策略：" << (drumsRewritten ? juce::String("节奏感不强 → AI 重写整套架子鼓鼓组")
                                                    : (rhythmStrong ? juce::String("节奏感强 → 保留原曲鼓组")
                                                                    : juce::String("节奏感弱但已关闭鼓组重写 → 保留原曲鼓组"))) << "\n";
        logText << "母带摘要：整体 " << juce::String(master.finalLufs, 1) << " LUFS / RMS " << juce::String(master.finalRmsDb, 1)
                << " dBFS / 峰值 " << juce::String(master.finalPeakDb, 2) << " dBFS；压缩 GR " << juce::String(master.compMaxGrDb, 1)
                << " dB / 限幅 GR " << juce::String(master.limMaxGrDb, 1) << " dB / 侧链 " << juce::String(master.sidechainDepthDb, 1) << " dB\n";
        {
            juce::String segLine;
            for (const auto& m : master.sections)
                segLine << m.name << " " << juce::String(m.lufsAfter, 1) << " LUFS / " << juce::String(m.peakDb, 1) << " dB · ";
            logText << "分段响度：" << segLine.trimCharactersAtEnd(" ·") << "\n";
        }
        logText << quality.report << "\n";
        logText << "------------------------------------------------------------\n";
        for (const auto& l : em.lines) logText << l << "\n";
        logText << "------------------------------------------------------------\n";
        logText << "完成。生成工程含 " << juce::String(result.trackCount) << " 条轨道、" << juce::String(result.clipCount)
                << " 个可编辑片段；所有处理已烘焙到独立分轨，可在编曲视图中逐 Clip 微调。\n";
        logFile.replaceWithText(logText);
        planFile.replaceWithText(juce::JSON::toString(juce::var(planObj), true));

        em.progress(6, kSteps, 1.0f, 1.0f, "写入 AI 操作日志",
                    "全部完成：" + summary, 1, true,
                    "DJ Remix 生成完成：" + summary + "，工程已就绪并自动载入编曲视图");
        result.ok = true;
        result.logs = em.lines;
        return result;
    }
}