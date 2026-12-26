#include "AudioAnalysis.h"
#include "Neural.h"
#include "DjRemix.h"
#include <cmath>

namespace sl
{
    namespace
    {
        constexpr int kAnalysisSr = 44100;

        bool loadFileStereo(const juce::File& file, juce::AudioBuffer<float>& out, int& outSr)
        {
            juce::AudioFormatManager fm;
            fm.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(file));
            if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0)
                return false;
            const int len = (int)juce::jmin<juce::int64>(reader->lengthInSamples, (juce::int64)kAnalysisSr * 600);
            if (len <= 0) return false;
            juce::AudioBuffer<float> raw((int)juce::jmax(1, (int)reader->numChannels), len);
            reader->read(&raw, 0, len, 0, true, true);
            if ((int)reader->sampleRate != kAnalysisSr)
                out = NeuralProcessor::resampleBuffer(raw, (int)reader->sampleRate, kAnalysisSr, 2);
            else
            {
                out.setSize(2, len, false, true, false);
                out.clear();
                const int chs = juce::jmin(2, raw.getNumChannels());
                for (int ch = 0; ch < chs; ++ch)
                    out.copyFrom(ch, 0, raw, ch, 0, len);
                if (chs == 1) out.copyFrom(1, 0, raw, 0, 0, len);
            }
            outSr = kAnalysisSr;
            return out.getNumSamples() > 0;
        }

        float rmsDbOf(const juce::AudioBuffer<float>& buf)
        {
            if (buf.getNumSamples() <= 0 || buf.getNumChannels() <= 0) return -120.0f;
            double sum = 0.0;
            for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            {
                const float* p = buf.getReadPointer(ch);
                for (int i = 0; i < buf.getNumSamples(); ++i) sum += (double)p[i] * p[i];
            }
            const double rms = std::sqrt(sum / juce::jmax(1, buf.getNumSamples() * buf.getNumChannels()));
            return (float)gainToDb(rms);
        }

        float peakDbOf(const juce::AudioBuffer<float>& buf)
        {
            if (buf.getNumSamples() <= 0) return -120.0f;
            float peak = 0.0f;
            for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                peak = juce::jmax(peak, buf.getMagnitude(ch, 0, buf.getNumSamples()));
            return (float)gainToDb(peak);
        }
    }

    bool loadAndMixTrackAudio(const std::vector<TrackClipRef>& clips, double projectBpm,
                              juce::AudioBuffer<float>& out, int& outSampleRate,
                              double maxSeconds)
    {
        outSampleRate = kAnalysisSr;
        const double secPerBeat = 60.0 / juce::jmax(20.0, projectBpm);
        double maxEndBeat = 0.0;
        bool any = false;
        for (const auto& c : clips)
        {
            if (!c.file.existsAsFile()) continue;
            any = true;
            double segSec = c.durationSec;
            if (segSec <= 0.0)
            {
                juce::AudioFormatManager fm;
                fm.registerBasicFormats();
                if (auto reader = std::unique_ptr<juce::AudioFormatReader>(fm.createReaderFor(c.file)))
                    if (reader->sampleRate > 0.0)
                        segSec = (double)reader->lengthInSamples / reader->sampleRate;
            }
            maxEndBeat = juce::jmax(maxEndBeat, c.startBeat + juce::jmax(0.25, segSec / secPerBeat));
        }
        if (!any) return false;
        const int cap = (int)std::llround(juce::jmax(1.0, maxSeconds) * kAnalysisSr);
        const int totalSamples = juce::jmax(1, juce::jmin(cap, (int)std::ceil(maxEndBeat * secPerBeat * kAnalysisSr)));
        out.setSize(2, totalSamples, false, true, false);
        out.clear();
        bool wrote = false;
        for (const auto& c : clips)
        {
            if (!c.file.existsAsFile()) continue;
            juce::AudioBuffer<float> src;
            int srcSr = 0;
            if (!loadFileStereo(c.file, src, srcSr)) continue;
            const int offset = juce::jlimit(0, juce::jmax(0, src.getNumSamples() - 1),
                                            (int)std::llround(juce::jmax(0.0, c.offsetSec) * kAnalysisSr));
            int len = src.getNumSamples() - offset;
            if (c.durationSec > 0.0)
                len = juce::jmin(len, (int)std::llround(c.durationSec * kAnalysisSr));
            len = juce::jmin(len, src.getNumSamples() - offset);
            if (len <= 0) continue;
            const int dst = (int)std::llround(juce::jmax(0.0, c.startBeat) * secPerBeat * kAnalysisSr);
            if (dst >= totalSamples) continue;
            len = juce::jmin(len, totalSamples - dst);
            const float g = (float)juce::jmax(0.0, c.gain);
            const int fadeInN = juce::jlimit(0, len, (int)std::llround(juce::jmax(0.0, c.fadeInSec) * kAnalysisSr));
            const int fadeOutN = juce::jlimit(0, len, (int)std::llround(juce::jmax(0.0, c.fadeOutSec) * kAnalysisSr));
            for (int ch = 0; ch < 2; ++ch)
            {
                const int sc = juce::jmin(ch, src.getNumChannels() - 1);
                const float* sp = src.getReadPointer(sc, offset);
                float* dp = out.getWritePointer(ch, dst);
                for (int i = 0; i < len; ++i)
                {
                    float gain = g;
                    if (fadeInN > 0 && i < fadeInN) gain *= (float)i / (float)fadeInN;
                    if (fadeOutN > 0 && i >= len - fadeOutN) gain *= (float)(len - 1 - i) / (float)fadeOutN;
                    dp[i] += sp[i] * gain;
                }
            }
            wrote = true;
        }
        return wrote;
    }

    TrackAudioAnalysis analyzeTrackAudio(const std::vector<TrackClipRef>& clips, double projectBpm, bool estimateBpm)
    {
        TrackAudioAnalysis res;
        juce::AudioBuffer<float> stereo;
        int sr = kAnalysisSr;
        if (!loadAndMixTrackAudio(clips, projectBpm, stereo, sr))
        {
            res.error = "无法读取音频片段";
            return res;
        }
        const int n = stereo.getNumSamples();
        if (n < (int)(0.5 * sr))
        {
            res.error = "音频过短";
            return res;
        }
        res.durationSec = (double)n / (double)sr;
        res.rmsDb = rmsDbOf(stereo);
        res.peakDb = peakDbOf(stereo);
        res.energy = juce::jlimit(0.0f, 1.0f, (res.rmsDb + 36.0f) / 30.0f);

        // 频段特征：抽样 ~180 帧做 FFT，统计质心亮度与本底中频能量占比（用于人声活跃估算）。
        const auto mono = NeuralProcessor::toMono(stereo);
        const int fftSize = 1024;
        const int half = fftSize / 2;
        juce::dsp::FFT fft(10);
        std::vector<float> fftData((size_t)fftSize * 2, 0.0f);
        std::vector<float> win((size_t)fftSize);
        for (int i = 0; i < fftSize; ++i)
            win[(size_t)i] = 0.5f - 0.5f * (float)std::cos(2.0 * juce::MathConstants<double>::pi * i / (fftSize - 1));
        const int hop = juce::jmax(fftSize, n / 180);
        const float* mp = mono.getReadPointer(0);
        double centroidSum = 0.0, midPower = 0.0, totalPower = 0.0;
        int frames = 0;
        for (int s = 0; s + fftSize <= n; s += hop)
        {
            std::fill(fftData.begin(), fftData.end(), 0.0f);
            for (int i = 0; i < fftSize; ++i) fftData[(size_t)i] = mp[s + i] * win[(size_t)i];
            fft.performFrequencyOnlyForwardTransform(fftData.data());
            double framePower = 0.0, frameCentroid = 0.0, frameMid = 0.0;
            for (int b = 2; b <= 240; ++b)
            {
                const float mag = fftData[(size_t)b];
                const double p = (double)mag * (double)mag;
                const double freq = (double)b * (double)sr / (double)fftSize;
                framePower += p;
                frameCentroid += p * freq;
                if (freq >= 250.0 && freq <= 3500.0) frameMid += p;
            }
            if (framePower > 1.0e-8)
            {
                centroidSum += frameCentroid / framePower;
                midPower += frameMid;
                totalPower += framePower;
                ++frames;
            }
        }
        const double meanCentroid = frames > 0 ? centroidSum / (double)frames : 1500.0;
        res.brightness = (float)juce::jlimit(0.0, 1.0, (meanCentroid - 700.0) / 4000.0);
        const double midRatio = totalPower > 1.0e-12 ? midPower / totalPower : 0.0;
        // 说明：无 ASR/分轨时，中频带能量只能作为“可能含人声/中频乐器”的轻量代理，不能当语义判断。
        res.vocalActivity = (float)juce::jlimit(0.0, 1.0, midRatio * (0.45 + 0.55 * (double)res.energy));

        if (estimateBpm && res.durationSec >= 8.0)
        {
            const auto beat = analyzeRemixBeats(stereo, sr, juce::jmin(150.0, res.durationSec));
            if (beat.ok)
            {
                res.bpm = beat.bpm;
                res.bpmConfidence = beat.confidence;
            }
        }

        res.ok = true;
        const int mins = (int)(res.durationSec / 60.0);
        const int secs = (int)std::llround(res.durationSec - mins * 60.0);
        juce::String sum = "分析完成 · " + juce::String(mins) + ":" + juce::String(secs).paddedLeft('0', 2);
        if (res.bpm > 0.0) sum << " · " << juce::String(res.bpm, 1) << " BPM";
        sum << " · 能量 " << juce::String((int)std::llround(res.energy * 100.0f)) << "%"
            << " · 人声 " << juce::String((int)std::llround(res.vocalActivity * 100.0f)) << "%"
            << " · 亮度 " << juce::String((int)std::llround(res.brightness * 100.0f)) << "%";
        res.summary = sum;
        return res;
    }
}