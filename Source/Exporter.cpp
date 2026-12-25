#include "Exporter.h"

namespace sl
{
    bool Exporter::writeAudioFile(const juce::File& file, const juce::AudioBuffer<float>& buffer, int sampleRate,
                                  bool flac, int bits, juce::String* error)
    {
        if (buffer.getNumSamples() <= 0 || buffer.getNumChannels() <= 0)
        {
            if (error) *error = "没有可导出的音频";
            return false;
        }
        file.getParentDirectory().createDirectory();
        std::unique_ptr<juce::OutputStream> os = std::make_unique<juce::FileOutputStream>(file);
        if (!static_cast<juce::FileOutputStream*>(os.get())->openedOk())
        {
            if (error) *error = "无法写入文件：" + file.getFullPathName();
            return false;
        }
        juce::WavAudioFormat wav;
        juce::FlacAudioFormat flacFmt;
        juce::AudioFormat* format = flac ? static_cast<juce::AudioFormat*>(&flacFmt) : static_cast<juce::AudioFormat*>(&wav);
        std::unique_ptr<juce::AudioFormatWriter> writer(format->createWriterFor(os.get(), (double)sampleRate,
                                                                                 (unsigned int)buffer.getNumChannels(),
                                                                                 bits, {}, 0));
        if (writer == nullptr)
        {
            if (error) *error = "无法创建音频编码器";
            return false;
        }
        os.release(); // writer 持有 stream
        writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
        writer->flush();
        writer.reset();
        return true;
    }

    double Exporter::projectEndBeats(const Project& project)
    {
        double end = 0.0;
        for (auto& t : project.tracks)
            for (auto& c : t.clips)
                end = juce::jmax(end, c.startBeats + juce::jmax(0.0, c.lengthBeats));
        return end > 0.0 ? end : 16.0;
    }

    bool Exporter::writeMidiFile(const juce::File& file, const Project& project, juce::String* error)
    {
        juce::MidiFile mf;
        mf.setTicksPerQuarterNote(960);
        const int ticks = 960;
        const int tempo = (int)juce::jlimit(15.0, 1000000.0, 60000000.0 / juce::jmax(20.0, project.bpm));
        bool first = true;
        int trackNumber = 0;
        for (auto& t : project.tracks)
        {
            bool hasMidi = false;
            for (auto& c : t.clips) if (c.kind == "midi" && !c.notes.empty()) hasMidi = true;
            if (!hasMidi) continue;
            juce::MidiMessageSequence seq;
            if (first)
            {
                seq.addEvent(juce::MidiMessage::tempoMetaEvent(tempo), 0.0);
                first = false;
            }
            seq.addEvent(juce::MidiMessage::textMetaEvent(3, t.name), 0.0);
            const int ch = (trackNumber % 16) + 1;
            for (auto& c : t.clips)
            {
                if (c.kind != "midi") continue;
                for (auto& n : c.notes)
                {
                    const double onTick = juce::jmax(0.0, (c.startBeats + n.startBeats) * ticks);
                    const double lenTick = juce::jmax(5.0, n.durationBeats * ticks);
                    auto on = juce::MidiMessage::noteOn(ch, juce::jlimit(0, 127, n.pitch), (juce::uint8)juce::jlimit(1, 127, n.velocity));
                    auto off = juce::MidiMessage::noteOff(ch, juce::jlimit(0, 127, n.pitch));
                    seq.addEvent(on, onTick);
                    seq.addEvent(off, onTick + lenTick);
                }
            }
            seq.updateMatchedPairs();
            mf.addTrack(seq);
            ++trackNumber;
        }
        if (trackNumber == 0)
        {
            if (error) *error = "工程里没有可导出的 MIDI 音符";
            return false;
        }
        file.getParentDirectory().createDirectory();
        juce::FileOutputStream out(file);
        if (!out.openedOk())
        {
            if (error) *error = "无法写入 MIDI 文件：" + file.getFullPathName();
            return false;
        }
        if (!mf.writeTo(out))
        {
            if (error) *error = "写入 MIDI 文件失败";
            return false;
        }
        return true;
    }

    bool Exporter::exportStemsToDirectory(const juce::File& dir, Project& project, AudioEngine& engine,
                                          bool flac, juce::String& error,
                                          std::function<void(float, const juce::String&)> progress)
    {
        dir.createDirectory();
        const double endBeats = projectEndBeats(project);
        int exported = 0;
        for (int i = 0; i < (int)project.tracks.size(); ++i)
        {
            auto& t = project.tracks[(size_t)i];
            bool hasContent = false;
            for (auto& c : t.clips) if (c.kind == "audio" || !c.notes.empty()) hasContent = true;
            if (!hasContent) continue;
            if (progress) progress((float)i / (float)juce::jmax(1, (int)project.tracks.size()), "正在离线渲染分轨：" + t.name);
            juce::AudioBuffer<float> buf = engine.renderOffline(0.0, endBeats, false, i, false);
            if (buf.getNumSamples() <= 0) continue;
            auto safeName = juce::File::createLegalFileName(t.name.isEmpty() ? ("Track " + juce::String(i + 1)) : t.name);
            auto f = dir.getChildFile(safeName + (flac ? ".flac" : ".wav"));
            if (!writeAudioFile(f, buf, (int)engine.currentSampleRate(), flac, 24, &error))
                return false;
            ++exported;
        }
        if (progress) progress(1.0f, "分轨导出完成");
        if (exported == 0) { error = "没有可导出的分轨"; return false; }
        return true;
    }
}