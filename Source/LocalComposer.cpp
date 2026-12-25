#include "LocalComposer.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace sl
{
    namespace
    {
        struct ScaleInfo
        {
            int rootPc = 0; // C
            bool minor = true;
            juce::String label;
        };

        ScaleInfo parseKey(const juce::String& key)
        {
            ScaleInfo s;
            const auto k = key.trim();
            const auto low = k.toLowerCase();
            int base = 0;
            if (low.isNotEmpty())
            {
                const auto c = low[0];
                if (c == 'c') base = 0;
                else if (c == 'd') base = 2;
                else if (c == 'e') base = 4;
                else if (c == 'f') base = 5;
                else if (c == 'g') base = 7;
                else if (c == 'a') base = 9;
                else if (c == 'b') base = 11;
                if (low.length() > 1)
                {
                    if (low[1] == '#') base++;
                    else if (low[1] == 'b') base--;
                }
            }
            s.rootPc = ((base % 12) + 12) % 12;
            const bool hasMajor = low.contains("maj") || low.contains("major") || low.contains("大调");
            const bool hasMinor = low.contains("min") || low.contains("小调") || low.endsWith("m");
            s.minor = hasMajor ? false : (hasMinor || !hasMajor);
            s.label = k;
            return s;
        }

        const int majorScale[7] = { 0, 2, 4, 5, 7, 9, 11 };
        const int minorScale[7] = { 0, 2, 3, 5, 7, 8, 10 };

        int scaleSemitone(const ScaleInfo& s, int degree)
        {
            const int oct = (int)std::floor((double)degree / 7.0);
            int idx = degree - oct * 7;
            if (idx < 0) idx += 7;
            const int* sc = s.minor ? minorScale : majorScale;
            return oct * 12 + sc[idx];
        }

        int scaleMask(const ScaleInfo& s)
        {
            int mask = 0;
            for (int d = 0; d < 7; ++d)
                mask |= 1 << (((s.rootPc + scaleSemitone(s, d)) % 12 + 12) % 12);
            return mask;
        }

        bool isScalePc(const ScaleInfo& s, int pc)
        {
            return (scaleMask(s) & (1 << (((pc % 12) + 12) % 12))) != 0;
        }

        int nearestScaleMidi(const ScaleInfo& s, int target)
        {
            for (int d = 0; d <= 6; ++d)
            {
                if (isScalePc(s, target + d)) return target + d;
                if (isScalePc(s, target - d)) return target - d;
            }
            return target;
        }

        double midiHz(double midi) { return 440.0 * std::pow(2.0, (midi - 69.0) / 12.0); }

        struct StemBuf
        {
            juce::AudioBuffer<float> buf;
            double sr;
            StemBuf(int channels, int samples, double sampleRate) : buf(channels, samples), sr(sampleRate) { buf.clear(); }

            void addSample(int ch, int idx, float v)
            {
                if (idx >= 0 && idx < buf.getNumSamples() && ch >= 0 && ch < buf.getNumChannels())
                    buf.getWritePointer(ch)[idx] += v;
            }
        };

        void panGains(double pan, float& l, float& r)
        {
            const double p = juce::jlimit(-1.0, 1.0, pan);
            l = (float)std::cos((p * 0.5 + 0.5) * juce::MathConstants<double>::halfPi);
            r = (float)std::sin((p * 0.5 + 0.5) * juce::MathConstants<double>::halfPi);
        }

        float softClip(float x) { return std::tanh(x); }

        void normalizeStem(juce::AudioBuffer<float>& b, float peakDb)
        {
            float peak = 0.0f;
            for (int ch = 0; ch < b.getNumChannels(); ++ch)
                if (b.getNumSamples() > 0) peak = juce::jmax(peak, b.getMagnitude(ch, 0, b.getNumSamples()));
            if (peak < 1e-5f) return;
            const float target = juce::Decibels::decibelsToGain(peakDb);
            b.applyGain(target / peak);
            for (int ch = 0; ch < b.getNumChannels(); ++ch)
            {
                auto* d = b.getWritePointer(ch);
                for (int i = 0; i < b.getNumSamples(); ++i) d[i] = softClip(d[i]);
            }
        }

        // ---------------- 鼓组与打击乐 ----------------
        void addKick(StemBuf& out, double startSec, float gain, bool longTail = false, double tune = 1.0)
        {
            const int start = (int)(startSec * out.sr);
            const int len = (int)((longTail ? 0.46 : 0.30) * out.sr);
            double phase = 0.0;
            for (int i = 0; i < len; ++i)
            {
                const double t = i / out.sr;
                const double f = (45.0 + 112.0 * std::exp(-t * 30.0)) * tune;
                phase += 2.0 * juce::MathConstants<double>::pi * f / out.sr;
                double env = std::exp(-t * (longTail ? 8.5 : 11.5));
                if (t < 0.003) env *= t / 0.003;
                const float body = (float)(std::sin(phase) * env);
                const float click = (float)(std::exp(-t * 190.0) * 0.10 * std::sin(2.0 * juce::MathConstants<double>::pi * 1700.0 * t));
                const float v = std::tanh((body + click) * 1.45f) * gain;
                out.addSample(0, start + i, v * 0.98f);
                out.addSample(1, start + i, v);
            }
        }

        void addNoiseHit(StemBuf& out, double startSec, float gain, double decay, double hpCoef,
                         int waveShape = 0, double startHz = 0.0, double pan = 0.0)
        {
            const int start = (int)(startSec * out.sr);
            const int len = (int)(juce::jmin(0.7, 6.0 / juce::jmax(5.0, decay)) * out.sr);
            juce::Random rng((juce::int64)((int)(startSec * out.sr) * 2654435761LL + 37));
            float lp = 0.0f;
            double phase = 0.0;
            float pl, pr; panGains(pan, pl, pr);
            // 修正旧实现把 0.94 直接当一阶低通系数导致“高通”实际截止在 20kHz、镲片几乎无声的问题：
            // 这里把 hpCoef(0..1) 映射为明确的 250Hz..9kHz 高通截止频率，再换算低通系数。
            const double hpNorm = juce::jlimit(0.0, 1.0, hpCoef);
            const double cutoffHz = juce::jlimit(220.0, 11000.0, 250.0 + hpNorm * hpNorm * 9000.0);
            const float lpCoef = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * (float)cutoffHz / (float)out.sr);
            for (int i = 0; i < len; ++i)
            {
                const double t = i / out.sr;
                const float n = rng.nextFloat() * 2.0f - 1.0f;
                lp += lpCoef * (n - lp);
                float h = n - lp;
                if (waveShape == 1)
                {
                    phase += 2.0 * juce::MathConstants<double>::pi * (startHz * (1.0 + 0.45 * std::exp(-t * 35.0))) / out.sr;
                    h += (float)(std::sin(phase) * 0.55);
                }
                const float env = (float)std::exp(-t * decay);
                const float v = h * env * gain;
                out.addSample(0, start + i, v * pl);
                out.addSample(1, start + i, v * pr);
            }
        }

        void addHat(StemBuf& out, double startSec, float gain, double decay, double hp, double pan = 0.18)
        {
            addNoiseHit(out, startSec, gain, decay, hp, 0, 0.0, pan);
        }

        void addSnare(StemBuf& out, double startSec, float gain, double tune = 1.0, bool clap = false)
        {
            // 高频噪声 + 中频噪声 + 185Hz 鼓腔，避免只有低频或只有刺耳噪声
            addNoiseHit(out, startSec, gain * 0.72f, 25.0, 0.66, 1, 185.0 * tune, 0.04);
            addNoiseHit(out, startSec, gain * 0.34f, 20.0, 0.36, 0, 0.0, -0.05);
            if (clap)
            {
                addNoiseHit(out, startSec, gain * 0.28f, 30.0, 0.62, 0, 0.0, -0.12);
                addNoiseHit(out, startSec + 0.011, gain * 0.24f, 32.0, 0.62, 0, 0.0, 0.10);
            }
        }

        void addTom(StemBuf& out, double startSec, float gain, double tune = 1.0)
        {
            const int start = (int)(startSec * out.sr);
            const int len = (int)(0.36 * out.sr);
            double phase = 0.0;
            for (int i = 0; i < len; ++i)
            {
                const double t = i / out.sr;
                const double f = (82.0 + 65.0 * std::exp(-t * 22.0)) * tune;
                phase += 2.0 * juce::MathConstants<double>::pi * f / out.sr;
                const double env = std::exp(-t * 9.0) * std::min(1.0, t / 0.004);
                const float v = (float)(std::sin(phase) * env) * gain;
                out.addSample(0, start + i, v * 0.97f);
                out.addSample(1, start + i, v);
            }
        }

        void addRiser(StemBuf& out, double startSec, double durSec, float gain)
        {
            const int start = (int)(startSec * out.sr);
            const int len = (int)(durSec * out.sr);
            juce::Random rng((juce::int64)(start + 991));
            float lp = 0.0f;
            for (int i = 0; i < len; ++i)
            {
                const double t = i / (double)juce::jmax(1, len);
                const float n = rng.nextFloat() * 2.0f - 1.0f;
                lp += 0.12f * (n - lp);
                const float h = n - lp;
                const float env = (float)(t * t);
                const float v = h * env * gain;
                out.addSample(0, start + i, v);
                out.addSample(1, start + i, v * 0.92f);
            }
        }

        // ---------------- 有音高音色 ----------------
        // 柔和电钢 / 键盘：基频 + 2/3 次谐波 + 轻微 detune 叠层，指数包络
        void addKeys(StemBuf& out, double startSec, double durSec, double freq, float gain, double pan,
                     double bright = 0.5, double detuneCents = 0.0)
        {
            const int start = (int)(startSec * out.sr);
            const int len = juce::jmax(1, (int)(durSec * out.sr));
            float pl, pr; panGains(pan, pl, pr);
            const double f1 = freq * std::pow(2.0, detuneCents / 1200.0);
            const double f2 = freq * std::pow(2.0, -detuneCents / 1200.0);
            double p1 = 0.0, p2 = 0.0;
            const double inc1 = f1 / out.sr, inc2 = f2 / out.sr;
            const double decayRate = 1.55 + (1.0 - bright) * 0.75;
            for (int i = 0; i < len; ++i)
            {
                const double t = i / out.sr;
                double env = 1.0;
                if (t < 0.006) env = t / 0.006;
                const double rem = durSec - t;
                if (rem < 0.08) env *= juce::jmax(0.0, rem / 0.08);
                env *= std::exp(-t * decayRate);
                const double a = 2.0 * juce::MathConstants<double>::pi * p1;
                const double b = 2.0 * juce::MathConstants<double>::pi * p2;
                const double base = 0.62 * std::sin(a) + 0.38 * std::sin(b);
                const double harm2 = (0.16 + bright * 0.14) * std::sin(2.0 * a + 0.2) * std::exp(-t * 4.0);
                const double tine = (0.05 + bright * 0.09) * std::sin(3.0 * a + 0.6) * std::exp(-t * 7.0);
                const float v = (float)((base + harm2 + tine) * env * gain);
                out.addSample(0, start + i, v * pl);
                out.addSample(1, start + i, v * pr);
                p1 += inc1 * (1.0 + 0.0008 * std::sin(2.0 * juce::MathConstants<double>::pi * 4.8 * t));
                p2 += inc2;
            }
        }

        // 宽立体声铺底：两路轻微失谐的 saw+triangle，慢起音/释音
        void addPad(StemBuf& out, double startSec, double durSec, double freq, float gain, double pan,
                    double attack = 0.25, double release = 0.5, double bright = 0.4, double detuneCents = 7.0)
        {
            const int start = (int)(startSec * out.sr);
            const int len = juce::jmax(1, (int)(durSec * out.sr));
            float pl, pr; panGains(pan, pl, pr);
            const double fL = freq * std::pow(2.0, detuneCents / 1200.0);
            const double fR = freq * std::pow(2.0, -detuneCents / 1200.0);
            double pL = 0.0, pR = 0.0, pS = 0.0;
            const double incL = fL / out.sr, incR = fR / out.sr, incS = freq / out.sr;
            const float cutoff = (float)juce::jlimit(500.0, 9000.0, 900.0 + bright * 5200.0);
            const float lpCoef = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * cutoff / (float)out.sr);
            float lpL = 0.0f, lpR = 0.0f;
            auto saw = [](double p) { p -= std::floor(p); return 2.0 * p - 1.0; };
            for (int i = 0; i < len; ++i)
            {
                const double t = i / out.sr;
                double env = 1.0;
                if (attack > 0 && t < attack) env = 0.5 - 0.5 * std::cos(juce::MathConstants<double>::pi * t / attack);
                const double rem = durSec - t;
                if (release > 0 && rem < release) env *= juce::jmax(0.0, 0.5 - 0.5 * std::cos(juce::MathConstants<double>::pi * rem / release));
                const double sL = saw(pL), sR = saw(pR);
                lpL += lpCoef * ((float)(0.55 * sL + 0.28 * std::sin(2.0 * juce::MathConstants<double>::pi * pS)) - lpL);
                lpR += lpCoef * ((float)(0.55 * sR + 0.28 * std::sin(2.0 * juce::MathConstants<double>::pi * pS)) - lpR);
                const float vL = lpL * (float)(env * gain);
                const float vR = lpR * (float)(env * gain);
                out.addSample(0, start + i, vL * pl * 1.25f);
                out.addSample(1, start + i, vR * pr * 1.25f);
                pL += incL; pR += incR; pS += incS;
            }
        }

        // 合成主旋律音色：支持 saw/tri/sine、轻微 vibrato 与包络
        void addLeadTone(StemBuf& out, double startSec, double durSec, double freq, float gain, int waveType,
                         double attack, double release, double pan, double vibratoCents = 0.0, double decayRate = 0.35)
        {
            const int start = (int)(startSec * out.sr);
            const int len = juce::jmax(1, (int)(durSec * out.sr));
            float pl, pr; panGains(pan, pl, pr);
            double phase = 0.0;
            const float cutoff = (float)juce::jlimit(600.0, 12000.0, freq * (waveType == 1 ? 4.5 : 6.5));
            const float lpCoef = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * cutoff / (float)out.sr);
            float lp = 0.0f;
            for (int i = 0; i < len; ++i)
            {
                const double t = i / out.sr;
                double env = 1.0;
                if (attack > 0 && t < attack) env = t / attack;
                const double rem = durSec - t;
                if (release > 0 && rem < release) env *= juce::jmax(0.0, rem / release);
                env *= std::exp(-t * decayRate);
                const double vib = 1.0 + (vibratoCents / 1200.0) * std::sin(2.0 * juce::MathConstants<double>::pi * 5.1 * t) * std::min(1.0, t / 0.25);
                phase += freq * vib / out.sr;
                const double p = phase - std::floor(phase);
                double raw = 0.0;
                if (waveType == 1) raw = 4.0 * std::abs(p - 0.5) - 1.0;
                else if (waveType == 2) raw = 2.0 * p - 1.0;
                else if (waveType == 3) raw = p < 0.5 ? 1.0 : -1.0;
                else raw = std::sin(2.0 * juce::MathConstants<double>::pi * p);
                raw = 0.78 * raw + 0.22 * std::sin(2.0 * juce::MathConstants<double>::pi * 2.0 * p);
                lp += lpCoef * ((float)raw - lp);
                const float v = lp * (float)(env * gain);
                out.addSample(0, start + i, v * pl);
                out.addSample(1, start + i, v * pr);
            }
        }

        void addBassTone(StemBuf& out, double startSec, double durSec, double freq, float gain, int waveType, int styleId)
        {
            const int start = (int)(startSec * out.sr);
            const int len = juce::jmax(1, (int)(durSec * out.sr));
            double phase = 0.0;
            const double inc = freq / out.sr;
            const float cutoff = (float)juce::jlimit(240.0, 1400.0, freq * (styleId == 1 ? 5.0 : styleId == 2 ? 4.2 : 3.2));
            const float lpCoef = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * cutoff / (float)out.sr);
            float lp = 0.0f;
            for (int i = 0; i < len; ++i)
            {
                const double t = i / out.sr;
                double env = 1.0;
                if (t < 0.006) env = t / 0.006;
                const double rem = durSec - t;
                if (rem < 0.06) env *= juce::jmax(0.0, rem / 0.06);
                env *= std::exp(-t * (styleId == 2 ? 1.8 : 1.1));
                phase += inc;
                const double p = phase - std::floor(phase);
                double raw = 0.72 * std::sin(2.0 * juce::MathConstants<double>::pi * p);
                if (waveType == 1) raw += 0.32 * (2.0 * p - 1.0);
                else if (waveType == 2) raw += 0.22 * (p < 0.5 ? 1.0 : -1.0);
                else raw += 0.12 * std::sin(4.0 * juce::MathConstants<double>::pi * p);
                lp += lpCoef * ((float)raw - lp);
                const float v = lp * (float)(env * gain);
                out.addSample(0, start + i, v);
                out.addSample(1, start + i, v);
            }
        }

        // ---------------- 效果器 ----------------
        void applyHighShelf(juce::AudioBuffer<float>& b, double sr, double cutoffHz, double gainDb)
        {
            if (gainDb <= 0.0 || b.getNumSamples() <= 0) return;
            const float extra = juce::Decibels::decibelsToGain((float)gainDb) - 1.0f;
            const float coef = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * (float)cutoffHz / (float)sr);
            for (int ch = 0; ch < b.getNumChannels(); ++ch)
            {
                auto* d = b.getWritePointer(ch);
                float lp = 0.0f;
                for (int i = 0; i < b.getNumSamples(); ++i)
                {
                    const float x = d[i];
                    lp += coef * (x - lp);
                    d[i] = x + (x - lp) * extra;
                }
            }
        }

        void applyReverb(juce::AudioBuffer<float>& b, float wet, float room = 0.55f, float damp = 0.5f)
        {
            if (wet <= 0.0f || b.getNumChannels() < 2 || b.getNumSamples() < 16) return;
            juce::Reverb reverb;
            juce::Reverb::Parameters p;
            p.roomSize = room;
            p.damping = damp;
            p.wetLevel = wet;
            p.dryLevel = 1.0f;
            p.width = 1.0f;
            reverb.setParameters(p);
            reverb.processStereo(b.getWritePointer(0), b.getWritePointer(1), b.getNumSamples());
        }

        void addStereoDelay(juce::AudioBuffer<float>& b, double sr, double delaySec, double mixAmt)
        {
            const int d = juce::jmax(1, (int)(delaySec * sr));
            const int n = b.getNumSamples();
            if (b.getNumChannels() < 2 || d >= n || mixAmt <= 0.0) return;
            auto* L = b.getWritePointer(0);
            auto* R = b.getWritePointer(1);
            for (int i = d; i < n; ++i)
            {
                L[i] += (float)mixAmt * R[i - d];
                R[i] += (float)mixAmt * L[i - d];
            }
        }

        void applySidechain(juce::AudioBuffer<float>& b, double sr, const std::vector<double>& kickTimes,
                            double depth, double releaseSec = 0.12)
        {
            if (depth <= 0.0 || kickTimes.empty()) return;
            const int n = b.getNumSamples();
            const int len = (int)(juce::jmin(0.35, 4.0 * releaseSec) * sr);
            for (double kt : kickTimes)
            {
                const int s = (int)(kt * sr);
                if (s < 0 || s >= n) continue;
                for (int i = 0; i < len && s + i < n; ++i)
                {
                    const double tt = i / sr;
                    double g;
                    if (tt < 0.004) g = 1.0 - depth * (tt / 0.004);
                    else g = 1.0 - depth * std::exp(-(tt - 0.004) / releaseSec);
                    for (int ch = 0; ch < b.getNumChannels(); ++ch) b.getWritePointer(ch)[s + i] *= (float)g;
                }
            }
        }

        // ---------------- 和声与乐句规划 ----------------
        struct ChordInfo
        {
            int degree = 0;
            int rootMidi = 48;
            std::array<int, 4> rel { 0, 3, 7, 10 };
            std::array<int, 4> voicing { 55, 60, 64, 67 };
        };

        ChordInfo makeChord(const ScaleInfo& s, int degree, bool useDominant)
        {
            ChordInfo c;
            c.degree = ((degree % 7) + 7) % 7;
            const int rootSemi = scaleSemitone(s, c.degree);
            for (int k = 0; k < 4; ++k) c.rel[(size_t)k] = scaleSemitone(s, c.degree + 2 * k) - rootSemi;
            if (c.degree == 4 && useDominant) c.rel = { 0, 4, 7, 10 };
            int r = s.rootPc + rootSemi;
            while (r < 48) r += 12;
            while (r >= 60) r -= 12;
            c.rootMidi = r;
            return c;
        }

        std::array<int, 4> voiceChord(const ChordInfo& c, const std::array<int, 4>* prev, int voicingVariant)
        {
            static const int defaults[3][4] = { { 55, 60, 64, 67 }, { 57, 62, 65, 69 }, { 52, 59, 64, 67 } };
            std::array<int, 4> out {};
            for (int k = 0; k < 4; ++k)
            {
                const int target = prev != nullptr ? (*prev)[(size_t)k] : defaults[juce::jlimit(0, 2, voicingVariant)][k];
                const int pc = (((c.rootMidi + c.rel[(size_t)k]) % 12) + 12) % 12;
                int chosen = 48 + ((pc - 48) % 12 + 12) % 12;
                int bestDist = 9999;
                for (int p = 48 + ((pc - 48) % 12 + 12) % 12; p <= 84; p += 12)
                {
                    const int d = std::abs(p - target);
                    if (d < bestDist) { bestDist = d; chosen = p; }
                }
                out[(size_t)k] = chosen;
            }
            std::sort(out.begin(), out.end());
            return out;
        }

        std::array<int, 8> progressionFor(int styleId, int variant)
        {
            static const int table[6][2][8] = {
                { { 0, 5, 3, 4, 0, 5, 2, 4 }, { 0, 3, 5, 4, 0, 5, 3, 4 } }, // lofi
                { { 5, 3, 0, 4, 5, 3, 0, 4 }, { 5, 3, 0, 4, 3, 4, 0, 0 } }, // synthwave
                { { 5, 3, 0, 4, 5, 3, 0, 4 }, { 0, 5, 3, 4, 0, 5, 3, 4 } }, // house
                { { 0, 3, 5, 4, 0, 3, 6, 4 }, { 0, 5, 3, 4, 0, 3, 5, 0 } }, // ambient
                { { 0, 5, 3, 4, 0, 6, 5, 4 }, { 0, 5, 3, 4, 5, 6, 4, 0 } }, // cinematic
                { { 5, 3, 0, 4, 5, 3, 0, 0 }, { 5, 3, 0, 4, 3, 4, 0, 0 } }  // pop
            };
            const int sid = juce::jlimit(0, 5, styleId);
            const int v = ((variant % 2) + 2) % 2;
            std::array<int, 8> out {};
            for (int i = 0; i < 8; ++i) out[(size_t)i] = table[sid][v][i];
            return out;
        }

        struct RhythmEv { double beat; double dur; int accent; };
        using Cell = std::vector<RhythmEv>;

        const Cell& rhythmCell(int styleId, bool second)
        {
            static const Cell lofiA = { {0.0,0.8,1},{1.5,0.45,0},{2.5,0.85,1},{3.25,0.5,0} };
            static const Cell lofiB = { {0.0,0.5,1},{0.75,0.4,0},{2.0,0.95,1},{3.25,0.55,0} };
            static const Cell synthA = { {0.0,0.95,1},{1.0,0.45,0},{1.5,0.45,0},{2.5,0.45,1},{3.0,0.7,0} };
            static const Cell synthB = { {0.0,0.7,1},{1.0,0.7,0},{2.0,0.45,1},{2.5,0.9,0} };
            static const Cell houseA = { {0.0,0.45,1},{1.0,0.45,0},{2.0,0.45,1},{2.5,0.45,0},{3.5,0.4,0} };
            static const Cell houseB = { {0.0,0.7,1},{1.5,0.45,0},{2.0,0.45,1},{3.0,0.7,0} };
            static const Cell popA = { {0.0,0.5,1},{1.0,0.5,0},{1.5,0.5,0},{2.5,0.75,1},{3.25,0.5,0} };
            static const Cell popB = { {0.0,0.9,1},{1.5,0.5,0},{2.0,0.75,1},{3.0,0.8,0} };
            static const Cell cineA = { {0.0,1.9,1},{2.5,1.2,0} };
            static const Cell cineB = { {0.0,1.4,1},{1.75,0.75,0},{3.0,1.4,0} };
            static const Cell ambA = { {0.0,2.3,1},{3.0,0.8,0} };
            static const Cell ambB = { {0.0,3.0,1} };
            switch (styleId)
            {
                case 0: return second ? lofiB : lofiA;
                case 1: return second ? synthB : synthA;
                case 2: return second ? houseB : houseA;
                case 3: return second ? ambB : ambA;
                case 4: return second ? cineB : cineA;
                default: return second ? popB : popA;
            }
        }

        struct LeadEvent { double beat; double durBeats; int midi; double vel; bool accent; };

        struct CandidatePlan
        {
            int id = 0;
            int progVariant = 0, motifVariant = 0, rhythmVariant = 0, voicingVariant = 0;
            double brightness = 0.5, swingBeats = 0.0;
            std::vector<ChordInfo> chords;
            std::vector<LeadEvent> lead;
            double symbolicScore = 0.0;
            double audioScore = 0.0;
            double totalScore = 0.0;
        };

        CandidatePlan buildCandidate(int candidateIdx, int styleId, const ScaleInfo& scale, int bars, double bpm, int seed)
        {
            CandidatePlan p;
            p.id = candidateIdx;
            juce::Random rng(seed + candidateIdx * 7919 + 123);
            p.progVariant = (candidateIdx + styleId) % 2;
            p.motifVariant = (candidateIdx / 2) % 3;
            p.rhythmVariant = (candidateIdx / 6) % 2;
            p.voicingVariant = (candidateIdx / 12) % 3;
            p.brightness = 0.32 + 0.48 * ((candidateIdx * 37 + 13) % 100) / 100.0;
            p.swingBeats = styleId == 0 ? 0.085 + 0.055 * rng.nextDouble() : (styleId == 5 ? 0.028 : (styleId == 2 ? 0.024 : 0.0));

            const auto prog = progressionFor(styleId, p.progVariant);
            std::array<int, 4> prevVoicing {};
            p.chords.reserve((size_t)bars);
            for (int bar = 0; bar < bars; ++bar)
            {
                ChordInfo c = makeChord(scale, prog[(size_t)(bar % 8)], true);
                c.voicing = voiceChord(c, bar > 0 ? &prevVoicing : nullptr, p.voicingVariant);
                p.chords.push_back(c);
                prevVoicing = c.voicing;
            }

            static const int shapeTable[3][8] = {
                { 0, 1, 2, 3, 2, 1, 0, 1 },
                { 0, 2, 1, 3, 2, 0, 1, 2 },
                { 0, 1, 3, 2, 1, 2, 0, 3 }
            };
            const bool longForm = bars >= 8;
            int prevPitch = -1;
            for (int bar = 0; bar < bars; ++bar)
            {
                const int bIn8 = longForm ? bar % 8 : bar;
                bool intro = longForm ? bIn8 < 2 : bar == 0;
                const bool sectionB = longForm ? (bIn8 >= 4 && bIn8 < 6) : (bar == bars - 1 && bars >= 4 ? false : bar == 2);
                if (styleId == 3) intro = (bar == 0); // ambient 除首小节外用稀疏旋律
                if (intro) continue;
                bool useSecond = sectionB || ((bar % 2) == 1);
                if (p.rhythmVariant == 1 && !sectionB) useSecond = !useSecond;
                if (styleId == 3) useSecond = (bar % 2 == 1);
                const auto& cell = rhythmCell(styleId, useSecond);
                const int shapeIdx = (p.motifVariant + (sectionB ? 1 : 0)) % 3;
                const int* shape = shapeTable[shapeIdx];
                const int shapeOffset = sectionB ? 2 : 0;
                const ChordInfo& chord = p.chords[(size_t)bar];
                const int leadRoot = 60 + (((chord.rootMidi % 12) + 12) % 12);
                for (int idx = 0; idx < (int)cell.size(); ++idx)
                {
                    const auto& ev = cell[(size_t)idx];
                    const int toneIdx = shape[(idx + shapeOffset) % 8] % 4;
                    int pitch = leadRoot + chord.rel[(size_t)toneIdx];
                    while (pitch > 84) pitch -= 12;
                    while (pitch < 60) pitch += 12;
                    if (ev.accent == 0 && prevPitch > 0 && std::abs(pitch - prevPitch) > 5)
                    {
                        pitch = nearestScaleMidi(scale, prevPitch + (pitch > prevPitch ? 2 : -2));
                        while (pitch > 84) pitch -= 12;
                        while (pitch < 60) pitch += 12;
                    }
                    if (!ev.accent && prevPitch == pitch && idx > 0)
                    {
                        pitch = nearestScaleMidi(scale, pitch + 2);
                        while (pitch > 84) pitch -= 12;
                        while (pitch < 60) pitch += 12;
                    }
                    double beat = bar * 4.0 + ev.beat;
                    if (styleId == 0 || styleId == 2 || styleId == 5)
                    {
                        const double frac = std::fmod(ev.beat, 1.0);
                        if (frac > 0.35 && frac < 0.65) beat += p.swingBeats;
                    }
                    const double human = (styleId == 3 || styleId == 4) ? 0.011 : 0.007;
                    beat += (rng.nextDouble() * 2.0 - 1.0) * human;
                    if (beat < 0.0) beat = 0.0;
                    const double dur = ev.dur * (styleId == 3 ? 1.05 : 0.94);
                    const double vel = (ev.accent ? 0.86 : 0.62) + rng.nextDouble() * 0.12;
                    p.lead.push_back({ beat, dur, pitch, vel, ev.accent != 0 });
                    prevPitch = pitch;
                }
            }
            return p;
        }

        double scorePlan(const CandidatePlan& p, int styleId, int bars, const ScaleInfo& scale)
        {
            const double targetDens[6] = { 4.2, 5.5, 4.8, 5.1, 2.3, 1.0 };
            const double perBar = p.lead.empty() ? 0.0 : (double)p.lead.size() / (double)juce::jmax(1, bars);
            const double target = targetDens[juce::jlimit(0, 5, styleId)];
            double score = juce::jlimit(0.0, 25.0, 25.0 - 4.5 * std::abs(perBar - target) / std::max(0.5, target));

            int accentCount = 0, accentChordHits = 0, scaleHits = 0, stepwise = 0, intervals = 0;
            int minPitch = 999, maxPitch = -999, prevPitch = -1;
            const int mask = scaleMask(scale);
            for (const auto& e : p.lead)
            {
                const int bar = juce::jlimit(0, bars - 1, (int)(e.beat / 4.0));
                const auto& chord = p.chords[(size_t)bar];
                const int pc = ((e.midi % 12) + 12) % 12;
                if (mask & (1 << pc)) ++scaleHits;
                bool chordTone = false;
                for (int k = 0; k < 4; ++k)
                    if (pc == (((chord.rootMidi + chord.rel[(size_t)k]) % 12) + 12) % 12) { chordTone = true; break; }
                if (e.accent) { ++accentCount; if (chordTone) ++accentChordHits; }
                if (prevPitch > 0) { ++intervals; if (std::abs(e.midi - prevPitch) <= 5) ++stepwise; }
                prevPitch = e.midi;
                minPitch = juce::jmin(minPitch, e.midi);
                maxPitch = juce::jmax(maxPitch, e.midi);
            }
            const int n = juce::jmax(1, (int)p.lead.size());
            score += 25.0 * (double)accentChordHits / (double)juce::jmax(1, accentCount);
            score += 10.0 * (double)scaleHits / (double)n;
            const int range = p.lead.empty() ? 0 : maxPitch - minPitch;
            score += juce::jlimit(0.0, 15.0, 15.0 - juce::jmax(0, range - 16) * 1.1);
            const double avgPitch = p.lead.empty() ? 69.0 : [&] { double s = 0; for (const auto& e : p.lead) s += e.midi; return s / p.lead.size(); }();
            score += avgPitch >= 62.0 && avgPitch <= 79.0 ? 10.0 : 4.0;
            score += 15.0 * (double)stepwise / (double)juce::jmax(1, intervals);
            // 节奏/时值多样性 + 重复音惩罚
            int varied = 0; int repeats = 0;
            for (size_t i = 1; i < p.lead.size(); ++i)
            {
                if (std::abs(p.lead[i].durBeats - p.lead[i - 1].durBeats) > 0.08) ++varied;
                if (p.lead[i].midi == p.lead[i - 1].midi) ++repeats;
            }
            score += juce::jlimit(0.0, 10.0, 4.0 + (double)varied / (double)n * 9.0 - (double)repeats * 0.8);
            return juce::jlimit(0.0, 100.0, score);
        }

        // ---------------- 各分轨渲染 ----------------
        void renderDrums(StemBuf& out, int styleId, int bars, double beatSec, double swingBeats, int seed, std::vector<double>& kickTimes)
        {
            if (styleId == 3) return;
            juce::Random rng(seed + 4242);
            auto human = [&]() { return (rng.nextFloat() * 2.0f - 1.0f) * 0.0028; };
            auto kickAt = [&](double beat, float g, bool longTail, double tune = 1.0)
            {
                double t = beat * beatSec + human() * beatSec;
                if (t < 0.0) t = 0.0;
                addKick(out, t, g, longTail, tune);
                kickTimes.push_back(t);
            };
            auto snareAt = [&](double beat, float g, double tune = 1.0, bool clap = false)
            {
                double t = beat * beatSec + human() * beatSec;
                if (t < 0.0) t = 0.0;
                addSnare(out, t, g, tune, clap);
            };
            auto hatAt = [&](double beat, float g, double decay, double hp, bool open = false)
            {
                double t = beat * beatSec + human() * 0.6 * beatSec;
                if (t < 0.0) t = 0.0;
                addHat(out, t, g, open ? 24.0 : decay, hp, open ? 0.25 : 0.16);
            };
            for (int bar = 0; bar < bars; ++bar)
            {
                const int bIn8 = bars >= 8 ? bar % 8 : bar;
                const bool intro = bars >= 8 ? bIn8 < 2 : bar == 0;
                const bool bSection = bars >= 8 ? (bIn8 >= 4 && bIn8 < 6) : false;
                const bool finalBar = (bar == bars - 1);
                const double barT = bar * 4.0;

                if (styleId == 0) // lofi / boom-bap
                {
                    kickAt(barT, 0.86f, false);
                    kickAt(barT + 2.5 + swingBeats * 0.4, 0.78f, false);
                    if (!intro && bar % 2 == 1) kickAt(barT + 1.75, 0.40f, false);
                    snareAt(barT + 1.0, 0.48f, 1.0);
                    snareAt(barT + 3.0, 0.50f, 1.0, bSection);
                    if (!intro && rng.nextFloat() < 0.45f) snareAt(barT + 2.75, 0.13f, 1.05);
                    for (int s = 0; s < 8; ++s)
                    {
                        if (intro && s % 2 == 1) continue;
                        double bt = barT + s * 0.5 + ((s % 2 == 1) ? swingBeats : 0.0);
                        hatAt(bt, s % 2 == 0 ? 0.115f : 0.082f, 90.0, 0.94, s == 7 && !intro);
                    }
                }
                else if (styleId == 1) // synthwave
                {
                    for (int b = 0; b < 4; ++b) kickAt(barT + b, 0.90f, true, 1.0);
                    snareAt(barT + 1.0, 0.44f, 1.0);
                    snareAt(barT + 3.0, 0.46f, 1.0, bSection);
                    for (int s = 0; s < 8; ++s)
                        hatAt(barT + s * 0.5, s % 2 == 0 ? 0.110f : 0.080f, 88.0, 0.94, s == 7 && bSection);
                    if (bSection)
                        for (int s = 0; s < 4; ++s) hatAt(barT + s + 0.75, 0.032f, 110.0, 0.95);
                }
                else if (styleId == 2) // house
                {
                    for (int b = 0; b < 4; ++b) kickAt(barT + b, 0.92f, true, 1.0);
                    snareAt(barT + 1.0, 0.44f, 1.0, true);
                    snareAt(barT + 3.0, 0.46f, 1.0, true);
                    for (int s = 0; s < 16; ++s)
                    {
                        const bool off8 = (s % 4 == 2);
                        const double bt = barT + s * 0.25 + (off8 && s % 8 == 6 && swingBeats > 0 ? swingBeats : 0.0);
                        if (off8) hatAt(bt, intro ? 0.180f : 0.260f, 26.0, 0.95, true);
                        else hatAt(bt, 0.105f, 100.0, 0.94);
                    }
                }
                else if (styleId == 4) // cinematic
                {
                    kickAt(barT, 0.96f, true, 0.88);
                    kickAt(barT + 2.5, 0.72f, true, 0.90);
                    addTom(out, (barT + 1.5) * beatSec, 0.26f, 0.9);
                    addTom(out, (barT + 3.0) * beatSec, 0.32f, 0.82);
                    if (bSection || finalBar) snareAt(barT + 3.0, 0.28f, 0.86, true);
                    if (bar % 2 == 0) hatAt(barT + 0.0, 0.035f, 40.0, 0.9, true);
                }
                else // pop
                {
                    kickAt(barT, 0.84f, false);
                    kickAt(barT + 2.0, 0.80f, false);
                    if (!intro && bar % 2 == 1) kickAt(barT + 1.75, 0.42f, false);
                    snareAt(barT + 1.0, 0.46f, 1.0);
                    snareAt(barT + 3.0, 0.48f, 1.0, bSection);
                    for (int s = 0; s < 8; ++s)
                        hatAt(barT + s * 0.5, s % 2 == 0 ? 0.115f : 0.082f, 88.0, 0.94, s == 7 && bSection);
                    if (!intro) hatAt(barT + 3.75, 0.032f, 110.0, 0.95);
                }

                // 段落抬升：B 段末两拍短 riser；A' 首拍轻 crash
                if (bIn8 == 5)
                    addRiser(out, (barT + 2.0) * beatSec, 2.0 * beatSec, styleId == 4 ? 0.12f : 0.075f);
                if (bIn8 == 6 && bar > 0 && bar >= 6)
                    addHat(out, barT * beatSec, styleId == 4 ? 0.12f : 0.10f, 14.0, 0.88, -0.1);

                // 仅段落收尾/最后一小节做一次克制的鼓 fill，不再每 4 小节机械重复
                if (finalBar)
                {
                    for (int k = 0; k < 8; ++k)
                    {
                        const double bt = barT + 3.0 + k * 0.125;
                        if (styleId == 4) addTom(out, bt * beatSec, 0.14f + k * 0.025f, 0.85 + k * 0.015);
                        else snareAt(bt, 0.15f + k * 0.032f, 1.0);
                    }
                }
            }
            normalizeStem(out.buf, styleId == 4 ? -4.0f : -3.5f);
        }

        void renderBass(StemBuf& out, const CandidatePlan& plan, int styleId, double beatSec, int seed, const std::vector<double>& kickTimes)
        {
            juce::Random rng(seed + 7331);
            const int bars = (int)plan.chords.size();
            auto note = [&](double beat, double durBeats, int midi, float gain, int wave)
            {
                double t = beat * beatSec + (rng.nextDouble() * 2.0 - 1.0) * 0.0025 * beatSec;
                if (t < 0.0) t = 0.0;
                addBassTone(out, t, durBeats * beatSec, midiHz(midi), gain, wave, styleId);
            };
            for (int bar = 0; bar < bars; ++bar)
            {
                const auto& ch = plan.chords[(size_t)bar];
                const int root = ch.rootMidi - 12; // 36..47
                const double barT = bar * 4.0;
                if (styleId == 0)
                {
                    note(barT, 1.35, root, 0.82f, 0);
                    note(barT + 2.5, 0.85, root, 0.72f, 0);
                    if (bar % 2 == 1) note(barT + 3.45, 0.32, root + 7, 0.38f, 0);
                }
                else if (styleId == 1)
                {
                    for (int s = 0; s < 8; ++s)
                    {
                        const int midi = root + ((s % 2 == 1) ? 12 : 0);
                        note(barT + s * 0.5, 0.33, midi, (s % 2 == 0 ? 0.80f : 0.58f), 1);
                    }
                }
                else if (styleId == 2)
                {
                    for (int b = 0; b < 4; ++b) note(barT + b + 0.5, 0.36, root, 0.88f, 2);
                    note(barT + 2.75, 0.20, root, 0.34f, 2);
                    note(barT + 3.75, 0.20, root + 12, 0.30f, 2);
                }
                else if (styleId == 4)
                {
                    note(barT, 2.25, root, 0.86f, 0);
                    note(barT + 0.02, 2.25, root + 12, 0.24f, 1);
                    note(barT + 2.5, 1.25, root + 7, 0.55f, 0);
                }
                else if (styleId == 3)
                {
                    note(barT, 3.75, root, 0.55f, 0);
                }
                else // pop
                {
                    note(barT, 0.90, root, 0.82f, 1);
                    note(barT + 1.5, 0.40, root, 0.56f, 1);
                    note(barT + 2.5, 0.65, root, 0.76f, 1);
                    note(barT + 3.5, 0.38, root + 7, 0.50f, 1);
                }
            }
            const double duck = styleId == 2 ? 0.28 : styleId == 1 ? 0.20 : styleId == 5 ? 0.10 : styleId == 0 ? 0.05 : 0.0;
            applySidechain(out.buf, out.sr, kickTimes, duck, 0.10);
            normalizeStem(out.buf, styleId == 3 ? -12.0f : (styleId == 4 ? -7.5f : -8.5f));
        }

        void renderChords(StemBuf& out, const CandidatePlan& plan, int styleId, double beatSec, double barSec, int seed,
                          const std::vector<double>& kickTimes)
        {
            juce::Random rng(seed + 5501);
            const int bars = (int)plan.chords.size();
            auto key = [&](int midi, double beat, double durBeats, float gain, double pan, double bright)
            {
                double t = beat * beatSec + (rng.nextDouble() * 2.0 - 1.0) * 0.002 * beatSec;
                if (t < 0.0) t = 0.0;
                addKeys(out, t, durBeats * beatSec, midiHz(midi), gain, pan, bright, 2.2);
            };
            for (int bar = 0; bar < bars; ++bar)
            {
                const auto& ch = plan.chords[(size_t)bar];
                const double barT = bar * 4.0;
                const int bIn8 = bars >= 8 ? bar % 8 : bar;
                const bool intro = bars >= 8 ? bIn8 < 2 : bar == 0;
                const bool bSection = bars >= 8 ? (bIn8 >= 4 && bIn8 < 6) : false;
                if (styleId == 0) // lofi: 电钢切分和弦
                {
                    const double hits[2] = { 0.0, 2.5 };
                    const double durs[2] = { 1.7, 1.25 };
                    for (int h = 0; h < 2; ++h)
                        for (int k = 0; k < 4; ++k)
                        {
                            key(ch.voicing[(size_t)k] + 12, barT + hits[h] + k * 0.012, durs[h],
                                (h == 0 ? 0.145f : 0.125f) * (intro ? 0.82f : 1.0f),
                                -0.32 + k * 0.21, 0.52 + (h == 0 ? 0.08 : 0.0));
                        }
                    key(ch.voicing[2] + 24, barT, 1.5, 0.045f, 0.18, 0.55);
                }
                else if (styleId == 1) // synthwave: 持续超锯齿 + 八分琶音
                {
                    const double dur = barSec * 0.98;
                    for (int k = 0; k < 4; ++k)
                        addPad(out, barT * beatSec, dur, midiHz(ch.voicing[(size_t)k]), 0.085f, -0.35 + k * 0.23,
                               0.025, 0.18, 0.55, 9.0);
                    for (int s = 0; s < 4; ++s)
                    {
                        const int midi = ch.voicing[(size_t)(s % 4)] + 12;
                        key(midi, barT + s + 0.5, 0.32, bSection ? 0.075f : 0.055f, (s % 2 ? 0.25 : -0.25), 0.62);
                    }
                }
                else if (styleId == 2) // house: 反拍感和弦 stab
                {
                    const double hits[4] = { 0.5, 1.5, 2.5, 3.5 };
                    for (int h = 0; h < 4; ++h)
                        for (int k = 0; k < 4; ++k)
                            key(ch.voicing[(size_t)k], barT + hits[h] + k * 0.006, 0.34, 0.135f, -0.28 + k * 0.19, 0.80);
                    if (bSection || bar % 2 == 1)
                        key(ch.voicing[2] + 12, barT + 2.75, 0.22, 0.07f, -0.18, 0.7);
                }
                else if (styleId == 4) // cinematic: 长弦乐 + 高八度微光
                {
                    const double dur = barSec * 1.02;
                    for (int k = 0; k < 4; ++k)
                        addPad(out, barT * beatSec, dur, midiHz(ch.voicing[(size_t)k]), 0.14f, -0.42 + k * 0.27,
                               0.28, 0.48, 0.40, 11.0);
                    addPad(out, (barT + 0.0) * beatSec, dur, midiHz(ch.voicing[2] + 12), 0.055f, 0.28, 0.4, 0.55, 0.35, 8.0);
                }
                else if (styleId == 3) // ambient: 缓慢叠加
                {
                    const double dur = barSec * 1.08;
                    for (int k = 0; k < 4; ++k)
                        addPad(out, barT * beatSec, dur, midiHz(ch.voicing[(size_t)k] + 12), 0.11f, -0.45 + k * 0.3,
                               0.55, 0.85, 0.42, 12.0);
                }
                else // pop: 钢琴/键盘律动
                {
                    const double hits[3] = { 0.0, 2.0, 3.5 };
                    const double durs[3] = { 1.35, 0.82, 0.42 };
                    for (int h = 0; h < 3; ++h)
                        for (int k = 0; k < 4; ++k)
                            key(ch.voicing[(size_t)k], barT + hits[h] + k * 0.009, durs[h], 0.125f, -0.3 + k * 0.2, 0.70);
                    addPad(out, barT * beatSec, barSec * 0.98, midiHz(ch.voicing[0]), 0.045f, 0.0, 0.12, 0.3, 0.35, 6.0);
                }
            }
            applyHighShelf(out.buf, out.sr, 1800.0, styleId == 3 ? 4.5 : styleId == 4 ? 3.5 : 3.0);
            const float reverbWet = styleId == 0 ? 0.14f : styleId == 1 ? 0.17f : styleId == 2 ? 0.10f : styleId == 4 ? 0.27f : styleId == 3 ? 0.38f : 0.15f;
            applyReverb(out.buf, reverbWet, styleId == 3 ? 0.72f : 0.55f, styleId == 0 ? 0.55f : 0.42f);
            const double duck = styleId == 2 ? 0.42 : styleId == 1 ? 0.34 : styleId == 5 ? 0.18 : styleId == 0 ? 0.10 : styleId == 4 ? 0.11 : 0.0;
            applySidechain(out.buf, out.sr, kickTimes, duck, 0.11);
            normalizeStem(out.buf, styleId == 3 ? -7.0f : (styleId == 4 ? -4.0f : -2.0f));
        }

        void renderPad(StemBuf& out, const CandidatePlan& plan, int styleId, double beatSec, double barSec,
                       const std::vector<double>& kickTimes)
        {
            const int bars = (int)plan.chords.size();
            const double attack = styleId == 3 ? 0.7 : styleId == 4 ? 0.35 : styleId == 0 ? 0.18 : 0.12;
            const double release = styleId == 3 ? 1.1 : styleId == 4 ? 0.65 : 0.38;
            for (int bar = 0; bar < bars; ++bar)
            {
                const auto& ch = plan.chords[(size_t)bar];
                const double dur = barSec * (styleId == 3 ? 1.06 : 1.02);
                for (int k = 0; k < 4; ++k)
                    addPad(out, bar * barSec, dur, midiHz(ch.voicing[(size_t)k] + 12), styleId == 3 ? 0.105f : 0.07f,
                           -0.5 + k * 0.33, attack, release, styleId == 3 ? 0.45 : 0.46, 8.0);
            }
            applyHighShelf(out.buf, out.sr, styleId == 3 ? 1600.0 : 1800.0, styleId == 3 ? 4.5 : 3.0);
            applyReverb(out.buf, styleId == 3 ? 0.42f : 0.20f, styleId == 3 ? 0.78f : 0.62f, 0.55f);
            const double duck = styleId == 2 ? 0.30 : styleId == 1 ? 0.28 : styleId == 5 ? 0.14 : styleId == 0 ? 0.08 : styleId == 4 ? 0.08 : 0.0;
            applySidechain(out.buf, out.sr, kickTimes, duck, 0.12);
            normalizeStem(out.buf, styleId == 3 ? -7.5f : (styleId == 4 ? -9.0f : -9.0f));
        }

        void renderLead(StemBuf& out, const CandidatePlan& plan, int styleId, double beatSec, int bars, int seed)
        {
            for (const auto& e : plan.lead)
            {
                const double t = juce::jmax(0.0, e.beat * beatSec);
                const double dur = e.durBeats * beatSec;
                const double f = midiHz(e.midi);
                const float g = (float)e.vel * (styleId == 4 ? 0.21f : styleId == 3 ? 0.16f : 0.24f);
                if (styleId == 0) // lofi: 柔和电钢/钟琴
                {
                    addKeys(out, t, dur, f, g, 0.12, 0.55, 2.0);
                    addLeadTone(out, t, dur * 0.9, f * 2.0, g * 0.22f, 0, 0.012, 0.12, -0.20, 0.002, 0.6);
                }
                else if (styleId == 1) // synthwave: 宽锯齿主音
                {
                    addLeadTone(out, t, dur, f, g, 2, 0.04, 0.16, 0.14, 0.004, 0.28);
                    addLeadTone(out, t, dur, f * 1.004, g * 0.50f, 2, 0.045, 0.16, -0.16, 0.004, 0.28);
                    addLeadTone(out, t, dur, f * 0.5, g * 0.28f, 1, 0.04, 0.14, 0.0, 0.0, 0.25);
                }
                else if (styleId == 2) // house: 明亮管风琴/Pluck
                {
                    addKeys(out, t, dur, f, g * 0.95f, 0.10, 0.82, 1.5);
                    addLeadTone(out, t, dur, f, g * 0.45f, 3, 0.008, 0.10, -0.14, 0.002, 0.65);
                }
                else if (styleId == 4) // cinematic: 长弓弦乐
                {
                    addLeadTone(out, t, dur * 1.05, f, g, 1, 0.10, 0.35, 0.08, 0.0045, 0.22);
                    addLeadTone(out, t, dur * 1.05, f * 1.003, g * 0.5f, 2, 0.12, 0.38, -0.18, 0.0045, 0.22);
                    addLeadTone(out, t, dur, f * 0.5, g * 0.28f, 0, 0.16, 0.32, 0.0, 0.0, 0.20);
                }
                else if (styleId == 3) // ambient: 空灵长音
                {
                    addLeadTone(out, t, juce::jmax(1.8, dur * 1.35), f, g, 0, 0.16, 0.45, 0.10, 0.0025, 0.35);
                    addKeys(out, t, juce::jmax(1.5, dur), f * 2.0, g * 0.25f, -0.22, 0.35, 2.5);
                }
                else // pop: 干净 pluck/主音
                {
                    addLeadTone(out, t, dur, f, g, 1, 0.018, 0.13, 0.10, 0.002, 0.45);
                    addKeys(out, t, dur * 0.95, f, g * 0.65f, -0.12, 0.80, 1.8);
                }
            }
            applyHighShelf(out.buf, out.sr, 2000.0, styleId == 3 ? 3.0 : 2.5);
            const double delayBeats = styleId == 4 ? 1.5 : (styleId == 3 ? 2.0 : 0.75);
            addStereoDelay(out.buf, out.sr, delayBeats * beatSec, styleId == 3 ? 0.32 : 0.20);
            applyReverb(out.buf, styleId == 3 ? 0.34f : styleId == 4 ? 0.24f : 0.14f, 0.62f, 0.5f);
            normalizeStem(out.buf, styleId == 3 ? -9.0f : (styleId == 4 ? -4.5f : -2.5f));
        }

        struct RenderedStems
        {
            juce::AudioBuffer<float> drums, bass, chords, lead, pad;
        };

        RenderedStems renderPlan(const CandidatePlan& plan, int styleId, int bars, double beatSec, double barSec,
                                 int totalSamples, double sr, int seed)
        {
            StemBuf drums(2, totalSamples, sr), bass(2, totalSamples, sr), chords(2, totalSamples, sr),
                    lead(2, totalSamples, sr), pad(2, totalSamples, sr);
            std::vector<double> kickTimes;
            kickTimes.reserve((size_t)bars * 4);
            renderDrums(drums, styleId, bars, beatSec, plan.swingBeats, seed, kickTimes);
            renderBass(bass, plan, styleId, beatSec, seed, kickTimes);
            renderChords(chords, plan, styleId, beatSec, barSec, seed, kickTimes);
            renderPad(pad, plan, styleId, beatSec, barSec, kickTimes);
            renderLead(lead, plan, styleId, beatSec, bars, seed);
            // 结尾 0.6 秒母带淡出，避免尾部硬切
            const int fadeLen = juce::jmin(totalSamples, (int)(0.6 * sr));
            for (auto* b : { &drums.buf, &bass.buf, &chords.buf, &lead.buf, &pad.buf })
                for (int ch = 0; ch < b->getNumChannels(); ++ch)
                {
                    auto* d = b->getWritePointer(ch);
                    for (int i = 0; i < fadeLen; ++i)
                    {
                        const int idx = totalSamples - fadeLen + i;
                        d[idx] *= (float)(1.0 - (double)i / (double)fadeLen);
                    }
                }
            RenderedStems r;
            r.drums = std::move(drums.buf); r.bass = std::move(bass.buf); r.chords = std::move(chords.buf);
            r.lead = std::move(lead.buf); r.pad = std::move(pad.buf);
            return r;
        }

        double evaluateRendered(const RenderedStems& r, const ScaleInfo& scale, double sr, double beatSec, int bars)
        {
            const int n = r.chords.getNumSamples();
            if (n <= 0) return 0.0;
            juce::AudioBuffer<float> mix(2, n);
            mix.clear();
            const float gains[5] = { 0.85f, 0.80f, 0.70f, 0.62f, 0.55f };
            const juce::AudioBuffer<float>* srcs[5] = { &r.drums, &r.bass, &r.chords, &r.lead, &r.pad };
            for (int s = 0; s < 5; ++s)
                for (int ch = 0; ch < 2; ++ch)
                {
                    const auto* in = srcs[s]->getReadPointer(juce::jmin(ch, srcs[s]->getNumChannels() - 1));
                    auto* dst = mix.getWritePointer(ch);
                    for (int i = 0; i < n; ++i) dst[i] += in[i] * gains[s];
                }
            float peak = 0.0f, sumSq = 0.0f, midSq = 0.0f, sideSq = 0.0f;
            const auto* ml = mix.getReadPointer(0);
            const auto* mr = mix.getReadPointer(1);
            for (int i = 0; i < n; ++i)
            {
                const float l = ml[i], rr = mr[i];
                const float m = 0.5f * (l + rr), sd = 0.5f * (l - rr);
                peak = juce::jmax(peak, juce::jmax(std::abs(l), std::abs(rr)));
                sumSq += 0.5f * (l * l + rr * rr);
                midSq += m * m; sideSq += sd * sd;
            }
            const float rms = std::sqrt(sumSq / (float)juce::jmax(1, n));
            const float crest = 20.0f * std::log10(juce::jmax(1e-6f, peak) / juce::jmax(1e-6f, rms));
            const float side = std::sqrt(sideSq / juce::jmax(1e-9f, midSq));
            // 小节 RMS 波动（dB）
            const int barSamples = juce::jmax(1, (int)(beatSec * 4.0 * sr));
            float minBar = 1e9f, maxBar = -1e9f;
            for (int i = 0; i < n; i += barSamples)
            {
                const int len = juce::jmin(barSamples, n - i);
                if (len <= 0) break;
                const float br = mix.getRMSLevel(0, i, len);
                minBar = juce::jmin(minBar, br); maxBar = juce::jmax(maxBar, br);
            }
            const float spread = 20.0f * std::log10(juce::jmax(1e-5f, maxBar) / juce::jmax(1e-5f, minBar));
            // 调内 chroma 占比与 chroma 熵
            std::vector<float> tonal((size_t)n, 0.0f);
            for (int s = 1; s < 5; ++s)
            {
                const float g = s == 1 ? 0.25f : s == 2 ? 0.8f : s == 3 ? 0.7f : 0.45f;
                const auto* a = srcs[s]->getReadPointer(0);
                const auto* b = srcs[s]->getReadPointer(juce::jmin(1, srcs[s]->getNumChannels() - 1));
                for (int i = 0; i < n; ++i) tonal[(size_t)i] += g * 0.5f * (a[i] + b[i]);
            }
            const int win = 8192;
            const int frames = 6;
            const int mask = scaleMask(scale);
            double chroma[12] = { 0 }; double totalTone = 0.0, inKey = 0.0;
            for (int f = 0; f < frames; ++f)
            {
                const int start = (int)((double)f * (double)(n - win) / (double)juce::jmax(1, frames - 1));
                for (int m = 48; m <= 83; ++m)
                {
                    const double freq = 440.0 * std::pow(2.0, (m - 69) / 12.0);
                    const double w = 2.0 * juce::MathConstants<double>::pi * freq / sr;
                    const double coeff = 2.0 * std::cos(w);
                    double s1 = 0.0, s2 = 0.0;
                    for (int i = 0; i < win; ++i)
                    {
                        const double hann = 0.5 - 0.5 * std::cos(2.0 * juce::MathConstants<double>::pi * i / (win - 1));
                        const double s = tonal[(size_t)(start + i)] * hann + coeff * s1 - s2;
                        s2 = s1; s1 = s;
                    }
                    const double p = s1 * s1 + s2 * s2 - coeff * s1 * s2;
                    chroma[m % 12] += p; totalTone += p;
                    if (mask & (1 << (m % 12))) inKey += p;
                }
            }
            double entropy = 0.0;
            for (int p = 0; p < 12; ++p)
            {
                const double prob = chroma[p] / juce::jmax(1e-12, totalTone);
                if (prob > 1e-9) entropy -= prob * std::log(prob);
            }
            entropy /= std::log(12.0);
            const double keyFit = inKey / juce::jmax(1e-12, totalTone);
            const double score =
                35.0 * keyFit +
                15.0 * (1.0 - juce::jlimit(0.0, 1.0, entropy / 0.92)) +
                15.0 * juce::jlimit(0.0, 1.0, 1.0 - std::abs(crest - 13.0) / 8.0) +
                15.0 * juce::jlimit(0.0, 1.0, 1.0 - std::abs(side - 0.22) / 0.28) +
                15.0 * juce::jlimit(0.0, 1.0, 1.0 - std::abs(spread - 8.0) / 14.0);
            return juce::jlimit(0.0, 100.0, score * 1.05);
        }
    }

    ComposeResult composeLocalMusic(const ComposeRequest& reqIn, int sampleRate, std::function<void(float, const juce::String&)> progress)
    {
        ComposeResult res;
        ComposeRequest req = reqIn;
        if (req.bpm < 40 || req.bpm > 220) req.bpm = 100.0;
        req.bars = juce::jlimit(4, 64, req.bars);
        const int budgetMs = juce::jlimit(150, 12000, req.budgetMs <= 0 ? 1800 : req.budgetMs);
        const auto style = req.style.toLowerCase();
        const int styleId = style == "synthwave" ? 1 : style == "house" ? 2 : style == "ambient" ? 3 : style == "cinematic" ? 4 : style == "pop" ? 5 : 0;
        const double sr = sampleRate;
        const double beatSec = 60.0 / req.bpm;
        const double barSec = beatSec * 4.0;
        const double totalSec = req.bars * barSec + 2.0;
        const int totalSamples = (int)(totalSec * sr);
        const ScaleInfo scale = parseKey(req.key);
        const int seed = req.seed != 0 ? req.seed : ((int)(req.prompt.hashCode() & 0x7fffffff) + styleId * 131 + 17);

        if (progress) progress(0.04f, "正在构思调性、和声进行与乐句结构…");

        // 第一层：符号化生成 36 个候选，按和声/旋律/节奏规则评分排序
        const int poolSize = 36;
        std::vector<CandidatePlan> pool;
        pool.reserve((size_t)poolSize);
        for (int i = 0; i < poolSize; ++i)
        {
            auto p = buildCandidate(i, styleId, scale, req.bars, req.bpm, seed);
            p.symbolicScore = scorePlan(p, styleId, req.bars, scale);
            // 微小确定性扰动，避免同分候选全部落在同一格
            p.symbolicScore = juce::jlimit(0.0, 100.0, p.symbolicScore + ((i * 13) % 7 - 3) * 0.35);
            pool.push_back(std::move(p));
        }
        std::stable_sort(pool.begin(), pool.end(), [](const CandidatePlan& a, const CandidatePlan& b) { return a.symbolicScore > b.symbolicScore; });

        // 第二层：在时间预算内实际渲染候选并做音频级评分择优（最多 6 个候选，硬上限 12 秒）
        const int renderCap = juce::jlimit(1, 6, (budgetMs + 350) / 650);
        const double startMs = juce::Time::getMillisecondCounterHiRes();
        double bestScore = -1.0;
        int selected = 0, rendered = 0;
        CandidatePlan bestPlan;
        RenderedStems bestStems;
        double avgRenderMs = 0.0;
        if (progress) progress(0.12f, "正在生成并评估候选编曲…");
        for (int r = 0; r < renderCap && r < (int)pool.size(); ++r)
        {
            const double elapsedBefore = juce::Time::getMillisecondCounterHiRes() - startMs;
            if (r > 0 && elapsedBefore + avgRenderMs * 0.92 > (double)budgetMs) break;
            if (elapsedBefore > 10500.0) break;
            if (progress) progress(0.14f + 0.76f * (float)r / (float)juce::jmax(1, renderCap), "正在渲染候选 " + juce::String(r + 1) + "/" + juce::String(renderCap) + "…");
            RenderedStems stems = renderPlan(pool[(size_t)r], styleId, req.bars, beatSec, barSec, totalSamples, sr, seed + r * 101);
            const double audioScore = evaluateRendered(stems, scale, sr, beatSec, req.bars);
            const double totalScore = 0.55 * pool[(size_t)r].symbolicScore + 0.45 * audioScore;
            ++rendered;
            const double elapsedAfter = juce::Time::getMillisecondCounterHiRes() - startMs;
            avgRenderMs = elapsedAfter / (double)rendered;
            if (totalScore > bestScore)
            {
                bestScore = totalScore;
                selected = r + 1;
                bestPlan = pool[(size_t)r];
                bestPlan.audioScore = audioScore;
                bestPlan.totalScore = totalScore;
                bestStems = std::move(stems);
            }
        }
        if (progress) progress(0.96f, "正在完成混音收尾与母带归一化…");

        res.ok = true;
        res.sampleRate = sampleRate;
        res.bpm = req.bpm;
        res.bars = req.bars;
        res.style = style;
        res.key = req.key;
        res.selectedCandidate = selected;
        res.qualityScore = juce::jmax(0.0, bestScore);
        res.candidatesEvaluated = poolSize;
        res.candidatesRendered = rendered;
        auto promptShort = req.prompt.trim();
        if (promptShort.length() > 18) promptShort = promptShort.substring(0, 18);
        res.title = promptShort.isNotEmpty() ? promptShort : "本地灵感";
        if (rendered > 0)
        {
            res.stems.push_back({ "drums", "鼓组", std::move(bestStems.drums) });
            res.stems.push_back({ "bass", "贝斯", std::move(bestStems.bass) });
            res.stems.push_back({ "chords", "和声", std::move(bestStems.chords) });
            res.stems.push_back({ "lead", "主旋律", std::move(bestStems.lead) });
            res.stems.push_back({ "pad", "铺底", std::move(bestStems.pad) });
            res.message = "已生成 5 条分轨（C++ 原生合成 · 候选 " + juce::String(rendered) + "/" + juce::String(poolSize) + " · 评分 " + juce::String(bestScore, 1) + "）";
        }
        else
        {
            res.ok = false;
            res.message = "生成失败：没有可用候选";
        }
        if (progress) progress(1.0f, "生成完成");
        return res;
    }
}