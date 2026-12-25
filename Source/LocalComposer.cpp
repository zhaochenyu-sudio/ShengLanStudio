#include "LocalComposer.h"
#include <cmath>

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
            auto k = key.trim();
            auto low = k.toLowerCase();
            int root = 0;
            static const char* names[] = { "c", "c#", "d", "d#", "e", "f", "f#", "g", "g#", "a", "a#", "b" };
            for (int i = 0; i < 12; ++i)
            {
                juce::String n(names[i]);
                if (low.startsWith(n + " ") || low.startsWith(n + "#") || low == n)
                {
                    root = i;
                    if (low.startsWith("db")) root = 1;
                    if (low.startsWith("eb")) root = 3;
                    if (low.startsWith("gb")) root = 6;
                    if (low.startsWith("ab")) root = 8;
                    if (low.startsWith("bb")) root = 10;
                    break;
                }
            }
            if (low.startsWith("db")) root = 1;
            if (low.startsWith("eb")) root = 3;
            if (low.startsWith("gb")) root = 6;
            if (low.startsWith("ab")) root = 8;
            if (low.startsWith("bb")) root = 10;
            s.rootPc = root;
            s.minor = low.contains("min") || low.contains("小调") || low.contains("m ") || low.endsWith("m");
            if (low.contains("major") || low.contains("major") || low.contains("大调")) s.minor = false;
            s.label = k;
            return s;
        }

        const int majorScale[7] = { 0, 2, 4, 5, 7, 9, 11 };
        const int minorScale[7] = { 0, 2, 3, 5, 7, 8, 10 };

        int scaleSemitone(const ScaleInfo& s, int degree)
        {
            const int oct = (int)std::floor(degree / 7.0);
            int idx = degree % 7;
            if (idx < 0) { idx += 7; }
            const int* sc = s.minor ? minorScale : majorScale;
            return oct * 12 + sc[idx];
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

        float wave(int type, double phase)
        {
            const double p = phase - std::floor(phase);
            switch (type)
            {
                case 0: return (float)std::sin(2.0 * juce::MathConstants<double>::pi * p);
                case 1: return (float)(4.0 * std::abs(p - 0.5) - 1.0);
                case 2: return (float)(2.0 * p - 1.0);
                case 3: return (float)(p < 0.5 ? 1.0 : -1.0);
                default: return (float)std::sin(2.0 * juce::MathConstants<double>::pi * p);
            }
        }

        void addTone(StemBuf& out, double startSec, double durSec, double freq, float gain,
                     int waveType, double attack, double release, double pan,
                     int sampleOffset = 0)
        {
            const int start = (int)(startSec * out.sr) + sampleOffset;
            const int len = juce::jmax(1, (int)(durSec * out.sr));
            const double panL = std::cos((pan * 0.5 + 0.5) * juce::MathConstants<double>::halfPi);
            const double panR = std::sin((pan * 0.5 + 0.5) * juce::MathConstants<double>::halfPi);
            // wave() 内部已乘以 2π，这里 phase 以“周期”为单位推进（此前误乘 2π 导致所有音高被抬高 2π 倍）
            const double phaseInc = freq / out.sr;
            double phase = 0.0;
            float lp = 0.0f;
            const float cutoff = (float)juce::jmax(300.0, juce::jmin(14000.0, freq * 7.0));
            const float lpCoef = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * cutoff / (float)out.sr);
            for (int i = 0; i < len; ++i)
            {
                const double t = i / out.sr;
                double env = 1.0;
                if (attack > 0 && t < attack) env = t / attack;
                const double rem = durSec - t;
                if (release > 0 && rem < release) env *= juce::jmax(0.0, rem / release);
                env *= std::exp(-t * 0.35);
                const float raw = wave(waveType, phase);
                lp += lpCoef * (raw - lp);
                const float v = lp * (float)(env * gain);
                out.addSample(0, start + i, v * (float)panL);
                out.addSample(1, start + i, v * (float)panR);
                phase += phaseInc;
            }
        }

        void addKick(StemBuf& out, double startSec, float gain, bool longTail = false)
        {
            const int start = (int)(startSec * out.sr);
            const int len = (int)((longTail ? 0.55 : 0.34) * out.sr);
            double phase = 0.0;
            for (int i = 0; i < len; ++i)
            {
                const double t = i / out.sr;
                const double f = 46.0 + 115.0 * std::exp(-t * 32.0);
                phase += 2.0 * juce::MathConstants<double>::pi * f / out.sr;
                double env = std::exp(-t * (longTail ? 7.0 : 11.0));
                if (t < 0.003) env *= t / 0.003;
                const float body = (float)(std::sin(phase) * env);
                const float click = (float)(std::exp(-t * 190.0) * 0.12 * std::sin(2.0 * juce::MathConstants<double>::pi * 1750.0 * t));
                const float v = std::tanh((body + click) * 1.5f) * gain;
                out.addSample(0, start + i, v);
                out.addSample(1, start + i, v);
            }
        }

        void addNoiseHit(StemBuf& out, double startSec, float gain, double decay, double highpassCoef, int waveShape = 0, double startHz = 0.0)
        {
            const int start = (int)(startSec * out.sr);
            const int len = (int)(juce::jmin(0.6, 6.0 / juce::jmax(5.0, decay)) * out.sr);
            juce::Random rng((juce::int64)(start * 7919 + 13));
            float lp = 0.0f, prev = 0.0f;
            double phase = 0.0;
            for (int i = 0; i < len; ++i)
            {
                const double t = i / out.sr;
                const float n = rng.nextFloat() * 2.0f - 1.0f;
                // 一阶高通：n - 低通
                lp += (float)highpassCoef * (n - lp);
                float h = n - lp;
                if (waveShape == 1) // snare body
                {
                    phase += 2.0 * juce::MathConstants<double>::pi * (startHz * (1.0 + 0.5 * std::exp(-t * 35.0))) / out.sr;
                    h += (float)(std::sin(phase) * 0.6);
                }
                const float env = (float)std::exp(-t * decay);
                const float v = h * env * gain;
                out.addSample(0, start + i, v * 0.98f);
                out.addSample(1, start + i, v);
            }
        }

        float softClip(float x) { return std::tanh(x); }

        void normalizeStem(juce::AudioBuffer<float>& b, float peakDb)
        {
            float peak = 0.0f;
            for (int ch = 0; ch < b.getNumChannels(); ++ch)
                peak = juce::jmax(peak, b.getWritePointer(ch) ? b.getMagnitude(ch, 0, b.getNumSamples()) : 0.0f);
            if (peak < 1e-5f) return;
            const float target = (float)dbToGain(peakDb);
            const float g = target / peak;
            b.applyGain(g);
            for (int ch = 0; ch < b.getNumChannels(); ++ch)
            {
                auto* d = b.getWritePointer(ch);
                for (int i = 0; i < b.getNumSamples(); ++i) d[i] = softClip(d[i] * 1.02f);
            }
        }
    }

    ComposeResult composeLocalMusic(const ComposeRequest& reqIn, int sampleRate, std::function<void(float, const juce::String&)> progress)
    {
        ComposeResult res;
        ComposeRequest req = reqIn;
        if (req.bpm < 40 || req.bpm > 220) req.bpm = 100.0;
        req.bars = juce::jlimit(4, 64, req.bars);
        const auto style = req.style.toLowerCase();
        const int styleId = style == "synthwave" ? 1 : style == "house" ? 2 : style == "ambient" ? 3 : style == "cinematic" ? 4 : style == "pop" ? 5 : 0;
        const double sr = sampleRate;
        const double beatSec = 60.0 / req.bpm;
        const double barSec = beatSec * 4.0;
        const int totalBeats = req.bars * 4;
        const double totalSec = totalBeats * beatSec + 2.0;
        const int totalSamples = (int)(totalSec * sr);
        const ScaleInfo scale = parseKey(req.key);
        juce::Random rng(req.seed != 0 ? req.seed : (int)(req.prompt.hashCode() & 0x7fffffff) + styleId * 131);

        if (progress) progress(0.05f, "正在构思和声进行与律动…");

        // 和声进行（级数，以主音为基础）
        std::vector<int> degrees;
        if (styleId == 0)      degrees = { 0, 5, 3, 4 };       // lofi: ii-V-I-vi 感
        else if (styleId == 1) degrees = { 5, 3, 0, 4 };       // synthwave: vi-IV-I-V
        else if (styleId == 2) degrees = { 0, 5, 3, 4 };       // house
        else if (styleId == 3) degrees = { 0, 3, 0, 4 };       // ambient
        else if (styleId == 4) degrees = { 0, 5, 3, 4 };       // cinematic
        else                   degrees = { 5, 3, 0, 4 };       // pop

        int melodyDegree = 0;
        std::vector<int> melodyContour;
        for (int i = 0; i < 64; ++i)
        {
            const int step = rng.nextInt(5) - 2;
            melodyDegree = juce::jlimit(-2, 10, melodyDegree + step * (rng.nextBool() ? 1 : 1));
            if (rng.nextFloat() < 0.25f) melodyDegree = juce::jlimit(2, 9, melodyDegree);
            melodyContour.push_back(melodyDegree);
        }

        StemBuf drums(2, totalSamples, sr), bass(2, totalSamples, sr), chords(2, totalSamples, sr), lead(2, totalSamples, sr), pad(2, totalSamples, sr);
        const int chordRoot = 48 + scale.rootPc;

        // ---------- 鼓组 ----------
        if (progress) progress(0.25f, "正在合成鼓组律动…");
        if (styleId != 3)
        {
            for (int bar = 0; bar < req.bars; ++bar)
            {
                const double barT = bar * barSec;
                const bool fillBar = (bar % 4 == 3);
                for (int b = 0; b < 4; ++b)
                {
                    const double t = barT + b * beatSec;
                    // kick
                    if (styleId == 2) { addKick(drums, t, 0.9f, true); }
                    else if (styleId == 1)
                    {
                        if (b == 0 || b == 2 || (fillBar && b == 3)) addKick(drums, t, 0.9f, true);
                        if (b == 3 && (bar % 2 == 1)) addKick(drums, t + beatSec * 0.5, 0.65f);
                    }
                    else if (styleId == 4)
                    {
                        if (b == 0 || b == 2) addKick(drums, t, 0.95f, true);
                        if (fillBar && b == 3) addKick(drums, t + beatSec * 0.75, 0.6f);
                    }
                    else if (styleId == 5)
                    {
                        if (b == 0 || b == 2) addKick(drums, t, 0.85f);
                        if (b == 3 && bar % 2 == 1) addKick(drums, t + beatSec * 0.5, 0.55f);
                    }
                    else
                    {
                        if (b == 0 || b == 2 || (b == 3 && bar % 4 == 2)) addKick(drums, t, 0.82f);
                        if (b == 2 && rng.nextFloat() < 0.35f) addKick(drums, t + beatSec * 0.75, 0.48f);
                    }
                    // snare / clap
                    const double sw = styleId == 0 ? beatSec * 0.035 : 0.0;
                    if (b == 1 || b == 3)
                    {
                        addNoiseHit(drums, t + sw, styleId == 2 ? 0.42f : 0.5f, styleId == 0 ? 16.0 : 22.0, 0.72f, 1, 185.0);
                        if (styleId == 2 || styleId == 5) addNoiseHit(drums, t + sw, 0.22f, 28.0, 0.85f);
                    }
                    if (styleId == 0 && b == 2 && rng.nextFloat() < 0.3f) addNoiseHit(drums, t + sw, 0.18f, 28.0, 0.8f);
                    // hats
                    const double hatStep = beatSec * 0.25;
                    for (int s = 0; s < 4; ++s)
                    {
                        const double ht = t + s * hatStep + (styleId == 0 && s % 2 == 1 ? beatSec * 0.045 : 0.0);
                        const float hg = (s == 2 ? 0.22f : 0.12f) * (styleId == 2 ? 1.25f : 1.0f);
                        addNoiseHit(drums, ht, hg, (s == 3 && styleId == 2) ? 35.0 : 85.0, 0.94f);
                        if (styleId == 2 && s == 2) addNoiseHit(drums, ht, 0.11f, 22.0, 0.95f); // open hat
                    }
                }
                if (fillBar)
                {
                    for (int k = 0; k < 4; ++k)
                        addNoiseHit(drums, barT + 3 * beatSec + k * beatSec * 0.25, 0.2f + k * 0.05f, 45.0, 0.8f, 0, 160.0);
                }
            }
            normalizeStem(drums.buf, -1.8f);
        }

        // ---------- 贝斯 ----------
        if (progress) progress(0.45f, "正在合成贝斯与低音线…");
        if (styleId != 3)
        {
            for (int bar = 0; bar < req.bars; ++bar)
            {
                const int deg = degrees[bar % (int)degrees.size()];
                const int note = chordRoot - 12 + scaleSemitone(scale, deg);
                const double barT = bar * barSec;
                for (int b = 0; b < 4; ++b)
                {
                    const double t = barT + b * beatSec;
                    if (styleId == 2) // house: off-beat + rolling 16ths
                    {
                        for (int s = 0; s < 4; ++s)
                        {
                            const double nt = t + s * beatSec * 0.25;
                            const bool root = (s == 2);
                            const double f = midiHz(note + (root ? 0 : (s == 3 ? 12 : 0)));
                            addTone(bass, nt, beatSec * 0.24, f, root ? 0.5f : 0.32f, 2, 0.004, 0.04, 0.0);
                        }
                    }
                    else if (styleId == 1)
                    {
                        addTone(bass, t, beatSec * 0.92, midiHz(note), 0.5f, 2, 0.004, 0.08, 0.0);
                        if (b == 2) addTone(bass, t + beatSec * 0.5, beatSec * 0.4, midiHz(note + 12), 0.26f, 2, 0.004, 0.05, 0.0);
                    }
                    else if (styleId == 4)
                    {
                        addTone(bass, t, beatSec * 0.96, midiHz(note), 0.52f, 0, 0.01, 0.1, 0.0);
                        if (b == 0) addTone(bass, t, beatSec * 0.96, midiHz(note + 12), 0.16f, 1, 0.02, 0.1, 0.0);
                    }
                    else if (styleId == 5)
                    {
                        addTone(bass, t, beatSec * 0.48, midiHz(note), 0.42f, 1, 0.004, 0.06, 0.0);
                        addTone(bass, t + beatSec * 0.5, beatSec * 0.42, midiHz(note), 0.34f, 1, 0.004, 0.06, 0.0);
                    }
                    else // lofi
                    {
                        if (b == 0 || b == 2)
                        {
                            addTone(bass, t, beatSec * 0.95, midiHz(note), 0.5f, 0, 0.008, 0.12, 0.0);
                            addTone(bass, t, beatSec * 0.95, midiHz(note + 12), 0.14f, 1, 0.008, 0.12, 0.0);
                        }
                        else if (rng.nextFloat() < 0.55f)
                        {
                            addTone(bass, t + beatSec * 0.5, beatSec * 0.34, midiHz(note), 0.3f, 0, 0.008, 0.08, 0.0);
                        }
                    }
                }
            }
            // 给贝斯加一点低通柔和感
            for (int ch = 0; ch < 2; ++ch)
            {
                auto* d = bass.buf.getWritePointer(ch);
                float lp = 0.0f;
                const float coef = 1.0f - std::exp(-2.0f * juce::MathConstants<float>::pi * 650.0f / (float)sr);
                for (int i = 0; i < bass.buf.getNumSamples(); ++i) { lp += coef * (d[i] - lp); d[i] = lp; }
            }
            normalizeStem(bass.buf, -4.5f);
        }

        // ---------- 和弦 / 键盘 ----------
        if (progress) progress(0.62f, "正在合成和声与键盘织体…");
        for (int bar = 0; bar < req.bars; ++bar)
        {
            const int deg = degrees[bar % (int)degrees.size()];
            int triad[4];
            triad[0] = chordRoot + scaleSemitone(scale, deg);
            triad[1] = chordRoot + scaleSemitone(scale, deg + 2);
            triad[2] = chordRoot + scaleSemitone(scale, deg + 4);
            triad[3] = chordRoot + scaleSemitone(scale, deg + 7) + 12;
            const double barT = bar * barSec;

            if (styleId == 1 || styleId == 5) // synthwave/pop: stab + sustain
            {
                for (int b = 0; b < 4; ++b)
                {
                    if (styleId == 1 && b % 2 == 1) continue;
                    if (styleId == 5 && b == 1) continue;
                    const double dur = (styleId == 1 ? beatSec * 1.6 : beatSec * 0.85);
                    for (int n = 0; n < 4; ++n)
                    {
                        const double f = midiHz(triad[n]);
                        addTone(chords, barT + b * beatSec, dur, f, 0.13f, 2, 0.015, 0.18, -0.35 + n * 0.22);
                        addTone(chords, barT + b * beatSec, dur, f * 1.003, 0.08f, 1, 0.02, 0.18, 0.35 - n * 0.2);
                    }
                }
            }
            else if (styleId == 2) // house: 切分和弦
            {
                const double hits[3] = { 0.5, 1.75, 3.0 };
                for (double h : hits)
                {
                    for (int n = 0; n < 4; ++n)
                        addTone(chords, barT + h * beatSec, beatSec * 0.42, midiHz(triad[n]), 0.15f, 3, 0.002, 0.12, -0.3 + n * 0.2);
                }
            }
            else if (styleId == 4) // cinematic: 长音弦乐
            {
                for (int n = 0; n < 4; ++n)
                {
                    addTone(chords, barT, barSec * 0.98, midiHz(triad[n]), 0.13f, 2, 0.25, 0.5, -0.4 + n * 0.26);
                    addTone(chords, barT, barSec * 0.98, midiHz(triad[n] + 12), 0.05f, 1, 0.35, 0.5, 0.3 - n * 0.2);
                }
            }
            else if (styleId == 3) // ambient: 缓慢铺陈
            {
                for (int n = 0; n < 4; ++n)
                    addTone(chords, barT, barSec * 1.05, midiHz(triad[n] + 12), 0.1f, 0, 0.4, 0.6, -0.4 + n * 0.27);
            }
            else // lofi: 柔和电钢，切分
            {
                const double hits[2] = { 0.0, 2.5 };
                for (double h : hits)
                {
                    for (int n = 0; n < 4; ++n)
                    {
                        addTone(chords, barT + h * beatSec, beatSec * (h == 0 ? 1.6 : 1.1), midiHz(triad[n] + 12), 0.125f, 1, 0.012, 0.3, -0.32 + n * 0.21);
                        addTone(chords, barT + h * beatSec, beatSec * 0.9, midiHz(triad[n] + 12), 0.07f, 0, 0.01, 0.25, 0.25 - n * 0.15);
                    }
                }
            }
        }
        normalizeStem(chords.buf, -5.0f);

        // ---------- 铺底 Pad ----------
        if (progress) progress(0.76f, "正在合成铺底空间…");
        for (int bar = 0; bar < req.bars; bar += 2)
        {
            const int deg = degrees[bar % (int)degrees.size()];
            const int root = chordRoot + scaleSemitone(scale, deg) + 12;
            const double len = juce::jmin(totalSec - bar * barSec, barSec * 2.05);
            for (int n = 0; n < 3; ++n)
            {
                const double f = midiHz(root + (n == 0 ? 0 : n == 1 ? (scale.minor ? 3 : 4) : 7));
                addTone(pad, bar * barSec, len, f, 0.075f, 1, 0.6, 0.9, -0.6 + n * 0.3);
                addTone(pad, bar * barSec, len, f * 1.004, 0.05f, 0, 0.8, 0.9, 0.6 - n * 0.3);
            }
        }
        normalizeStem(pad.buf, -10.0f);

        // ---------- 主旋律 ----------
        if (progress) progress(0.88f, "正在生成主旋律与乐句…");
        if (styleId != 3)
        {
            const double stepSec = beatSec * 0.5;
            const int totalSteps = req.bars * 8;
            for (int bar = 0; bar < req.bars; ++bar)
            {
                const int degBase = degrees[bar % (int)degrees.size()];
                const bool restBar = (bar % 8 == 0) && styleId == 4;
                if (restBar) continue;
                for (int s = 0; s < 8; ++s)
                {
                    if (rng.nextFloat() < (styleId == 1 || styleId == 2 ? 0.3f : 0.42f)) continue;
                    int contourIdx = (bar * 8 + s) % (int)melodyContour.size();
                    int mdeg = melodyContour[contourIdx];
                    // anchor to chord root often for musicality
                    if (s % 4 == 0) mdeg = degBase + 7 + (rng.nextBool() ? 0 : 2);
                    const int midi = chordRoot + 12 + scaleSemitone(scale, mdeg);
                    const double t = bar * barSec + s * stepSec;
                    const double dur = stepSec * (rng.nextFloat() < 0.3f ? 1.8 : 0.9);
                    const int wav = styleId == 1 ? 2 : styleId == 2 ? 3 : styleId == 0 ? 1 : styleId == 4 ? 0 : 2;
                    const float g = styleId == 4 ? 0.17f : 0.15f;
                    addTone(lead, t, dur, midiHz(midi), g, wav, 0.012, 0.12, 0.12);
                    if (styleId == 0)
                        addTone(lead, t, dur, midiHz(midi), g * 0.5f, 0, 0.02, 0.2, -0.25);
                }
            }
            normalizeStem(lead.buf, -5.5f);
        }

        if (progress) progress(0.97f, "正在收尾与归一化…");

        res.ok = true;
        res.sampleRate = sampleRate;
        res.bpm = req.bpm;
        res.bars = req.bars;
        res.style = style;
        res.key = req.key;
        auto promptShort = req.prompt.trim();
        if (promptShort.length() > 18) promptShort = promptShort.substring(0, 18);
        res.title = promptShort.isNotEmpty() ? promptShort : "本地灵感";
        res.stems.push_back({ "drums", "鼓组", std::move(drums.buf) });
        res.stems.push_back({ "bass", "贝斯", std::move(bass.buf) });
        res.stems.push_back({ "chords", "和声", std::move(chords.buf) });
        res.stems.push_back({ "lead", "主旋律", std::move(lead.buf) });
        res.stems.push_back({ "pad", "铺底", std::move(pad.buf) });
        res.message = "已生成 5 条分轨（C++ 原生合成）";
        if (progress) progress(1.0f, "生成完成");
        return res;
    }
}