#include "MidiControl.h"
#include "SessionMap.h"
#include <cmath>

namespace sl
{
    // Windows 驱动把 Launchpad 识别为 “LPX MIDI” / “LPProMK3 MIDI” 等，需同时兼容全称和缩写
    static bool isLaunchpadName(const juce::String& name)
    {
        const auto s = name.toLowerCase();
        return s.contains("launchpad") || s.contains("lppromk3") || s.contains("lp pro")
            || s.contains("lpx") || s.contains("lppmk") || s.contains("lppmini") || s.contains("novation lp");
    }

    // 与 Ableton Live 的控制面端口选择保持一致：
    // - Launchpad Pro MK3 使用 3 号端口：MIDIIN3/MIDIOUT3 (LPProMK3 MIDI) 才是 DAW 控制面；
    //   1/2 号口（LPProMK3 MIDI / MIDIOUT2）是独立音序器/MIDI 口，打开会重复触发或收不到 Live 模式消息。
    // - Launchpad X / Mini MK3 / MK2 / Pro MK1 / Classic 使用主端口（如 LPX MIDI），跳过 MIDIIN2/MIDIOUT2 辅助口。
    static bool isLaunchpadControlPort(const juce::String& name)
    {
        const auto s = name.toLowerCase();
        if (!isLaunchpadName(name)) return false;
        const bool isProMk3 = s.contains("lppromk3") || s.contains("pro mk3");
        if (isProMk3)
            return s.contains("midiin3") || s.contains("midiout3") || s.contains("midi in 3") || s.contains("midi out 3");
        if (s.contains("midiin2") || s.contains("midiin3") || s.contains("midiin4")) return false;
        if (s.contains("midiout2") || s.contains("midiout3") || s.contains("midiout4")) return false;
        if (s.contains("midi in 2") || s.contains("midi out 2")) return false;
        if (s.contains("din") || s.contains("thru")) return false;
        return true;
    }

    static bool colourIsOff(juce::Colour c)
    {
        return c.getAlpha() == 0 || c.getBrightness() <= 0.015f;
    }

    MidiControl::MidiControl(AudioEngine& e) : engine(e)
    {
        loadPrefs();
        refreshDevices();
    }

    MidiControl::~MidiControl()
    {
        closeAll();
    }

    juce::File MidiControl::prefsFile() const
    {
        if (const char* env = std::getenv("SHENGLAN_DATA"))
            return juce::File(juce::String::fromUTF8(env)).getChildFile("midi_launchpad_preset.txt");
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile("ShengLanStudio").getChildFile("midi_launchpad_preset.txt");
    }

    void MidiControl::loadPrefs()
    {
        const auto f = prefsFile();
        if (!f.existsAsFile()) return;
        const auto id = f.loadFileAsString().trim();
        const int idx = findLaunchpadPresetById(id);
        if (idx >= 0) selectedPresetIndex = idx;
    }

    void MidiControl::savePrefs() const
    {
        const auto f = prefsFile();
        f.getParentDirectory().createDirectory();
        const auto id = (selectedPresetIndex >= 0 && selectedPresetIndex < launchpadPresetCount())
            ? juce::String(launchpadPresets()[(size_t)selectedPresetIndex].id) : juce::String("auto");
        f.replaceWithText(id);
    }

    void MidiControl::setSelectedPresetIndex(int idx)
    {
        if (idx < 0 || idx >= launchpadPresetCount()) idx = -1;
        selectedPresetIndex = idx;
        savePrefs();
        for (auto& o : launchpadOutputs)
        {
            o.presetIndex = selectedPresetIndex >= 0 ? selectedPresetIndex : autoDetectLaunchpadPreset(o.name);
            if (o.presetIndex < 0) o.presetIndex = findLaunchpadPresetById("classic");
            o.lastLed.clear();
            configureLaunchpad(o, true);
        }
    }

    int MidiControl::resolvePresetIndex(const juce::String& deviceName) const
    {
        if (selectedPresetIndex >= 0 && selectedPresetIndex < launchpadPresetCount()) return selectedPresetIndex;
        int idx = autoDetectLaunchpadPreset(deviceName);
        if (idx < 0) idx = findLaunchpadPresetById("classic");
        return idx;
    }

    const LaunchpadPreset& MidiControl::presetFor(const LpOut& o) const
    {
        int idx = o.presetIndex;
        if (idx < 0 || idx >= launchpadPresetCount()) idx = resolvePresetIndex(o.name);
        return launchpadPresets()[(size_t)juce::jlimit(0, launchpadPresetCount() - 1, idx)];
    }

    void MidiControl::refreshDevices()
    {
        inputDevices.clear();
        outputDevices.clear();
        for (auto& d : juce::MidiInput::getAvailableDevices())
        {
            MidiDeviceSummary s;
            s.name = d.name;
            s.identifier = d.identifier;
            s.isLaunchpad = isLaunchpadName(d.name);
            s.opened = false;
            inputDevices.push_back(s);
        }
        for (auto& d : juce::MidiOutput::getAvailableDevices())
        {
            MidiDeviceSummary s;
            s.name = d.name;
            s.identifier = d.identifier;
            s.isLaunchpad = isLaunchpadName(d.name);
            s.opened = false;
            outputDevices.push_back(s);
        }
        for (auto& in : inputDevices)
            for (auto& op : openedInputs)
                if (op && (op->getIdentifier() == in.identifier || op->getName() == in.name)) in.opened = true;
        // 某些 Windows 驱动（例如 LPX MIDI）在已打开后不再出现在枚举结果中，这里把已打开的 Launchpad 输出补回列表，避免误以为没连接
        for (auto& lpo : launchpadOutputs)
        {
            if (!lpo.out) continue;
            bool found = false;
            for (auto& out : outputDevices)
                if (lpo.out->getIdentifier() == out.identifier || lpo.name == out.name) { out.opened = true; found = true; break; }
            if (!found)
            {
                MidiDeviceSummary s;
                s.name = lpo.name;
                s.identifier = lpo.out->getIdentifier();
                s.isLaunchpad = true;
                s.opened = true;
                outputDevices.push_back(s);
            }
        }
    }

    int MidiControl::openAllInputs()
    {
        for (auto& in : openedInputs) if (in) in->stop();
        openedInputs.clear();
        for (auto& d : juce::MidiInput::getAvailableDevices())
        {
            auto input = juce::MidiInput::openDevice(d.identifier, this);
            if (input != nullptr)
            {
                input->start();
                openedInputs.push_back(std::move(input));
            }
        }
        refreshDevices();
        return (int)openedInputs.size();
    }

    void MidiControl::closeAll()
    {
        for (auto& in : openedInputs) if (in) in->stop();
        openedInputs.clear();
        launchpadOutputs.clear();
    }

    int MidiControl::openLaunchpadOutputs()
    {
        launchpadOutputs.clear();
        for (auto& d : juce::MidiOutput::getAvailableDevices())
        {
            if (!isLaunchpadName(d.name) || !isLaunchpadControlPort(d.name)) continue;
            auto out = juce::MidiOutput::openDevice(d.identifier);
            if (out == nullptr) continue;
            LpOut lpo;
            lpo.out = std::move(out);
            lpo.name = d.name;
            lpo.presetIndex = resolvePresetIndex(d.name);
            launchpadOutputs.push_back(std::move(lpo));
        }
        sendProgrammerModeAll();
        refreshDevices();
        return (int)launchpadOutputs.size();
    }

    int MidiControl::getLaunchpadInputCount() const
    {
        int c = 0;
        for (auto& op : openedInputs)
            if (op && isLaunchpadName(op->getName()) && isLaunchpadControlPort(op->getName())) ++c;
        return c;
    }

    void MidiControl::sendSysex(LpOut& out, const juce::uint8* data, int size)
    {
        if (!out.out) return;
        out.out->sendMessageNow(juce::MidiMessage::createSysExMessage(data, size));
    }

    void MidiControl::clearAllLeds(LpOut& out)
    {
        if (!out.out) return;
        const auto& p = presetFor(out);
        out.lastLed.clear();
        for (int r = 0; r < 8; ++r)
        {
            for (int c = 0; c < 8; ++c) sendLedOff(out, launchpadGridNote(p, r, c));
            sendLedOff(out, launchpadSceneNote(p, r));
        }
        const bool topIsCc = (p.family == LaunchpadFamily::Classic || p.family == LaunchpadFamily::Mk2);
        for (int i = 0; i < 8; ++i)
        {
            int note = (p.family == LaunchpadFamily::Modern || p.family == LaunchpadFamily::Mk2 || p.family == LaunchpadFamily::ProMk1)
                ? (p.family == LaunchpadFamily::ProMk1 ? 104 + i : (p.family == LaunchpadFamily::Modern ? 91 + i : 104 + i)) : 104 + i;
            sendLedOff(out, note, topIsCc);
        }
        if (p.proMk3Extras)
        {
            for (int i = 1; i <= 8; ++i) sendLedOff(out, i);
            sendLedOff(out, 80); sendLedOff(out, 70); sendLedOff(out, 90);
            sendLedOff(out, 10); sendLedOff(out, 20); sendLedOff(out, 30);
            sendLedOff(out, 40); sendLedOff(out, 50); sendLedOff(out, 60);
        }
    }

    void MidiControl::configureLaunchpad(LpOut& out, bool clearAll)
    {
        if (!out.out) return;
        const auto& p = presetFor(out);
        switch (p.family)
        {
            case LaunchpadFamily::Modern:
            {
                if (p.proMk3Extras)
                {
                    // Pro MK3 布局切换：Programmer Mode = layout 0x12
                    const juce::uint8 sysex[] = { 0xF0, 0x00, 0x20, 0x29, 0x02, 0x0E, 0x00, 0x12, 0x00, 0x00, 0xF7 };
                    sendSysex(out, sysex, (int)sizeof(sysex));
                }
                else
                {
                    // Launchpad X / Mini MK3：进入 Programmer Mode
                    const juce::uint8 sysex[] = { 0xF0, 0x00, 0x20, 0x29, 0x02, (juce::uint8)p.sysexProductId, 0x0E, 0x01, 0xF7 };
                    sendSysex(out, sysex, (int)sizeof(sysex));
                }
                break;
            }
            case LaunchpadFamily::Mk2:
            {
                // MK2：切到 Session 布局（10 进制，11..88 网格 + 19..89 场景），顶排仍为 CC 104..111
                const juce::uint8 sysex[] = { 0xF0, 0x00, 0x20, 0x29, 0x02, 0x18, 0x22, 0x00, 0xF7 };
                sendSysex(out, sysex, (int)sizeof(sysex));
                break;
            }
            case LaunchpadFamily::ProMk1:
            {
                const juce::uint8 sysex[] = { 0xF0, 0x00, 0x20, 0x29, 0x02, 0x10, 0x0E, 0x00, 0xF7 };
                sendSysex(out, sysex, (int)sizeof(sysex));
                break;
            }
            case LaunchpadFamily::Classic:
            default:
            {
                // 经典款：切到 XY 布局（Controller 0 = 1）
                out.out->sendMessageNow(juce::MidiMessage::controllerEvent(1, 0, 1));
                break;
            }
        }
        if (clearAll) clearAllLeds(out);
    }

    void MidiControl::sendProgrammerModeAll()
    {
        for (auto& lpo : launchpadOutputs) configureLaunchpad(lpo, true);
    }

    int MidiControl::paletteForColour(juce::Colour c) const
    {
        const float r = c.getFloatRed(), g = c.getFloatGreen(), b = c.getFloatBlue();
        const float mx = juce::jmax(r, juce::jmax(g, b)), mn = juce::jmin(r, juce::jmin(g, b));
        if (mx < 0.08f) return 0;
        if (mx - mn < 0.12f) return 3; // white
        const float h = c.getHue() * 360.0f;
        if (h < 20.0f || h >= 345.0f) return 5;   // red
        if (h < 45.0f) return 9;                   // orange
        if (h < 75.0f) return 13;                  // yellow
        if (h < 165.0f) return 21;                 // green
        if (h < 200.0f) return 37;                 // cyan
        if (h < 260.0f) return 45;                 // blue
        if (h < 310.0f) return 49;                 // purple
        return 53;                                 // pink
    }

    int MidiControl::classicVelocityForColour(juce::Colour c, bool flash) const
    {
        if (colourIsOff(c)) return 0;
        const float h = c.getHue() * 360.0f;
        const float mx = juce::jmax(c.getFloatRed(), juce::jmax(c.getFloatGreen(), c.getFloatBlue()));
        int r = 0, g = 0;
        if (h < 20.0f || h >= 345.0f) { r = 3; }
        else if (h < 45.0f) { r = 3; g = 2; }
        else if (h < 75.0f) { r = 2; g = 3; }
        else if (h < 165.0f) { g = 3; }
        else if (h < 220.0f) { g = 3; r = 1; }
        else if (h < 280.0f) { r = 1; g = 2; }
        else { r = 3; g = 1; }
        if (mx < 0.55f) { r = juce::jmax(0, r - 1); g = juce::jmax(0, g - 1); }
        const int flags = flash ? 8 : 12;
        return juce::jlimit(0, 127, 16 * g + r + flags);
    }

    void MidiControl::sendLed(LpOut& out, int index, juce::Colour c, int mode, bool isCc)
    {
        if (!out.out) return;
        const auto& p = presetFor(out);
        const bool off = colourIsOff(c);
        const juce::uint32 rgb = off ? 0u : (((juce::uint32)c.getRed() << 16) | ((juce::uint32)c.getGreen() << 8) | (juce::uint32)c.getBlue());
        const juce::uint32 packed = (juce::uint32)(juce::jlimit(0, 2, mode) << 24) | rgb;
        const int cacheKey = isCc ? 2000 + index : index;
        auto it = out.lastLed.find(cacheKey);
        if (it != out.lastLed.end() && it->second == packed) return;
        out.lastLed[cacheKey] = packed;

        if (p.family == LaunchpadFamily::Modern || p.family == LaunchpadFamily::Mk2)
        {
            const juce::uint8 vel = off ? 0 : (juce::uint8)juce::jlimit(1, 127, paletteForColour(c));
            const int ch = 1 + juce::jlimit(0, 2, mode);
            if (isCc) out.out->sendMessageNow(juce::MidiMessage::controllerEvent(ch, index, vel));
            else out.out->sendMessageNow(juce::MidiMessage::noteOn(ch, index, vel));
        }
        else if (p.family == LaunchpadFamily::ProMk1)
        {
            if (isCc) return;
            const juce::uint8 sysex[] = { 0xF0, 0x00, 0x20, 0x29, 0x02, (juce::uint8)p.sysexProductId, 0x0B,
                                          (juce::uint8)juce::jlimit(0, 2, mode), (juce::uint8)index,
                                          (juce::uint8)c.getRed(), (juce::uint8)c.getGreen(), (juce::uint8)c.getBlue(), 0xF7 };
            sendSysex(out, sysex, (int)sizeof(sysex));
        }
        else
        {
            const juce::uint8 vel = off ? 0 : (juce::uint8)classicVelocityForColour(c, mode == 1);
            if (isCc) out.out->sendMessageNow(juce::MidiMessage::controllerEvent(1, index, vel));
            else out.out->sendMessageNow(juce::MidiMessage::noteOn(1, index, vel));
        }
    }

    void MidiControl::sendLedOff(LpOut& out, int index, bool isCc)
    {
        sendLed(out, index, juce::Colours::transparentBlack, 0, isCc);
    }

    void MidiControl::dispatchAction(const juce::String& action, int index, double value)
    {
        if (!onMappedAction) return;
        auto cb = onMappedAction;
        juce::MessageManager::callAsync([cb, action, index, value] { cb(action, index, value); });
    }

    // ============================== 控制器输入 ==============================
    void MidiControl::handleLaunchpadNote(const LaunchpadPreset& p, int note, int velocity)
    {
        if (note == 90) { shiftHeld = velocity > 0; return; }
        if (velocity == 0) return;

        const bool ledMode = !liveViewActive || forceLedByButton;
        const bool mixMode = liveViewActive && !forceLedByButton && mixerMode;

        // Pro MK3 底部 8 个 Track Control + 左侧功能键 + 上下导航
        if (p.proMk3Extras)
        {
            if (note >= 1 && note <= 8)
            {
                const int ti = lastSelectedTrack;
                switch (note)
                {
                    case 1: dispatchAction("armTrack", ti, 1.0); return;
                    case 2: dispatchAction("toggleMute", ti, 1.0); return;
                    case 3: dispatchAction("toggleSolo", ti, 1.0); return;
                    case 4: if (liveViewActive) { mixerMode = true; mixerParam = 0; } return;
                    case 5: if (liveViewActive) { mixerMode = true; mixerParam = 1; } return;
                    case 6: if (liveViewActive) { mixerMode = true; mixerParam = 2; } return;
                    case 7: if (liveViewActive) { mixerMode = true; mixerParam = 3; } return;
                    case 8: dispatchAction("stopTrackClip", ti, 1.0); return;
                    default: break;
                }
            }
            if (note == 10) { dispatchAction("record", 0, 1.0); return; }
            if (note == 20) { dispatchAction("playPause", 0, 1.0); return; }
            if (note == 40) { dispatchAction("toggleLoop", 0, 1.0); return; }
            if (note == 60) { dispatchAction("aiReset", 0, 1.0); return; }
            if (note == 80) { trackOffset = juce::jlimit(0, juce::jmax(0, lastTrackCount - 8), trackOffset - 8); return; }
            if (note == 70) { trackOffset = juce::jlimit(0, juce::jmax(0, lastTrackCount - 8), trackOffset + 8); return; }
            if (note >= 101 && note <= 108)
            {
                const int ti = trackOffset + (note - 101);
                if (ti >= 0 && ti < lastTrackCount) dispatchAction("selectTrack", ti, 1.0);
                return;
            }
            // Pro MK3 顶排：Shift=90, 左/右=91/92, Session=93, Note=94, Chord=95, Custom=96, Projects=97
            if (note == 91) { trackOffset = juce::jlimit(0, juce::jmax(0, lastTrackCount - 8), trackOffset - 1); return; }
            if (note == 92) { trackOffset = juce::jlimit(0, juce::jmax(0, lastTrackCount - 8), trackOffset + 1); return; }
            if (note == 93)
            {
                if (!liveViewActive) dispatchAction("showLiveView", 0, 0.0);
                else if (forceLedByButton) { forceLedByButton = false; mixerMode = false; }
                else { mixerMode = !mixerMode; if (mixerMode) mixerParam = 0; }
                return;
            }
            if (note == 94) { if (liveViewActive) { mixerMode = false; forceLedByButton = false; } return; }
            if (note == 96)
            {
                if (!liveViewActive || forceLedByButton) { liveViewActive = false; forceLedByButton = false; dispatchAction("showArrangementView", 0, 0.0); }
                else { ledPage = (ledPage + 1) % 3; }
                return;
            }
        }
        else
        {
            // 顶排 8 功能键（X / Mini MK3：91..98；MK2 / Pro MK1：104..111）
            int topIdx = -1;
            if (p.family == LaunchpadFamily::Modern && note >= 91 && note <= 98) topIdx = note - 91;
            else if ((p.family == LaunchpadFamily::Mk2 || p.family == LaunchpadFamily::ProMk1) && note >= 104 && note <= 111) topIdx = note - 104;
            if (topIdx >= 0)
            {
                switch (topIdx)
                {
                    case 0: // Up
                        if (p.family != LaunchpadFamily::Modern) dispatchAction("showLiveView", 0, 0.0);
                        break;
                    case 1: // Down
                        break;
                    case 2: // Left
                        trackOffset = juce::jlimit(0, juce::jmax(0, lastTrackCount - 8), trackOffset - 1);
                        break;
                    case 3: // Right
                        trackOffset = juce::jlimit(0, juce::jmax(0, lastTrackCount - 8), trackOffset + 1);
                        break;
                    case 4: // Session
                        if (!liveViewActive) dispatchAction("showLiveView", 0, 0.0);
                        else if (forceLedByButton) { forceLedByButton = false; mixerMode = false; }
                        else { mixerMode = !mixerMode; if (mixerMode) mixerParam = 0; }
                        break;
                    case 5: // Note
                        if (liveViewActive) { mixerMode = false; forceLedByButton = false; }
                        break;
                    case 6: // Custom / LED
                        if (!liveViewActive || forceLedByButton) { liveViewActive = false; forceLedByButton = false; dispatchAction("showArrangementView", 0, 0.0); }
                        else { ledPage = (ledPage + 1) % 3; }
                        break;
                    case 7: // Record
                        dispatchAction("record", 0, 1.0);
                        break;
                    default: break;
                }
                return;
            }
        }

        // 8x8 网格 / 右侧场景列
        int col = -1, rowTop = -1;
        if (!decodeLaunchpadGridNote(p, note, col, rowTop)) return;

        if (col < 0)
        {
            // 右侧场景 / 混音功能列，rowTop = 0 最上
            if (ledMode)
            {
                switch (rowTop)
                {
                    case 0: dispatchAction("stop", 0, 1.0); break;
                    case 1: dispatchAction("playPause", 0, 1.0); break;
                    case 2: dispatchAction("record", 0, 1.0); break;
                    case 3: dispatchAction("toggleLoop", 0, 1.0); break;
                    case 4: dispatchAction("toggleAiMode", 0, 1.0); break;
                    case 5: dispatchAction("aiDecide", 0, 1.0); break;
                    case 6: dispatchAction("aiReset", 0, 1.0); break;
                    case 7: dispatchAction("toggleView", 0, 1.0); break;
                    default: break;
                }
                return;
            }
            if (mixMode)
            {
                mixerParam = juce::jlimit(0, 7, rowTop);
                return;
            }
            // Session：触发整行场景
            if (!liveViewActive) dispatchAction("showLiveView", 0, 0.0);
            dispatchAction("sessionScene", rowTop, 0.0);
            return;
        }

        const int track = trackOffset + col;
        if (track < 0 || track >= lastTrackCount) return;

        if (ledMode)
        {
            // LED / 编曲模式：网格保持为可演奏的音频反馈打击垫，原始音符已送入引擎
            return;
        }
        if (mixMode)
        {
            const int r = 7 - rowTop; // 0 = 最下面一行
            dispatchAction("selectTrack", track, 1.0);
            switch (juce::jlimit(0, 7, mixerParam))
            {
                case 0: dispatchAction("setVolume", track, (double)r / 7.0); break;
                case 1: dispatchAction("setPan", track, (double)r / 7.0); break;
                case 2: dispatchAction("setSendA", track, (double)r / 7.0); break;
                case 3: dispatchAction("setSendB", track, (double)r / 7.0); break;
                case 4: dispatchAction("stopTrackClip", track, 1.0); break;
                case 5: dispatchAction("toggleMute", track, 1.0); break;
                case 6: dispatchAction("toggleSolo", track, 1.0); break;
                case 7: dispatchAction("armTrack", track, 1.0); break;
                default: break;
            }
            return;
        }

        // Session 现场模式：触发该轨第 rowTop 个片段槽；空槽停止该轨
        if (!liveViewActive) dispatchAction("showLiveView", 0, 0.0);
        dispatchAction("selectTrack", track, 1.0);
        dispatchAction("sessionPad", track, (double)(rowTop + 1));
    }

    void MidiControl::handleLaunchpadCc(const LaunchpadPreset& p, int cc, int value)
    {
        if (value == 0) return;
        // 经典款 / 兼容旧固件的顶排 CC 104..111
        if ((p.family == LaunchpadFamily::Classic || p.family == LaunchpadFamily::Mk2 || p.family == LaunchpadFamily::ProMk1)
            && cc >= 104 && cc <= 111)
        {
            const int idx = cc - 104;
            switch (idx)
            {
                case 0: break; // Up
                case 1: break; // Down
                case 2: trackOffset = juce::jlimit(0, juce::jmax(0, lastTrackCount - 8), trackOffset - 1); break;
                case 3: trackOffset = juce::jlimit(0, juce::jmax(0, lastTrackCount - 8), trackOffset + 1); break;
                case 4: // Session
                    if (!liveViewActive) dispatchAction("showLiveView", 0, 0.0);
                    else if (forceLedByButton) { forceLedByButton = false; mixerMode = false; }
                    else { mixerMode = !mixerMode; if (mixerMode) mixerParam = 0; }
                    break;
                case 5: // Mixer / Note
                    if (liveViewActive) mixerMode = !mixerMode;
                    break;
                case 6: // User / LED
                    if (!liveViewActive || forceLedByButton) { liveViewActive = false; forceLedByButton = false; dispatchAction("showArrangementView", 0, 0.0); }
                    else { ledPage = (ledPage + 1) % 3; }
                    break;
                case 7: dispatchAction("record", 0, 1.0); break;
                default: break;
            }
        }
    }

    void MidiControl::handleIncomingMidiMessage(juce::MidiInput* source, const juce::MidiMessage& message)
    {
        const juce::String srcName = source != nullptr ? source->getName() : juce::String();
        const bool fromLaunchpad = source != nullptr && isLaunchpadName(srcName) && isLaunchpadControlPort(srcName);
        const LaunchpadPreset* lp = nullptr;
        if (fromLaunchpad)
        {
            const auto& ps = launchpadPresets();
            const int idx = juce::jlimit(0, (int)ps.size() - 1, resolvePresetIndex(srcName));
            lp = &ps[(size_t)idx];
        }
        const bool controlCaptured = fromLaunchpad && !(!liveViewActive || forceLedByButton); // Session / Mixer 模式

        // 1) 非控制面消息进入音频引擎（LED 模式下打击垫仍然可以演奏发声）
        if (!controlCaptured) engine.handleIncomingMidiMessage(message);
        ++incomingCount;
        {
            const juce::ScopedLock sl(lastMsgLock);
            lastMsgSource = srcName.isNotEmpty() ? srcName : juce::String("MIDI");
            if (message.isNoteOn()) lastMsgText = "Note On  ch" + juce::String(message.getChannel()) + "  音高 " + juce::String(message.getNoteNumber()) + "  力度 " + juce::String(message.getVelocity());
            else if (message.isNoteOff()) lastMsgText = "Note Off ch" + juce::String(message.getChannel()) + "  音高 " + juce::String(message.getNoteNumber());
            else if (message.isController()) lastMsgText = "CC ch" + juce::String(message.getChannel()) + "  控制器 " + juce::String(message.getControllerNumber()) + " = " + juce::String(message.getControllerValue());
            else if (message.isSysEx()) lastMsgText = "SysEx (" + juce::String(message.getSysExDataSize()) + " 字节)";
            else if (message.isAftertouch()) lastMsgText = "Aftertouch ch" + juce::String(message.getChannel()) + " " + juce::String(message.getNoteNumber()) + " → " + juce::String(message.getAfterTouchValue());
            else lastMsgText = message.getDescription();
        }

        // 2) MIDI 学习模式拦截下一条 CC 或 Note
        if (learningActive.load() && (message.isController() || message.isNoteOn()))
        {
            const auto action = learningAction;
            const int idx = learningIndex;
            juce::String key;
            if (message.isController()) key = "cc:" + juce::String(message.getChannel()) + ":" + juce::String(message.getControllerNumber());
            else key = "note:" + juce::String(message.getChannel()) + ":" + juce::String(message.getNoteNumber());
            ccMap[key] = { action, idx };
            learningActive.store(false);
            learningAction.clear();
            if (message.isController())
                dispatchAction(action, idx, message.getControllerValue() / 127.0);
            else
                dispatchAction(action, idx, 1.0);
            return;
        }

        // 3) 通用 CC / Note 映射（外接控台；Launchpad 控制面在 Session/Mixer 下由其专用映射接管）
        if (!controlCaptured)
        {
            if (message.isController())
            {
                const auto key = "cc:" + juce::String(message.getChannel()) + ":" + juce::String(message.getControllerNumber());
                auto it = ccMap.find(key);
                if (it != ccMap.end())
                    dispatchAction(it->second.action, it->second.index, message.getControllerValue() / 127.0);
            }
            if (message.isNoteOn())
            {
                const auto key = "note:" + juce::String(message.getChannel()) + ":" + juce::String(message.getNoteNumber());
                auto it = ccMap.find(key);
                if (it != ccMap.end())
                    dispatchAction(it->second.action, it->second.index, 1.0);
            }
        }

        // 4) Launchpad 官方 Session / Mixer / LED 映射
        if (fromLaunchpad && lp != nullptr)
        {
            if (message.isNoteOn())
                handleLaunchpadNote(*lp, message.getNoteNumber(), message.getVelocity());
            else if (message.isNoteOff())
            {
                if (message.getNoteNumber() == 90) shiftHeld = false;
            }
            else if (message.isController())
                handleLaunchpadCc(*lp, message.getControllerNumber(), message.getControllerValue());
        }
    }

    // ============================== LED 输出 ==============================
    void MidiControl::updateLaunchpadLeds(const Project& project, const EngineTelemetry& telemetry, int selectedTrack,
                                          const juce::String& aiMode, bool aiRunning, bool live)
    {
        liveViewActive = live;
        if (!liveViewActive) forceLedByButton = false;
        lastSelectedTrack = selectedTrack;
        lastTrackCount = (int)project.tracks.size();
        trackOffset = juce::jlimit(0, juce::jmax(0, lastTrackCount - 8), trackOffset);
        if (launchpadOutputs.empty()) return;

        const double nowMs = juce::Time::getMillisecondCounterHiRes();
        const double pulseSec = std::fmod(nowMs * 0.001, 2.0);
        const bool pulseOn = pulseSec < 1.0;
        const bool ledMode = !liveViewActive || forceLedByButton;
        const bool mixMode = liveViewActive && !forceLedByButton && mixerMode;
        const bool sessionMode = liveViewActive && !forceLedByButton && !mixerMode;

        for (auto& lp : launchpadOutputs)
        {
            if (!lp.out) continue;
            const auto& preset = presetFor(lp);
            const bool topIsCc = (preset.family == LaunchpadFamily::Classic || preset.family == LaunchpadFamily::Mk2);

            auto setPad = [&](int rowFromBottom, int col, juce::Colour c, int mode = 0)
            {
                sendLed(lp, launchpadGridNote(preset, rowFromBottom, col), c, mode, false);
            };
            auto setScene = [&](int rowTop, juce::Colour c, int mode = 0)
            {
                sendLed(lp, launchpadSceneNote(preset, rowTop), c, mode, false);
            };
            // logical top idx: 0 Up,1 Down,2 Left,3 Right,4 Session,5 Note,6 Custom,7 Record
            auto setTop = [&](int idx, juce::Colour c, int mode = 0)
            {
                int note = 0;
                bool isCc = false;
                if (preset.family == LaunchpadFamily::Modern)
                {
                    if (preset.proMk3Extras)
                    {
                        static const int proTop[8] = { 80, 70, 91, 92, 93, 94, 96, 10 };
                        note = proTop[juce::jlimit(0, 7, idx)];
                    }
                    else note = 91 + juce::jlimit(0, 7, idx);
                }
                else
                {
                    note = 104 + juce::jlimit(0, 7, idx);
                    isCc = (preset.family == LaunchpadFamily::Classic || preset.family == LaunchpadFamily::Mk2);
                }
                sendLed(lp, note, c, mode, isCc);
            };

            const juce::Colour off = juce::Colours::transparentBlack;
            const juce::Colour topAccent(0xff818cf8);

            if (ledMode)
            {
                // 横版 LED / 音频反馈：8 列 = 8 条轨道，8 行 = 8 段电平；无需显示时为轨道底色呼吸
                for (int c = 0; c < 8; ++c)
                {
                    const int ti = trackOffset + c;
                    juce::Colour base = juce::Colour(0xff64748b);
                    float levelDb = -90.0f;
                    bool active = false, muted = false;
                    if (ti >= 0 && ti < lastTrackCount)
                    {
                        const auto& t = project.tracks[(size_t)ti];
                        base = colourFromHex(t.color);
                        muted = t.muted;
                        if (ti < (int)telemetry.tracks.size())
                        {
                            levelDb = (float)telemetry.tracks[(size_t)ti].levelDb;
                            active = telemetry.tracks[(size_t)ti].active;
                        }
                    }
                    int segs = 0;
                    if (ti >= 0 && ti < lastTrackCount)
                    {
                        if (active)
                        {
                            const float norm = juce::jlimit(0.0f, 1.0f, (levelDb + 55.0f) / 55.0f);
                            segs = juce::jlimit(1, 8, 1 + (int)std::floor(norm * 7.99f));
                        }
                        else if (ledPage == 0) segs = 1; // 静态底灯表示轨道存在
                    }
                    for (int r = 0; r < 8; ++r)
                    {
                        if (ti < 0 || ti >= lastTrackCount) { setPad(r, c, off); continue; }
                        if (muted) { setPad(r, c, r == 0 ? juce::Colour(0xff475569) : off); continue; }
                        if (ledPage == 1)
                        {
                            // 呼吸/波浪灯效页面：按轨道列与时间相位点亮
                            const bool on = (((r + c) % 8) == (int)(nowMs / 180.0) % 8);
                            setPad(r, c, on ? base.brighter(0.45f) : base.withAlpha(0.10f));
                        }
                        else if (ledPage == 2)
                        {
                            // 彩虹律动页面：音频有信号时整列随节拍闪动
                            const juce::Colour hueCol = juce::Colour::fromHSV((float)((c * 0.125f) + std::fmod(nowMs * 0.0005, 1.0)), 0.55f, active ? 0.9f : 0.28f, 1.0f);
                            setPad(r, c, r < juce::jmax(1, segs) ? hueCol : off);
                        }
                        else
                        {
                            if (r < segs)
                            {
                                juce::Colour segCol = base.withMultipliedBrightness(0.65f + 0.18f * (float)r);
                                if (r >= 6) segCol = segCol.interpolatedWith(juce::Colour(0xffef4444), 0.45f);
                                setPad(r, c, segCol);
                            }
                            else setPad(r, c, off);
                        }
                    }
                }
                // 右侧 8 键：走带 / 循环 / AI 控制
                setScene(0, juce::Colour(0xffef4444).withAlpha(0.75f));                 // Stop
                setScene(1, telemetry.playing ? juce::Colour(0xff22c55e) : juce::Colour(0xff166534)); // Play
                setScene(2, telemetry.recording ? juce::Colour(0xffef4444) : juce::Colour(0xff7f1d1d)); // Record
                setScene(3, project.loopEnabled ? juce::Colour(0xfff59e0b) : juce::Colour(0xff78350f)); // Loop
                setScene(4, aiMode == "control" ? juce::Colour(0xff22d3ee) : juce::Colour(0xff1d4ed8)); // AI mode
                setScene(5, juce::Colour(0xffe2e8f0).withAlpha(0.8f));                 // Decide
                setScene(6, juce::Colour(0xff64748b).withAlpha(0.7f));                 // Reset
                setScene(7, topAccent);                                                  // View switch
                // 顶排：3 个灯光页 + Session/Custom/Record
                setTop(0, ledPage == 0 ? juce::Colours::white : juce::Colour(0xff334155));
                setTop(1, ledPage == 1 ? juce::Colours::white : juce::Colour(0xff334155));
                setTop(2, ledPage == 2 ? juce::Colours::white : juce::Colour(0xff334155));
                setTop(4, juce::Colour(0xff0ea5e9).withAlpha(0.78f));
                setTop(5, juce::Colour(0xff334155));
                setTop(6, topAccent.withAlpha(0.85f));
                setTop(7, telemetry.recording ? juce::Colour(0xffef4444) : juce::Colour(0xff7f1d1d));
                if (preset.proMk3Extras)
                {
                    for (int i = 1; i <= 8; ++i)
                    {
                        juce::Colour c = juce::Colour(0xff334155);
                        if (i == 1) c = project.tracks.empty() ? c : (project.tracks[(size_t)juce::jlimit(0, lastTrackCount - 1, selectedTrack)].armed ? juce::Colour(0xffef4444) : juce::Colour(0xff4b1d1d));
                        else if (i == 2) c = project.tracks.empty() ? c : (project.tracks[(size_t)juce::jlimit(0, lastTrackCount - 1, selectedTrack)].muted ? juce::Colour(0xfff59e0b) : c);
                        else if (i == 3) c = project.tracks.empty() ? c : (project.tracks[(size_t)juce::jlimit(0, lastTrackCount - 1, selectedTrack)].solo ? juce::Colour(0xff3b82f6) : c);
                        sendLed(lp, i, c);
                    }
                    sendLed(lp, 20, telemetry.playing ? juce::Colour(0xff22c55e) : juce::Colour(0xff166534));
                    sendLed(lp, 10, telemetry.recording ? juce::Colour(0xffef4444) : juce::Colour(0xff7f1d1d));
                    sendLed(lp, 90, shiftHeld ? juce::Colours::white : juce::Colour(0xff334155));
                }
                continue;
            }

            if (sessionMode)
            {
                // 8x8 片段槽：列 = 轨道，行 = 场景（上 = 场景 1）
                for (int c = 0; c < 8; ++c)
                {
                    const int ti = trackOffset + c;
                    const Track* track = (ti >= 0 && ti < lastTrackCount) ? &project.tracks[(size_t)ti] : nullptr;
                    const int activeClip = engine.getSessionClip(ti);
                    const bool armed = track != nullptr && track->armed;
                    for (int rTop = 0; rTop < 8; ++rTop)
                    {
                        const int rowBottom = 7 - rTop;
                        if (track == nullptr) { setPad(rowBottom, c, off); continue; }
                        const int clipIdx = sessionClipForRow(*track, rTop);
                        if (clipIdx < 0)
                        {
                            // 录音臂轨道的空槽：暗红提示（对应 Live 的空闲可录制槽位）
                            setPad(rowBottom, c, armed ? juce::Colour(0xff3f1616) : off);
                            continue;
                        }
                        const auto& clip = track->clips[(size_t)clipIdx];
                        if (activeClip == clipIdx)
                            setPad(rowBottom, c, juce::Colour(0xff22c55e), 2); // 播放中：绿色脉冲
                        else if (activeClip >= 0)
                            setPad(rowBottom, c, sessionClipColour(*track, clip).withAlpha(0.45f));
                        else
                            setPad(rowBottom, c, sessionClipColour(*track, clip));
                    }
                }
                // 右侧 8 个场景启动键：包含片段为暗绿；该行正在播放则亮绿脉冲
                for (int rTop = 0; rTop < 8; ++rTop)
                {
                    bool anyClip = false, anyPlaying = false;
                    for (int c = 0; c < 8; ++c)
                    {
                        const int ti = trackOffset + c;
                        if (ti < 0 || ti >= lastTrackCount) continue;
                        const auto& track = project.tracks[(size_t)ti];
                        const int clipIdx = sessionClipForRow(track, rTop);
                        if (clipIdx >= 0)
                        {
                            anyClip = true;
                            if (engine.getSessionClip(ti) == clipIdx) anyPlaying = true;
                        }
                    }
                    if (anyPlaying) setScene(rTop, juce::Colour(0xff22c55e), 2);
                    else if (anyClip) setScene(rTop, juce::Colour(0xff16a34a).withAlpha(0.65f));
                    else setScene(rTop, off);
                }
                // 顶排
                setTop(0, juce::Colour(0xff475569)); // Up
                setTop(1, juce::Colour(0xff475569)); // Down
                setTop(2, trackOffset > 0 ? juce::Colour(0xffcbd5e1) : juce::Colour(0xff334155)); // Left
                setTop(3, trackOffset + 8 < lastTrackCount ? juce::Colour(0xffcbd5e1) : juce::Colour(0xff334155)); // Right
                setTop(4, juce::Colours::white); // Session
                setTop(5, juce::Colour(0xff64748b)); // Note
                setTop(6, juce::Colour(0xff64748b)); // Custom
                setTop(7, telemetry.recording ? juce::Colour(0xffef4444) : juce::Colour(0xff7f1d1d)); // Record
                if (preset.proMk3Extras)
                {
                    const Track* sel = (!project.tracks.empty() && selectedTrack >= 0 && selectedTrack < lastTrackCount)
                        ? &project.tracks[(size_t)selectedTrack] : nullptr;
                    sendLed(lp, 1, sel && sel->armed ? juce::Colour(0xffef4444) : juce::Colour(0xff4b1d1d));
                    sendLed(lp, 2, sel && sel->muted ? juce::Colour(0xfff59e0b) : juce::Colour(0xff4a3412));
                    sendLed(lp, 3, sel && sel->solo ? juce::Colour(0xff3b82f6) : juce::Colour(0xff1e3a5f));
                    sendLed(lp, 4, juce::Colour(0xff334155)); sendLed(lp, 5, juce::Colour(0xff334155));
                    sendLed(lp, 6, juce::Colour(0xff334155)); sendLed(lp, 7, juce::Colour(0xff334155));
                    sendLed(lp, 8, juce::Colour(0xff7f1d1d));
                    sendLed(lp, 10, telemetry.recording ? juce::Colour(0xffef4444) : juce::Colour(0xff7f1d1d));
                    sendLed(lp, 20, telemetry.playing ? juce::Colour(0xff22c55e) : juce::Colour(0xff166534));
                    sendLed(lp, 40, project.loopEnabled ? juce::Colour(0xfff59e0b) : juce::Colour(0xff78350f));
                    sendLed(lp, 90, shiftHeld ? juce::Colours::white : juce::Colour(0xff334155));
                }
                continue;
            }

            // Mixer 模式：右侧 8 键选功能，8x8 网格每列控制一条轨
            {
                const juce::Colour paramCol[8] = {
                    juce::Colour(0xff38bdf8), // Volume
                    juce::Colour(0xffa78bfa), // Pan
                    juce::Colour(0xff60a5fa), // Send A
                    juce::Colour(0xff2dd4bf), // Send B
                    juce::Colour(0xffef4444), // Stop Clip
                    juce::Colour(0xfff59e0b), // Mute
                    juce::Colour(0xff3b82f6), // Solo
                    juce::Colour(0xffef4444)  // Arm
                };
                for (int i = 0; i < 8; ++i)
                    setScene(i, mixerParam == i ? juce::Colours::white : paramCol[i].withAlpha(0.35f), mixerParam == i ? 0 : 0);

                for (int c = 0; c < 8; ++c)
                {
                    const int ti = trackOffset + c;
                    const Track* track = (ti >= 0 && ti < lastTrackCount) ? &project.tracks[(size_t)ti] : nullptr;
                    if (track == nullptr)
                    {
                        for (int r = 0; r < 8; ++r) setPad(r, c, off);
                        continue;
                    }
                    const juce::Colour tc = colourFromHex(track->color);
                    int level = 0;
                    if (mixerParam == 0) level = juce::jlimit(0, 7, (int)std::round(juce::jlimit(0.0, 1.25, track->volume) / 1.25 * 7.0));
                    else if (mixerParam == 1) level = juce::jlimit(0, 7, (int)std::round((juce::jlimit(-1.0, 1.0, track->pan) + 1.0) * 0.5 * 7.0));
                    else if (mixerParam == 2) level = juce::jlimit(0, 7, (int)std::round(juce::jlimit(0.0, 1.0, track->sendA) * 7.0));
                    else if (mixerParam == 3) level = juce::jlimit(0, 7, (int)std::round(juce::jlimit(0.0, 1.0, track->sendB) * 7.0));

                    for (int r = 0; r < 8; ++r)
                    {
                        juce::Colour col = off;
                        if (mixerParam <= 3)
                        {
                            const juce::Colour pc = paramCol[mixerParam];
                            if (r <= level) col = (r == level) ? juce::Colours::white : pc.withMultipliedBrightness(0.55f + 0.06f * (float)r);
                            if (track->muted) col = col.withMultipliedAlpha(0.35f);
                            if (r == 0 && track->muted) col = juce::Colour(0xff4b5563);
                        }
                        else if (mixerParam == 4)
                        {
                            col = juce::Colour(0xff7f1d1d).withAlpha(0.5f + 0.05f * (float)r);
                        }
                        else if (mixerParam == 5)
                        {
                            col = track->muted ? juce::Colour(0xfff59e0b) : juce::Colour(0xff334155);
                        }
                        else if (mixerParam == 6)
                        {
                            col = track->solo ? juce::Colour(0xff3b82f6) : juce::Colour(0xff334155);
                        }
                        else
                        {
                            col = track->armed ? juce::Colour(0xffef4444) : juce::Colour(0xff334155);
                        }
                        // 当前选中轨道的列在顶行加一个白色标记
                        if (r == 7 && ti == selectedTrack) col = juce::Colours::white;
                        setPad(r, c, col);
                    }
                }
                setTop(0, juce::Colour(0xff475569));
                setTop(1, juce::Colour(0xff475569));
                setTop(2, trackOffset > 0 ? juce::Colour(0xffcbd5e1) : juce::Colour(0xff334155));
                setTop(3, trackOffset + 8 < lastTrackCount ? juce::Colour(0xffcbd5e1) : juce::Colour(0xff334155));
                setTop(4, juce::Colours::white); // Session (Mixer 状态)
                setTop(5, juce::Colour(0xff64748b));
                setTop(6, juce::Colour(0xff64748b));
                setTop(7, telemetry.recording ? juce::Colour(0xffef4444) : juce::Colour(0xff7f1d1d));
                if (preset.proMk3Extras)
                {
                    for (int i = 1; i <= 8; ++i)
                    {
                        juce::Colour c = juce::Colour(0xff334155);
                        if (i >= 4 && i <= 7 && mixerParam == i - 4) c = juce::Colours::white;
                        sendLed(lp, i, c);
                    }
                }
            }
        }
    }

    void MidiControl::startLearn(const juce::String& action, int index)
    {
        learningAction = action;
        learningIndex = index;
        learningActive.store(true);
    }
    juce::String MidiControl::getLearnHint() const
    {
        if (!learningActive.load()) return {};
        return "MIDI 学习：" + learningAction + " → 请拨动控制器或按下按键";
    }
    bool MidiControl::hasMappingFor(const juce::String& action, int index) const
    {
        for (auto& kv : ccMap)
            if (kv.second.action == action && kv.second.index == index) return true;
        return false;
    }

    juce::String MidiControl::getPresetNameForStatus() const
    {
        if (selectedPresetIndex >= 0 && selectedPresetIndex < launchpadPresetCount())
            return launchpadPresets()[(size_t)selectedPresetIndex].name;
        return "自动识别";
    }

    juce::String MidiControl::getLaunchpadModeText() const
    {
        if (launchpadOutputs.empty()) return "未连接 Launchpad";
        juce::String mode;
        if (!liveViewActive || forceLedByButton) mode = "LED / 编曲反馈模式";
        else if (mixerMode) mode = "Mixer 混音模式";
        else mode = "Session 现场模式";
        if (launchpadOutputs.size() > 1) mode << " · 共 " << juce::String((int)launchpadOutputs.size()) << " 台";
        return mode;
    }

    juce::String MidiControl::getLastIncomingText() const
    {
        const juce::ScopedLock sl(lastMsgLock);
        return lastMsgText;
    }
}