#include "MainComponent.h"
#include "../TimelineUnits.h"
#include "../Exporter.h"
#include "../AlsImporter.h"
#include "../AlsExporter.h"
#include "../SessionMap.h"

namespace sl::ui
{
    namespace
    {
        juce::String timeStamp()
        {
            return juce::Time::getCurrentTime().formatted("%H:%M:%S");
        }
    }

    MainComponent::MainComponent()
        : neural(store.modelsDir()),
          engine(store, vst),
          midi(engine),
          arrangement(store),
          clipEditor(store),
          live(engine),
          inspector(engine, vst, store),
          deviceChain(engine, vst)
    {
        juce::LookAndFeel::setDefaultLookAndFeel(&lnf);
        setOpaque(true);
        setWantsKeyboardFocus(true);

        aiMode = "suggest";
        aiMixer.config.mode = aiMode;
        aiMixer.config.intervalMs = 1000;
        const bool v0ok = aiMixer.loadV0(store.modelsDir().getChildFile("mix_v0.json"));
        juce::ignoreUnused(v0ok);

        initControls();

        addAndMakeVisible(arrangement);
        addAndMakeVisible(clipEditor);
        addAndMakeVisible(live);
        addAndMakeVisible(inspector);
        addAndMakeVisible(deviceChain);
        addChildComponent(loadingOverlay);
        live.setVisible(false);

        const bool audioOk = engine.initialiseDevice();
        if (!audioOk) setStatus("音频设备初始化失败 —— 请在「音频设置」中切换设备");
        const int nIn = midi.openAllInputs();
        const int nLp = midi.openLaunchpadOutputs();
        juce::ignoreUnused(nIn, nLp);

        loadInitialProject();
        beginStartupOverlay();
        startTimerHz(30);
    }

    MainComponent::~MainComponent()
    {
        if (remixController) remixController->shutdown();
        stopTimer();
        deviceChain.prepareForEngineRebuild();
        if (midi.getOpenInputCount() > 0 || midi.getOpenOutputCount() > 0) midi.closeAll();
        vst.closeAllEditors();
        engine.shutdownDevice();
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
    }

    void MainComponent::initControls()
    {
        auto style = [this](juce::TextButton& b, juce::Colour base, juce::Colour on = {})
        {
            b.setColour(juce::TextButton::buttonColourId, base);
            b.setColour(juce::TextButton::buttonOnColourId, on.getAlpha() > 0 ? on : accent().withAlpha(0.42f));
            b.setColour(juce::TextButton::textColourOffId, text());
            b.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
            addAndMakeVisible(b);
        };
        // 中性石墨底：只有主操作/激活状态带克制强调，避免彩色卡通按钮
        style(projectBtn, panel2());
        style(saveBtn, panel2());
        style(arrViewBtn, panel2(), accent().withAlpha(0.38f));
        style(liveViewBtn, panel2(), accent().withAlpha(0.38f));
        style(playBtn, panel3(), accent().withAlpha(0.45f));
        style(stopBtn, panel2());
        style(recBtn, panel2(), red().withAlpha(0.42f));
        style(loopBtn, panel2(), amber().withAlpha(0.40f));
        style(importBtn, panel2());
        style(generateBtn, panel2(), accent2().withAlpha(0.38f));
        style(splitBtn, panel2());
        style(transcribeBtn, panel2());
        style(pluginsBtn, panel2());
        style(midiBtn, panel2());
        style(exportBtn, panel2());
        style(audioBtn, panel2());
        style(djRemixBtn, panel2(), accent().withAlpha(0.40f));
        style(aiLogBtn, panel2());
        style(stageModeBtn, panel2(), accent2().withAlpha(0.42f));
        arrViewBtn.setToggleState(true, juce::dontSendNotification);

        bpmLabel.setEditable(false, true, false);
        bpmLabel.setJustificationType(juce::Justification::centred);
        bpmLabel.setFont(monoFont(13.0f));
        bpmLabel.setColour(juce::Label::backgroundColourId, panel2());
        bpmLabel.setColour(juce::Label::textColourId, text());
        bpmLabel.setColour(juce::Label::outlineColourId, stroke());
        bpmLabel.setColour(juce::Label::backgroundWhenEditingColourId, panel3());
        bpmLabel.setColour(juce::Label::textWhenEditingColourId, text());
        bpmLabel.setTooltip("双击修改工程 BPM");
        bpmLabel.setText("120.0 BPM", juce::dontSendNotification);
        bpmLabel.onTextChange = [this]
        {
            if (!loaded) return;
            const double v = juce::jlimit(40.0, 240.0, bpmLabel.getText().getDoubleValue());
            if (std::abs(v - project.bpm) > 0.01)
            {
                project.bpm = v;
                engine.setBpm(v);
                arrangement.repaint();
                clipEditor.repaint();
                markDirty();
                setStatus("工程速度已设为 " + juce::String(v, 1) + " BPM");
            }
            bpmLabel.setText(juce::String(project.bpm, 1) + " BPM", juce::dontSendNotification);
        };
        addAndMakeVisible(bpmLabel);

        projectBtn.onClick = [this] { showProjectMenu(); };
        saveBtn.onClick = [this] { saveProject(true); };
        arrViewBtn.onClick = [this] { setView(false); };
        liveViewBtn.onClick = [this] { setView(true); };
        playBtn.onClick = [this] { togglePlay(); };
        stopBtn.onClick = [this] { stopTransport(); };
        recBtn.onClick = [this] { toggleRecord(); };
        loopBtn.onClick = [this] { toggleLoop(); };
        importBtn.onClick = [this]
        {
            auto chooser = std::make_shared<juce::FileChooser>("导入音频文件", juce::File(), "*.wav;*.mp3;*.flac;*.aiff;*.aif;*.ogg;*.m4a");
            juce::Component::SafePointer<MainComponent> safe(this);
            chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                [safe, chooser](const juce::FileChooser& fc)
                {
                    if (safe == nullptr) return;
                    auto f = fc.getResult();
                    if (f.existsAsFile()) safe->doImportAudio(f);
                });
        };
        generateBtn.onClick = [this] { openGenerator(); };
        splitBtn.onClick = [this] { openSplitDialog(); };
        transcribeBtn.onClick = [this] { openTranscribeDialog(); };
        pluginsBtn.onClick = [this] { pluginTargetMaster = false; openPluginBrowser(false); };
        midiBtn.onClick = [this] { openMidiPanel(); };
        exportBtn.onClick = [this] { openExportDialog(); };
        audioBtn.onClick = [this] { openAudioSettings(); };
        djRemixBtn.onClick = [this] { openDjRemixDialog(); };
        aiLogBtn.onClick = [this] { openAiLogs(); };
        stageModeBtn.onClick = [this] { openStageMode(); };

        arrangement.onStatus = [this](const juce::String& s) { setStatus(s); };
        arrangement.onProjectEdited = [this]
        {
            scheduleEngineRebuild();
            markDirty();
            arrangement.repaint();
        };
        arrangement.onLiveParamChanged = [this]
        {
            engine.updateTrackParams(project);
            live.refreshFromProject();
            inspector.refresh();
            markDirty();
            arrangement.repaint();
        };
        arrangement.onSeek = [this](double beat)
        {
            engine.seekBeats(beat);
            arrangement.setPlayhead(beat, engine.isPlaying());
            setStatus("定位到第 " + juce::String(beat, 2) + " 拍");
        };
        arrangement.onSelectionChanged = [this]
        {
            selectedTrack = arrangement.getSelectedTrack();
            inspector.setSelectedTrack(selectedTrack);
            clipEditor.setTarget(&project, arrangement.getSelectedClipTrack(), arrangement.getSelectedClipId());
            deviceChain.setMasterMode(false);
            deviceChain.setProject(&project, selectedTrack);
        };

        clipEditor.onEdited = [this]
        {
            scheduleEngineRebuild();
            markDirty();
            arrangement.repaint();
        };
        clipEditor.onStatus = [this](const juce::String& s) { setStatus(s); };
        clipEditor.onAuditionNote = [this](int pitch, int velocity) { engine.previewNote(pitch, velocity); };

        live.onParamsChanged = [this]
        {
            engine.updateTrackParams(project);
            engine.updateMasterParams(project);
            inspector.refresh();
            markDirty();
            arrangement.repaint();
        };
        live.onAiToggle = [this](bool run) { setAiRunning(run); };
        live.onAiModeChanged = [this](const juce::String& m) { setAiMode(m); };
        live.onAiIntervalChanged = [this](int ms) { setAiInterval(ms); };
        live.onAiDecideNow = [this] { runAiDecision(true); };
        live.onAiReset = [this] { resetAiTrims(); };
        live.onStatus = [this](const juce::String& s) { setStatus(s); };
        live.onSessionSlot = [this](int trackIdx, int row)
        {
            handleMidiAction("sessionPad", trackIdx, (double)(row + 1));
        };
        live.onSessionScene = [this](int row)
        {
            handleMidiAction("sessionScene", row, 1.0);
        };
        live.onSessionStopAll = [this]
        {
            if (!loaded) return;
            engine.stopAllSessionClips();
            syncTransportUi();
            live.repaint();
            setStatus("Session：已停止全部片段");
        };

        inspector.onProjectEdited = [this]
        {
            scheduleEngineRebuild();
            markDirty();
        };
        inspector.onLiveParamChanged = [this]
        {
            engine.updateTrackParams(project);
            engine.updateMasterParams(project);
            live.refreshFromProject();
            arrangement.repaint();
            markDirty();
        };
        inspector.onRequestVstEffect = [this]
        {
            pluginTargetMaster = inspector.isMasterMode();
            openPluginBrowser(false);
        };
        inspector.onRequestVstInstrument = [this]
        {
            pluginTargetMaster = false;
            openPluginBrowser(true);
        };
        inspector.onStatus = [this](const juce::String& s) { setStatus(s); };
        inspector.onOpenSlot = [this](bool isInstrument, const juce::String& slotId, bool master)
        {
            if (!loaded) return;
            deviceChain.setMasterMode(master);
            if (!master) deviceChain.setProject(&project, selectedTrack);
            else deviceChain.refresh();
            deviceChain.openSlot(slotId, isInstrument, false);
        };

        deviceChain.onStatus = [this](const juce::String& s) { setStatus(s); };
        deviceChain.onProjectEdited = [this]
        {
            rebuildEngineNow();
            markDirty();
            arrangement.repaint();
            live.refreshFromProject();
        };
        deviceChain.onParamChanged = [this]
        {
            markDirty();
            arrangement.repaint();
            live.refreshFromProject();
        };
        deviceChain.onRequestAddEffect = [this]
        {
            pluginTargetMaster = deviceChain.isMasterMode();
            openPluginBrowser(false);
        };
        deviceChain.onRequestAddInstrument = [this]
        {
            pluginTargetMaster = false;
            openPluginBrowser(true);
        };

        midi.onMappedAction = [this](const juce::String& action, int index, double value)
        {
            handleMidiAction(action, index, value);
        };
    }

    Project MainComponent::makeEmptyProject()
    {
        Project p;
        p.id = newId("p");
        p.name = "未命名工程";
        p.bpm = 120.0;
        p.key = "C minor";
        p.timeSigNum = 4;
        p.timeSigDen = 4;
        p.masterVolume = 0.85;
        p.loopEnabled = false;
        p.loopStartBeats = 0.0;
        p.loopEndBeats = 16.0;
        p.createdAt = juce::Time::getCurrentTime().toMilliseconds() / 1000.0;
        p.updatedAt = p.createdAt;
        p.schemaVersion = 3;
        const std::pair<const char*, const char*> defs[] = { { "鼓组", "drums" }, { "贝斯", "bass" }, { "和声", "chords" }, { "主旋律", "lead" } };
        for (auto& d : defs)
        {
            Track t;
            t.id = newId("track");
            t.name = d.first;
            t.role = d.second;
            t.kind = "midi";
            t.color = defaultColorForRole(t.role);
            t.volume = 0.8;
            p.tracks.push_back(t);
        }
        return p;
    }

    void MainComponent::loadInitialProject()
    {
        auto recents = store.listRecentProjects();
        for (auto& f : recents)
            if (f.existsAsFile() && loadProjectFile(f)) return;
        auto files = store.listProjectFiles();
        juce::File newest;
        for (auto& f : files)
            if (f.existsAsFile() && (!newest.existsAsFile() || f.getLastModificationTime() > newest.getLastModificationTime()))
                newest = f;
        if (newest.existsAsFile() && loadProjectFile(newest)) return;
        Project p = makeEmptyProject();
        projectFile = {};
        applyLoadedProject(p, p.id, "已创建新工程 · 可点击「AI 创作」生成分轨，或通过「文件 → 保存/另存为」存为 .aistudio");
        projectDirty = false;
        updateWindowTitle();
    }

    bool MainComponent::loadProjectFile(const juce::File& file)
    {
        if (!file.existsAsFile()) return false;
        if (file.hasFileExtension("als"))
        {
            doImportAls(file);
            return loaded;
        }
        setStatus("正在载入工程：" + file.getFileNameWithoutExtension() + " …");
        try
        {
            Project p = store.loadProject(file);
            const bool isNative = file.hasFileExtension("aistudio");
            const auto id = isNative ? p.id : file.getFileNameWithoutExtension();
            projectFile = isNative ? file : juce::File();
            applyLoadedProject(p, id, "已载入工程：" + p.name + " · " + juce::String((int)p.tracks.size()) + " 轨");
            if (isNative) store.rememberRecentProject(file);
            return true;
        }
        catch (...)
        {
            setStatus("工程文件读取失败：" + file.getFileName());
            return false;
        }
    }

    void MainComponent::applyLoadedProject(const Project& p, const juce::String& projectId, const juce::String& statusMsg)
    {
        project = p;
        if (!projectId.isEmpty()) project.id = projectId;
        loaded = true;
        liveMode = false;
        aiRunning = false;
        lastAiMs = 0.0;
        aiLastSummary.clear();
        aiMixer.resetHistory();
        aiMixer.config.mode = aiMode;
        projectDirty = false;
        selectedTrack = project.tracks.empty() ? -1 : 0;

        engine.setBpm(project.bpm);
        engine.setLoopEnabled(project.loopEnabled);
        engine.setLoopRange(project.loopStartBeats, project.loopEndBeats > project.loopStartBeats ? project.loopEndBeats : 16.0);
        engine.setMasterVolume(project.masterVolume);
        engine.setMasterTrimDb(project.masterAiTrimDb);
        setStatus("正在载入工程音频与效果器（大工程首次载入需要几秒）…");
        deviceChain.prepareForEngineRebuild();
        engine.rebuild(project);

        arrangement.setProject(&project);
        arrangement.setSelectedTrack(selectedTrack, false);
        inspector.setProject(&project);
        inspector.setSelectedTrack(selectedTrack);
        deviceChain.setMasterMode(false);
        deviceChain.setProject(&project, selectedTrack);
        clipEditor.setTarget(&project, -1, {});
        live.clearAiLog();
        engine.resetSessionToArrangement();
        live.setProject(&project);
        syncTransportUi();
        setView(false);
        if (loadingActive)
        {
            loadingActive = false;
            loadingOverlay.setVisible(false);
        }
        refreshAiState("尚无决策 —— 点击「开始 AI 监听」或「立即决策」进行每秒采样分析。");
        updateWindowTitle();
        setStatus(statusMsg);
        repaint();
    }

    bool MainComponent::saveProjectToFile(const juce::File& file, bool userInitiated)
    {
        if (!loaded || file.getFullPathName().isEmpty()) return false;
        juce::File dest = file;
        if (!dest.hasFileExtension("aistudio")) dest = dest.getSiblingFile(dest.getFileName() + ".aistudio");
        engine.capturePluginStates(project);
        const auto destName = dest.getFileNameWithoutExtension();
        Project toSave = project;
        toSave.name = destName;
        toSave.updatedAt = juce::Time::getCurrentTime().toMilliseconds() / 1000.0;
        juce::String err;
        if (store.saveProjectFile(toSave, dest, &err))
        {
            projectFile = dest;
            project.name = destName;
            project.updatedAt = toSave.updatedAt;
            projectDirty = false;
            store.rememberRecentProject(dest);
            updateWindowTitle();
            if (userInitiated) setStatus("工程已保存为 .aistudio：" + dest.getFullPathName() + " · " + juce::String((int)project.tracks.size()) + " 轨");
            return true;
        }
        setStatus("保存失败：" + (err.isNotEmpty() ? err : juce::String("未知错误")));
        return false;
    }

    bool MainComponent::saveProject(bool userInitiated)
    {
        if (!loaded) return false;
        if (projectFile.getFullPathName().isEmpty())
        {
            if (userInitiated) saveProjectAs();
            return false;
        }
        return saveProjectToFile(projectFile, userInitiated);
    }

    void MainComponent::saveProjectAs()
    {
        if (!loaded) return;
        auto docs = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
        auto defaultFile = docs.getChildFile(juce::File::createLegalFileName(project.name.isNotEmpty() ? project.name : juce::String("未命名工程")) + ".aistudio");
        auto chooser = std::make_shared<juce::FileChooser>("另存为 .aistudio 工程", defaultFile, "*.aistudio");
        juce::Component::SafePointer<MainComponent> safe(this);
        chooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::warnAboutOverwriting,
            [safe, chooser](const juce::FileChooser& fc)
            {
                if (safe == nullptr) return;
                auto f = fc.getResult();
                if (f.getFullPathName().isEmpty()) return;
                safe->saveProjectToFile(f, true);
            });
    }

    void MainComponent::openProjectChooser()
    {
        auto chooser = std::make_shared<juce::FileChooser>("打开声澜工程 (.aistudio) 或 Live 工程 (.als)",
            juce::File::getSpecialLocation(juce::File::userDocumentsDirectory), "*.aistudio;*.als;*.json");
        juce::Component::SafePointer<MainComponent> safe(this);
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [safe, chooser](const juce::FileChooser& fc)
            {
                if (safe == nullptr) return;
                auto f = fc.getResult();
                if (f.existsAsFile()) safe->loadProjectFile(f);
            });
    }

    void MainComponent::exportAls()
    {
        if (!loaded) return;
        auto defaultFile = juce::File::getSpecialLocation(juce::File::userMusicDirectory)
                               .getChildFile(juce::File::createLegalFileName(project.name.isNotEmpty() ? project.name : juce::String("声澜导出")) + ".als");
        auto chooser = std::make_shared<juce::FileChooser>("导出 Ableton Live 12 工程 (.als)", defaultFile, "*.als");
        juce::Component::SafePointer<MainComponent> safe(this);
        chooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::warnAboutOverwriting,
            [safe, chooser](const juce::FileChooser& fc)
            {
                if (safe == nullptr) return;
                auto f = fc.getResult();
                if (f.getFullPathName().isEmpty()) return;
                if (!f.hasFileExtension("als")) f = f.getSiblingFile(f.getFileName() + ".als");
                safe->setStatus("正在反向导出 Live 12 工程：" + f.getFileName() + " …");
                AlsExportStats st;
                juce::String err;
                const auto resDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("Resources");
                if (exportAlsFile(f, safe->project, safe->store, resDir, st, &err))
                {
                    juce::String sum = "已导出 Live 12 工程：" + f.getFullPathName() + " · " + juce::String(st.tracks) + " 轨 · MIDI " +
                                       juce::String(st.midiClips) + " 片段/" + juce::String(st.notes) + " 音符 · 音频 " +
                                       juce::String(st.audioClips) + " 片段 · 设备映射 " + juce::String(st.devicesExported) + " 个" +
                                       (st.warpedClips > 0 ? (" · Warp " + juce::String(st.warpedClips) + " 片段") : juce::String());
                    safe->setStatus(sum);
                    juce::String detail = sum;
                    if (!st.warnings.isEmpty()) detail += "\n\n提示：\n• " + st.warnings.joinIntoString("\n• ");
                    juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon, "Live 12 工程已导出", detail);
                }
                else
                {
                    safe->setStatus("导出 .als 失败：" + (err.isNotEmpty() ? err : juce::String("未知错误")));
                    juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "导出 .als 失败", err);
                }
            });
    }

    void MainComponent::markDirty()
    {
        if (!loaded) return;
        if (!projectDirty)
        {
            projectDirty = true;
            updateWindowTitle();
        }
    }

    void MainComponent::updateWindowTitle()
    {
        if (auto* top = getTopLevelComponent())
        {
            if (auto* dw = dynamic_cast<juce::DocumentWindow*>(top))
                dw->setName(juce::String("声澜 Studio ") + sl::kAppVersion + " — " + project.name + (projectDirty ? " *" : ""));
        }
    }

    void MainComponent::showProjectMenu()
    {
        auto recents = store.listRecentProjects();
        juce::PopupMenu menu;
        menu.addSectionHeader("文件");
        menu.addItem(1, "新建工程\tCtrl+N");
        menu.addItem(2, "打开工程… (.aistudio / .als)\tCtrl+O");
        juce::PopupMenu recentMenu;
        if (recents.empty()) recentMenu.addItem(999, "（暂无最近工程）", false, false);
        else
        {
            for (int i = 0; i < (int)recents.size(); ++i)
            {
                auto& f = recents[(size_t)i];
                juce::String label = f.getFileNameWithoutExtension() + "   ·   " + f.getParentDirectory().getFileName() + "   ·   " + f.getLastModificationTime().formatted("%m-%d %H:%M");
                if (projectFile == f) label = "[当前] " + label;
                recentMenu.addItem(200 + i, label);
            }
        }
        menu.addSubMenu("最近打开的工程", recentMenu, !recents.empty());
        menu.addSeparator();
        menu.addItem(4, "保存\tCtrl+S");
        menu.addItem(5, "另存为…\tCtrl+Shift+S");
        menu.addSeparator();
        menu.addItem(6, "导入 Ableton Live 12 工程 (.als)…");
        menu.addItem(7, "导出为 Ableton Live 12 工程 (.als)…");
        menu.addSeparator();
        menu.addItem(8, "导出音频 / 分轨 / MIDI…");
        menu.addSeparator();
        menu.addItem(9, "退出");
        juce::Component::SafePointer<MainComponent> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&projectBtn).withMinimumWidth(380),
            [safe, recents](int result)
            {
                if (safe == nullptr || result == 0) return;
                if (result == 1)
                {
                    if (safe->projectDirty && safe->projectFile.getFullPathName().isNotEmpty()) safe->saveProject(false);
                    safe->startNewProjectLoad();
                }
                else if (result == 2) safe->openProjectChooser();
                else if (result == 4) safe->saveProject(true);
                else if (result == 5) safe->saveProjectAs();
                else if (result == 6)
                {
                    auto chooser = std::make_shared<juce::FileChooser>(
                        "导入 Ableton Live 12 工程 (.als)",
                        juce::File::getSpecialLocation(juce::File::userMusicDirectory),
                        "*.als");
                    juce::Component::SafePointer<MainComponent> keep(safe);
                    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                        [keep, chooser](const juce::FileChooser& fc)
                        {
                            if (keep == nullptr) return;
                            auto f = fc.getResult();
                            if (f.existsAsFile()) keep->doImportAls(f);
                        });
                }
                else if (result == 7) safe->exportAls();
                else if (result == 8) safe->openExportDialog();
                else if (result == 9)
                {
                    if (auto* app = juce::JUCEApplication::getInstance()) app->systemRequestedQuit();
                }
                else if (result >= 200 && result < 260)
                {
                    const int idx = result - 200;
                    if (idx >= 0 && idx < (int)recents.size())
                        safe->loadProjectFile(recents[(size_t)idx]);
                }
            });
    }

    void MainComponent::beginStartupOverlay()
    {
        loadingStartup = true;
        loadingActive = true;
        pendingNewProject.reset();
        loadingOverlay.setState("声澜 Studio", "正在准备原生音频工作站 · v" + juce::String(sl::kAppVersion),
                                { "检查运行环境与配置", "加载本地 AI 模型与插件缓存", "初始化原生音频引擎", "载入工程与轨道设备链", "准备编曲界面" }, 0);
        loadingOverlay.setVisible(true);
        loadingOverlay.toFront(false);
        loadingNextMs = juce::Time::getMillisecondCounterHiRes() + 90.0;
        loadingOverlay.setBounds(0, 0, getWidth(), getHeight());
    }

    void MainComponent::startNewProjectLoad()
    {
        if (loadingActive && !loadingStartup) return;
        loadingStartup = false;
        loadingActive = true;
        pendingNewProject.reset();
        loadingOverlay.setState("正在创建新工程", "声澜 Studio · 新建独立工程（保存时选择任意位置，格式 .aistudio）",
                                { "停止当前走带并释放插件界面", "初始化空白工程数据模型", "创建 4 条 MIDI 轨道（鼓组 / 贝斯 / 和声 / 主旋律）",
                                  "初始化原生音频引擎并重建路由", "装载轨道设备链与双视图界面" }, 0);
        loadingOverlay.setVisible(true);
        loadingOverlay.toFront(false);
        loadingOverlay.setBounds(0, 0, getWidth(), getHeight());
        loadingNextMs = juce::Time::getMillisecondCounterHiRes() + 80.0;
        performLoadingStep(0);
        loadingOverlay.setState(loadingOverlay.title, loadingOverlay.subtitle, loadingOverlay.steps, 1);
        loadingNextMs = juce::Time::getMillisecondCounterHiRes() + 260.0;
        repaint();
    }

    void MainComponent::performLoadingStep(int stepIndex)
    {
        if (loadingStartup) return;
        if (stepIndex == 0)
        {
            if (engine.isRecording()) captureRecording();
            engine.stopPlayback();
            engine.setRecording(false);
            aiRunning = false;
            deviceChain.prepareForEngineRebuild();
            vst.closeAllEditors();
            pendingNewProject.reset();
        }
        else if (stepIndex == 1)
        {
            pendingNewProject = std::make_unique<Project>(makeEmptyProject());
        }
        else if (stepIndex == 2 && pendingNewProject != nullptr)
        {
            engine.setBpm(pendingNewProject->bpm);
            engine.setLoopEnabled(pendingNewProject->loopEnabled);
            engine.setLoopRange(pendingNewProject->loopStartBeats, pendingNewProject->loopEndBeats);
            engine.setMasterVolume(pendingNewProject->masterVolume);
            engine.setMasterTrimDb(pendingNewProject->masterAiTrimDb);
        }
        else if (stepIndex == 3 && pendingNewProject != nullptr)
        {
            engine.rebuild(*pendingNewProject);
        }
        else if (stepIndex == 4 && pendingNewProject != nullptr)
        {
            project = *pendingNewProject;
            pendingNewProject.reset();
            projectFile = {};
            projectDirty = false;
            loaded = true;
            liveMode = false;
            aiRunning = false;
            lastAiMs = 0.0;
            aiLastSummary.clear();
            aiMixer.resetHistory();
            aiMixer.config.mode = aiMode;
            selectedTrack = project.tracks.empty() ? -1 : 0;
            arrangement.setProject(&project);
            arrangement.setSelectedTrack(selectedTrack, false);
            inspector.setProject(&project);
            inspector.setSelectedTrack(selectedTrack);
            deviceChain.setMasterMode(false);
            deviceChain.setProject(&project, selectedTrack);
            clipEditor.setTarget(&project, -1, {});
            live.clearAiLog();
            live.setProject(&project);
            syncTransportUi();
            setView(false);
            refreshAiState("尚无决策 —— 点击「开始 AI 监听」或「立即决策」进行每秒采样分析。");
            updateWindowTitle();
            setStatus("新工程已创建 · 4 条空白 MIDI 轨 · 使用「文件 → 保存/另存为」选择任意位置保存为 .aistudio");
        }
    }

    void MainComponent::advanceLoading()
    {
        if (!loadingActive) return;
        const double now = juce::Time::getMillisecondCounterHiRes();
        if (now < loadingNextMs) return;
        if (loadingStartup)
        {
            const int cur = loadingOverlay.current;
            if (cur + 1 < loadingOverlay.steps.size())
            {
                loadingOverlay.setState(loadingOverlay.title, loadingOverlay.subtitle, loadingOverlay.steps, cur + 1);
                loadingNextMs = now + 95.0;
            }
            else
            {
                loadingActive = false;
                loadingStartup = false;
                loadingOverlay.setVisible(false);
                repaint();
            }
            return;
        }
        const int cur = loadingOverlay.current;
        if (cur >= 1 && cur <= 4) performLoadingStep(cur);
        if (cur + 1 < loadingOverlay.steps.size())
        {
            loadingOverlay.setState(loadingOverlay.title, loadingOverlay.subtitle, loadingOverlay.steps, cur + 1);
            loadingNextMs = now + (cur == 3 ? 360.0 : 240.0);
        }
        else
        {
            loadingActive = false;
            loadingOverlay.setVisible(false);
            repaint();
        }
    }

    void MainComponent::rebuildEngineSafe()
    {
        if (!loaded) return;
        deviceChain.prepareForEngineRebuild();
        engine.rebuild(project);
        deviceChain.refresh();
        live.refreshFromProject();
        inspector.refresh();
        arrangement.repaint();
        clipEditor.repaint();
    }

    void MainComponent::syncTransportUi()
    {
        loopBtn.setToggleState(project.loopEnabled, juce::dontSendNotification);
        recBtn.setToggleState(engine.isRecording(), juce::dontSendNotification);
        playBtn.setButtonText(engine.isPlaying() ? "暂停" : "播放");
        bpmLabel.setText(juce::String(project.bpm, 1) + " BPM", juce::dontSendNotification);
    }

    void MainComponent::refreshAllAfterTrackListChange()
    {
        if (project.tracks.empty()) selectedTrack = -1;
        else selectedTrack = juce::jlimit(0, (int)project.tracks.size() - 1, selectedTrack);
        engine.setBpm(project.bpm);
        engine.setLoopEnabled(project.loopEnabled);
        engine.setLoopRange(project.loopStartBeats, project.loopEndBeats > project.loopStartBeats ? project.loopEndBeats : 16.0);
        engine.setMasterVolume(project.masterVolume);
        engine.setMasterTrimDb(project.masterAiTrimDb);
        deviceChain.prepareForEngineRebuild();
        engine.rebuild(project);
        arrangement.setProject(&project);
        arrangement.setSelectedTrack(selectedTrack, false);
        inspector.setProject(&project);
        inspector.setSelectedTrack(selectedTrack);
        deviceChain.setMasterMode(false);
        deviceChain.setProject(&project, selectedTrack);
        clipEditor.setTarget(&project, arrangement.getSelectedClipTrack(), arrangement.getSelectedClipId());
        live.setProject(&project);
        live.refreshFromProject();
        refreshAiState();
        syncTransportUi();
        repaint();
    }

    void MainComponent::setView(bool goLive)
    {
        if (goLive == liveMode && isVisible() && live.isVisible() == goLive) { /* 仍同步一次状态 */ }
        const bool switching = (goLive != liveMode);
        liveMode = goLive;
        if (loaded && switching)
        {
            if (goLive) engine.stopAllSessionClips();
            else engine.resetSessionToArrangement();
        }
        midi.setLiveViewActive(goLive);
        arrangement.setVisible(!goLive);
        clipEditor.setVisible(!goLive);
        inspector.setVisible(!goLive);
        deviceChain.setVisible(!goLive);
        live.setVisible(goLive);
        arrViewBtn.setToggleState(!goLive, juce::dontSendNotification);
        liveViewBtn.setToggleState(goLive, juce::dontSendNotification);
        if (goLive)
        {
            live.setSelectedTrack(arrangement.getSelectedTrack());
            live.setSessionTrackOffset(midi.getTrackOffset());
            live.refreshFromProject();
        }
        resized();
        repaint();
    }

    void MainComponent::setStatus(const juce::String& s)
    {
        statusText = s;
        repaint(0, getHeight() - kStatusH, getWidth(), kStatusH);
    }

    void MainComponent::scheduleEngineRebuild()
    {
        rebuildDueMs = juce::Time::getMillisecondCounterHiRes() + 160.0;
    }

    void MainComponent::rebuildEngineNow()
    {
        rebuildDueMs = -1.0;
        if (!loaded) return;
        rebuildEngineSafe();
    }

    void MainComponent::resized()
    {
        const int w = getWidth(), h = getHeight();
        int x = 166;
        projectBtn.setBounds(x, 13, 68, 30); x += 74;
        saveBtn.setBounds(x, 13, 46, 30); x += 56;
        x += 8;
        arrViewBtn.setBounds(x, 13, 72, 30); x += 78;
        liveViewBtn.setBounds(x, 13, 72, 30); x += 82;
        playBtn.setBounds(x, 13, 72, 30); x += 78;
        stopBtn.setBounds(x, 13, 54, 30); x += 60;
        recBtn.setBounds(x, 13, 58, 30); x += 64;
        loopBtn.setBounds(x, 13, 46, 30); x += 52;
        bpmLabel.setBounds(x, 15, 86, 26);

        // 第二行操作栏
        int ax = 12;
        const int ay = 60, ah = 28, gap = 6;
        importBtn.setBounds(ax, ay, 86, ah); ax += 86 + gap;
        generateBtn.setBounds(ax, ay, 78, ah); ax += 78 + gap;
        splitBtn.setBounds(ax, ay, 86, ah); ax += 86 + gap;
        transcribeBtn.setBounds(ax, ay, 78, ah); ax += 78 + gap;
        pluginsBtn.setBounds(ax, ay, 86, ah); ax += 86 + gap;
        midiBtn.setBounds(ax, ay, 94, ah); ax += 94 + gap;
        exportBtn.setBounds(ax, ay, 54, ah); ax += 54 + gap;
        audioBtn.setBounds(ax, ay, 76, ah); ax += 76 + gap;
        djRemixBtn.setBounds(ax, ay, 90, ah); ax += 90 + gap;
        aiLogBtn.setBounds(ax, ay, 72, ah); ax += 72 + gap;
        stageModeBtn.setBounds(ax, ay, 90, ah);

        const int contentY = kTopH;
        const int contentH = juce::jmax(10, h - kTopH - kStatusH);
        if (liveMode)
        {
            live.setBounds(0, contentY, w, contentH);
        }
        else
        {
            const int arrW = juce::jmax(100, w - kInspectorW);
            inspector.setBounds(w - kInspectorW, contentY, kInspectorW, contentH);
            const int deviceH = juce::jlimit(190, 236, contentH * 29 / 100);
            const int editorH = juce::jlimit(190, 220, contentH * 27 / 100);
            const int arrH = juce::jmax(140, contentH - deviceH - editorH);
            arrangement.setBounds(0, contentY, arrW, arrH);
            deviceChain.setBounds(0, contentY + arrH, arrW, deviceH);
            clipEditor.setBounds(0, contentY + arrH + deviceH, arrW, juce::jmax(120, contentH - arrH - deviceH));
        }
        loadingOverlay.setBounds(0, 0, w, h);
    }

    LoadingOverlay::LoadingOverlay()
    {
        setOpaque(true);
        setInterceptsMouseClicks(true, true);
    }

    void LoadingOverlay::setState(const juce::String& t, const juce::String& sub, const juce::StringArray& st, int cur)
    {
        title = t;
        subtitle = sub;
        steps = st;
        current = cur;
        repaint();
    }

    void LoadingOverlay::paint(juce::Graphics& g)
    {
        g.fillAll(bg());
        const int w = getWidth(), h = getHeight();
        // 背景网格线条，弱对比营造专业工作站启动界面
        g.setColour(stroke().withAlpha(0.18f));
        for (int x = 0; x < w; x += 48) g.drawVerticalLine(x, 0.0f, (float)h);
        for (int y = 0; y < h; y += 48) g.drawHorizontalLine(y, 0.0f, (float)w);

        const int cardW = 600;
        const int rows = juce::jmax(1, steps.size());
        const int cardH = 244 + rows * 32;
        auto card = juce::Rectangle<int>((w - cardW) / 2, (h - cardH) / 2, cardW, cardH);
        g.setColour(panel());
        g.fillRoundedRectangle(card.toFloat(), 6.0f);
        g.setColour(stroke());
        g.drawRoundedRectangle(card.toFloat().reduced(0.5f), 6.0f, 1.0f);

        auto inner = card.reduced(34, 28);
        // 品牌线形波形标
        auto mark = juce::Rectangle<int>(inner.getX(), inner.getY(), 34, 34);
        g.setColour(accent().withAlpha(0.75f));
        g.drawRoundedRectangle(mark.toFloat(), 5.0f, 1.4f);
        const float hs[5] = { 8.0f, 16.0f, 24.0f, 14.0f, 9.0f };
        for (int i = 0; i < 5; ++i)
        {
            const float bx = (float)mark.getX() + 8.0f + i * 4.6f;
            const float bh = hs[i];
            g.setColour(accent());
            g.fillRoundedRectangle(bx, (float)mark.getCentreY() - bh * 0.5f, 2.2f, bh, 1.1f);
        }
        g.setColour(text());
        g.setFont(font(19.0f, true));
        g.drawText(title, inner.getX() + 48, inner.getY() - 2, inner.getWidth() - 48, 24, juce::Justification::centredLeft, false);
        g.setColour(dim());
        g.setFont(font(10.5f));
        g.drawText(subtitle, inner.getX() + 48, inner.getY() + 20, inner.getWidth() - 48, 16, juce::Justification::centredLeft, true);

        // 进度条
        auto bar = juce::Rectangle<float>((float)inner.getX(), (float)inner.getY() + 58.0f, (float)inner.getWidth(), 3.0f);
        g.setColour(panel3());
        g.fillRoundedRectangle(bar, 1.5f);
        const float frac = juce::jlimit(0.0f, 1.0f, ((float)current + 0.65f) / (float)rows);
        g.setColour(accent());
        g.fillRoundedRectangle(bar.withWidth(bar.getWidth() * frac), 1.5f);

        // 步骤列表
        int y = inner.getY() + 82;
        for (int i = 0; i < steps.size(); ++i)
        {
            const bool done = i < current;
            const bool active = i == current;
            auto dot = juce::Rectangle<float>((float)inner.getX(), (float)y + 4.0f, 14.0f, 14.0f);
            if (done)
            {
                g.setColour(green().withAlpha(0.85f));
                g.fillEllipse(dot);
                g.setColour(bg());
                g.drawLine(dot.getX() + 3.5f, dot.getCentreY(), dot.getX() + 6.0f, dot.getBottom() - 4.0f, 1.6f);
                g.drawLine(dot.getX() + 6.0f, dot.getBottom() - 4.0f, dot.getRight() - 3.2f, dot.getY() + 4.2f, 1.6f);
            }
            else if (active)
            {
                g.setColour(accent());
                g.drawEllipse(dot.reduced(1.0f), 1.8f);
                g.fillEllipse(dot.reduced(4.5f));
            }
            else
            {
                g.setColour(dim2());
                g.drawEllipse(dot.reduced(1.0f), 1.2f);
            }
            g.setColour(done ? dim() : (active ? text() : dim2()));
            g.setFont(font(active ? 12.0f : 11.5f, active));
            g.drawText(steps[i], inner.getX() + 26, y, inner.getWidth() - 26, 22, juce::Justification::centredLeft, true);
            y += 32;
        }
    }

    void MainComponent::paint(juce::Graphics& g)
    {
        const int w = getWidth(), h = getHeight();
        g.fillAll(bg());
        // 顶栏：中性石墨双层工具栏
        g.setColour(panel());
        g.fillRect(0, 0, w, 56);
        g.setColour(panel().darker(0.16f));
        g.fillRect(0, 56, w, kTopH - 56);
        g.setColour(stroke());
        g.drawHorizontalLine(55, 0.0f, (float)w);
        g.drawHorizontalLine(kTopH - 1, 0.0f, (float)w);

        // 品牌标：线形波形块，无卡通渐变（严格裁剪在「文件」按钮左侧，避免副标题与按钮文字重叠造成重影）
        {
            juce::Graphics::ScopedSaveState saved(g);
            g.reduceClipRegion(0, 0, 160, 56);
            auto mark = juce::Rectangle<float>(14.0f, 13.0f, 30.0f, 30.0f);
            g.setColour(panel2());
            g.fillRoundedRectangle(mark, 4.0f);
            g.setColour(accent().withAlpha(0.8f));
            g.drawRoundedRectangle(mark.reduced(0.5f), 4.0f, 1.2f);
            const float hs[5] = { 7.0f, 14.0f, 20.0f, 12.0f, 8.0f };
            for (int i = 0; i < 5; ++i)
            {
                const float bx = mark.getX() + 6.6f + i * 4.0f;
                g.setColour(i == 2 ? text() : accent());
                g.fillRoundedRectangle(bx, mark.getCentreY() - hs[i] * 0.5f, 2.0f, hs[i], 1.0f);
            }
            g.setColour(text());
            g.setFont(font(15.0f, true));
            g.drawText("声澜", 53, 8, 100, 22, juce::Justification::centredLeft, false);
            g.setColour(dim());
            g.setFont(font(9.0f, true));
            g.drawFittedText("STUDIO · v" + juce::String(sl::kAppVersion), 53, 29, 102, 14, juce::Justification::centredLeft, 1);
        }

        // 右侧：位置 + 主输出电平
        const bool hasTe = loaded;
        const double posBeats = hasTe ? lastTelemetry.positionBeats : 0.0;
        const double bpm = juce::jmax(20.0, project.bpm);
        const double barLen = sl::barLengthBeats(project.timeSigNum, project.timeSigDen);
        const int bar = (int)std::floor(posBeats / barLen) + 1;
        const double beatInBar = posBeats - (bar - 1) * barLen;
        const int beatInt = (int)std::floor(beatInBar) + 1;
        const int sub = (int)((beatInBar - std::floor(beatInBar)) * 100.0);
        const int meterX = w - 170;
        g.setColour(text());
        g.setFont(monoFont(12.0f));
        g.drawText("小节 " + juce::String(bar).paddedLeft('0', 3) + " · 拍 " + juce::String(beatInt).paddedLeft('0', 2) + "." + juce::String(sub).paddedLeft('0', 2),
                   860, 8, meterX - 870, 18, juce::Justification::centredRight, false);
        g.setColour(dim());
        g.setFont(monoFont(10.0f));
        g.drawText(fmtTime(posBeats * 60.0 / bpm) + "  ·  " + juce::String(bpm, 1) + " BPM",
                   860, 27, meterX - 870, 16, juce::Justification::centredRight, false);

        // 主输出电平
        auto dbToNorm = [](double db) { return (float)juce::jlimit(0.0, 1.0, (db + 60.0) / 66.0); };
        const double level = hasTe ? lastTelemetry.masterLevelDb : -90.0;
        const double peak = hasTe ? lastTelemetry.masterPeakDb : -90.0;
        const bool clip = hasTe && lastTelemetry.clipping;
        g.setColour(dim());
        g.setFont(font(9.5f, true));
        g.drawText("MASTER", meterX, 7, 76, 12, juce::Justification::centredLeft, false);
        g.setColour(clip ? red() : dim());
        g.setFont(monoFont(10.0f));
        g.drawText(juce::String(peak, 1) + " dB", meterX + 50, 7, 62, 12, juce::Justification::centredRight, false);
        for (int ch = 0; ch < 2; ++ch)
        {
            auto barR = juce::Rectangle<float>((float)meterX, 24.0f + ch * 11.0f, 146.0f, 7.0f);
            g.setColour(panel3());
            g.fillRoundedRectangle(barR, 3.0f);
            const float n = dbToNorm(level);
            if (n > 0.004f)
            {
                auto fill = barR.withWidth(barR.getWidth() * n);
                juce::ColourGradient grad(green(), barR.getX(), barR.getY(), red(), barR.getRight(), barR.getY(), false);
                grad.addColour(0.72, amber());
                g.setGradientFill(grad);
                g.fillRoundedRectangle(fill, 3.0f);
            }
            const float pxn = dbToNorm(peak);
            if (peak > -60.0)
            {
                g.setColour(peak > -1.0 ? red() : juce::Colours::white.withAlpha(0.9f));
                g.fillRect(barR.getX() + barR.getWidth() * pxn - 1.0f, barR.getY() - 1.0f, 2.0f, barR.getHeight() + 2.0f);
            }
        }
        g.setColour(dim2());
        g.setFont(monoFont(9.0f));
        const auto backend = engine.getCurrentDeviceTypeName();
        g.drawText((backend.isNotEmpty() ? backend + " · " : juce::String()) + "CPU " + juce::String(hasTe ? lastTelemetry.cpuPercent : 0.0, 1) + "% · " + juce::String(hasTe ? lastTelemetry.sampleRate : 48000) + " Hz",
                   meterX, 42, 172, 12, juce::Justification::centredLeft, false);

        // 第二行右侧提示
        g.setColour(dim2());
        g.setFont(font(10.0f));
        g.drawText("本地 AI 分轨 / 转 MIDI  ·  底部设备链插件编辑  ·  编曲 / 现场双视图", w - 460, 56, 448, kTopH - 56 - 2, juce::Justification::centredRight, 1);

        // 状态栏
        auto sr = juce::Rectangle<int>(0, h - kStatusH, w, kStatusH);
        g.setColour(panel().darker(0.15f));
        g.fillRect(sr);
        g.setColour(stroke());
        g.drawHorizontalLine(sr.getY(), 0.0f, (float)w);
        g.setColour(text().withAlpha(0.92f));
        g.setFont(font(11.0f));
        g.drawFittedText(statusText, 12, sr.getY(), w - 620, kStatusH, juce::Justification::centredLeft, 1);
        g.setColour(dim());
        g.setFont(monoFont(10.0f));
        g.drawFittedText(statusDetail, w - 600, sr.getY(), 588, kStatusH, juce::Justification::centredRight, 1);
    }

    bool MainComponent::keyPressed(const juce::KeyPress& key)
    {
        if (!loaded) return false;
        if (key == juce::KeyPress::spaceKey)
        {
            togglePlay();
            return true;
        }
        const auto mods = key.getModifiers();
        if (mods.isCommandDown() || mods.isCtrlDown())
        {
            const auto ch = juce::CharacterFunctions::toLowerCase((juce::juce_wchar)key.getKeyCode());
            if (ch == 's') { if (mods.isShiftDown()) saveProjectAs(); else saveProject(true); return true; }
            if (ch == 'o') { openProjectChooser(); return true; }
            if (ch == 'n') { startNewProjectLoad(); return true; }
            if (ch == 'e') { openExportDialog(); return true; }
        }
        return false;
    }

    void MainComponent::togglePlay()
    {
        if (!loaded) return;
        engine.togglePlay();
        syncTransportUi();
        setStatus(engine.isPlaying() ? "播放中" : "已暂停");
        repaint(0, 0, getWidth(), kTopH);
    }

    void MainComponent::stopTransport()
    {
        if (!loaded) return;
        if (engine.isRecording()) captureRecording();
        engine.setRecording(false);
        engine.stopPlayback();
        if (liveMode) engine.stopAllSessionClips();
        else engine.resetSessionToArrangement();
        arrangement.setPlayhead(0.0, false);
        syncTransportUi();
        setStatus("已停止并回到开头");
        repaint(0, 0, getWidth(), kTopH);
    }

    void MainComponent::toggleRecord()
    {
        if (!loaded) return;
        if (engine.isRecording())
        {
            captureRecording();
            engine.setRecording(false);
            syncTransportUi();
            setStatus("MIDI 录制已停止");
            return;
        }
        int armedIdx = -1;
        for (int i = 0; i < (int)project.tracks.size(); ++i)
            if (project.tracks[(size_t)i].armed && project.tracks[(size_t)i].kind == "midi") { armedIdx = i; break; }
        if (armedIdx < 0)
        {
            setStatus("请先点击一条 MIDI 轨轨道头右侧的「MIDI IN」区域，把它设为录音臂（ARM）");
            return;
        }
        engine.clearRecordedNotes();
        engine.setRecording(true);
        if (!engine.isPlaying()) engine.setPlaying(true);
        syncTransportUi();
        setStatus("开始 MIDI 录制 → 「" + project.tracks[(size_t)armedIdx].name + "」：在 USB MIDI 键盘 / 打击垫上演奏，再按「停止」结束");
    }

    void MainComponent::captureRecording()
    {
        auto notes = engine.takeRecordedNotes();
        if (notes.empty()) return;
        int ti = -1;
        for (int i = 0; i < (int)project.tracks.size(); ++i)
            if (project.tracks[(size_t)i].armed && project.tracks[(size_t)i].kind == "midi") { ti = i; break; }
        if (ti < 0)
        {
            setStatus("录制到 " + juce::String((int)notes.size()) + " 个音符，但没有已 ARM 的 MIDI 轨，未写入");
            return;
        }
        auto& tr = project.tracks[(size_t)ti];
        double minStart = notes.front().startBeats, maxEnd = 0.0;
        for (auto& n : notes) { minStart = juce::jmin(minStart, n.startBeats); maxEnd = juce::jmax(maxEnd, n.startBeats + n.durationBeats); }
        const double barLen = sl::barLengthBeats(project.timeSigNum, project.timeSigDen);
        const double clipStart = juce::jmax(0.0, std::floor(minStart / barLen) * barLen);
        Clip c;
        c.id = newId("clip");
        c.kind = "midi";
        c.name = "MIDI 录制";
        c.startBeats = clipStart;
        c.offsetSec = 0.0;
        c.durationSec = 0.0;
        c.lengthBeats = juce::jmax(barLen, std::ceil((maxEnd - clipStart + 0.25) / barLen) * barLen);
        for (auto& n : notes)
        {
            MidiNote m = n;
            m.startBeats = juce::jmax(0.0, n.startBeats - clipStart);
            c.notes.push_back(m);
        }
        tr.clips.push_back(c);
        const auto cid = c.id;
        selectedTrack = ti;
        refreshAllAfterTrackListChange();
        arrangement.setSelectedClip(ti, cid, true);
        inspector.setSelectedTrack(ti);
        clipEditor.setTarget(&project, ti, cid);
        markDirty();
        setStatus("录制完成：" + juce::String((int)notes.size()) + " 个音符已写入「" + tr.name + "」，可在钢琴卷帘修改");
    }

    void MainComponent::toggleLoop()
    {
        if (!loaded) return;
        project.loopEnabled = !project.loopEnabled;
        if (project.loopEndBeats <= project.loopStartBeats) { project.loopStartBeats = 0.0; project.loopEndBeats = 16.0; }
        engine.setLoopRange(project.loopStartBeats, project.loopEndBeats);
        engine.setLoopEnabled(project.loopEnabled);
        loopBtn.setToggleState(project.loopEnabled, juce::dontSendNotification);
        markDirty();
        setStatus(project.loopEnabled ? "循环播放开启（当前循环区间 1–" + juce::String(int(project.loopEndBeats)) + " 拍）" : "循环播放关闭");
        arrangement.repaint();
    }

    void MainComponent::doImportAudio(const juce::File& file)
    {
        if (!loaded) return;
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        Asset asset;
        setStatus("正在导入音频：" + file.getFileName() + " …");
        if (!store.importAudioFile(file, asset, fm))
        {
            setStatus("导入失败：无法解析音频文件 " + file.getFileName());
            return;
        }
        project.assets[asset.id] = asset;
        Track t;
        t.id = newId("track");
        t.name = asset.name;
        t.kind = "audio";
        t.role = "import";
        t.color = defaultColorForRole("import");
        Clip c;
        c.id = newId("clip");
        c.kind = "audio";
        c.name = asset.name;
        c.assetId = asset.id;
        c.startBeats = 0.0;
        c.offsetSec = 0.0;
        c.durationSec = asset.durationSec;
        c.lengthBeats = juce::jmax(0.25, asset.durationSec / (60.0 / juce::jmax(20.0, project.bpm)));
        t.clips.push_back(c);
        project.tracks.push_back(t);
        selectedTrack = (int)project.tracks.size() - 1;
        refreshAllAfterTrackListChange();
        arrangement.setSelectedClip(selectedTrack, c.id, true);
        inspector.setSelectedTrack(selectedTrack);
        clipEditor.setTarget(&project, selectedTrack, c.id);
        markDirty();
        saveProject(false);
        setStatus("已导入音频「" + asset.name + "」· " + juce::String(asset.durationSec, 1) + " 秒 · 可用「智能拆轨」或「转 MIDI」继续处理");
    }

    void MainComponent::doImportAls(const juce::File& file)
    {
        if (!loaded) return;
        setStatus("正在解析 Ableton Live 工程：" + file.getFileName() + " …（大工程与采样导入可能需要几秒）");
        Project imported;
        AlsImportStats stats;
        juce::String err;
        if (!importAlsFile(file, store, imported, stats, &err))
        {
            setStatus("ALS 导入失败：" + (err.isNotEmpty() ? err : juce::String("未知错误")));
            if (!suppressImportAlerts)
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
                    "无法导入 .als 工程", err.isNotEmpty() ? err : juce::String("未知错误"));
            return;
        }
        imported.id = newId("p");
        auto baseName = file.getFileNameWithoutExtension();
        if (baseName.isNotEmpty()) imported.name = baseName;

        juce::String summary = "已导入 Live 工程「" + imported.name + "」：" +
            juce::String(stats.tracks) + " 轨（MIDI " + juce::String(stats.midiTracks) + " / 音频 " + juce::String(stats.audioTracks) + "）· " +
            "MIDI " + juce::String(stats.midiClips) + " 片段 / " + juce::String(stats.notes) + " 音符 · " +
            "音频 " + juce::String(stats.audioClips) + " 片段";
        if (stats.audioAssets > 0) summary += " · 采样素材 " + juce::String(stats.audioAssets) + " 个";
        if (stats.sessionClips > 0) summary += " · Session 片段 " + juce::String(stats.sessionClips) + " 个";
        if (stats.missingSamples > 0) summary += " · 缺失采样 " + juce::String(stats.missingSamples) + " 个";
        if (stats.devicesMapped > 0) summary += " · 设备映射 " + juce::String(stats.devicesMapped) + " 个";
        if (stats.devicesPlaceholder > 0) summary += " · 占位设备 " + juce::String(stats.devicesPlaceholder) + " 个";

        projectFile = {};
        applyLoadedProject(imported, imported.id, summary);

        // 自动选中并打开第一个含片段的轨道，方便立刻检查/编辑 MIDI
        for (int ti = 0; ti < (int)project.tracks.size(); ++ti)
        {
            if (!project.tracks[(size_t)ti].clips.empty())
            {
                const auto cid = project.tracks[(size_t)ti].clips.front().id;
                selectedTrack = ti;
                arrangement.setSelectedTrack(ti, true);
                arrangement.setSelectedClip(ti, cid, true);
                inspector.setSelectedTrack(ti);
                deviceChain.setProject(&project, ti);
                clipEditor.setTarget(&project, ti, cid);
                break;
            }
        }
        projectDirty = true; // 导入后是尚未保存的独立工程，需通过「文件 → 保存」选择任意位置
        updateWindowTitle();
        setStatus(summary);

        if (!suppressImportAlerts && !stats.warnings.isEmpty())
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon,
                "Ableton Live 工程已导入",
                summary + "\n\n提示：\n• " + stats.warnings.joinIntoString("\n• "));
    }

    bool sl::ui::MainComponent::runAlsImportSmoke(const juce::File& file, juce::String& report)
    {
        suppressImportAlerts = true;
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        doImportAls(file);
        const double ms = juce::Time::getMillisecondCounterHiRes() - t0;
        int clipCount = 0, noteCount = 0;
        for (auto& t : project.tracks)
        {
            clipCount += (int)t.clips.size();
            for (auto& c : t.clips) noteCount += (int)c.notes.size();
        }
        const auto legacyFile = store.projectFile(project.id);
        const bool hasSelection = selectedTrack >= 0 && selectedTrack < (int)project.tracks.size()
                                  && !project.tracks[(size_t)selectedTrack].clips.empty();
        report = "importMs=" + juce::String(ms, 1)
                 + "\nproject=" + project.name
                 + "\nprojectId=" + project.id
                 + "\ntracks=" + juce::String((int)project.tracks.size())
                 + "\nclips=" + juce::String(clipCount)
                 + "\nnotes=" + juce::String(noteCount)
                 + "\nselectedTrack=" + juce::String(selectedTrack)
                 + "\nselectionHasClip=" + (hasSelection ? "1" : "0")
                 + "\ndirty=" + (projectDirty ? "1" : "0")
                 + "\nprojectFileEmpty=" + (projectFile.getFullPathName().isEmpty() ? "1" : "0")
                 + "\nlegacyFileExists=" + (legacyFile.existsAsFile() ? "1" : "0")
                 + "\nstatus=" + statusText;
        suppressImportAlerts = false;
        return loaded && statusText.startsWith("已导入 Live 工程") && !project.tracks.empty() && hasSelection && projectDirty && projectFile.getFullPathName().isEmpty();
    }

    bool sl::ui::MainComponent::selectFirstWarpClipForSmoke()
    {
        for (int t = 0; t < (int)project.tracks.size(); ++t)
            for (auto& c : project.tracks[(size_t)t].clips)
                if (c.kind == "audio" && c.warpEnabled)
                {
                    selectedTrack = t;
                    arrangement.setSelectedTrack(t, true);
                    arrangement.setSelectedClip(t, c.id, true);
                    inspector.setSelectedTrack(t);
                    deviceChain.setProject(&project, t);
                    clipEditor.setTarget(&project, t, c.id);
                    return true;
                }
        return false;
    }

    bool sl::ui::MainComponent::runWarpUiSmoke(const juce::File& file, const juce::File& saveDir, juce::String& report)
    {
        saveDir.createDirectory();
        juce::String importReport;
        const bool importOk = runAlsImportSmoke(file, importReport);
        if (!importOk) { report = "importOk=0\n" + importReport; return false; }

        int ti = -1, ci = -1;
        for (int t = 0; t < (int)project.tracks.size() && ti < 0; ++t)
            for (int c = 0; c < (int)project.tracks[(size_t)t].clips.size(); ++c)
            {
                const auto& cl = project.tracks[(size_t)t].clips[(size_t)c];
                if (cl.kind == "audio" && cl.warpEnabled)
                {
                    ti = t; ci = c; break;
                }
            }
        if (ti < 0 || ci < 0)
        {
            report = "warpClipFound=0\n" + importReport;
            return false;
        }
        const auto& cl0 = project.tracks[(size_t)ti].clips[(size_t)ci];
        const auto cid = cl0.id;
        const int markersBefore = (int)cl0.warpMarkers.size();
        selectedTrack = ti;
        arrangement.setSelectedTrack(ti, true);
        arrangement.setSelectedClip(ti, cid, true);
        inspector.setSelectedTrack(ti);
        deviceChain.setProject(&project, ti);
        clipEditor.setTarget(&project, ti, cid);

        juce::String interaction = clipEditor.runWarpInteractionSmoke();
        const bool interactionOk = interaction.contains("RESULT=PASS");

        // 保存为 .aistudio 并重开，确认 Warp 状态/标记数量持久化
        const auto outFile = saveDir.getChildFile("warp_ui_smoke.aistudio");
        outFile.deleteFile();
        const bool saveOk = saveProjectToFile(outFile, false);
        const bool reopenOk = loadProjectFile(outFile);
        bool persistOk = false;
        if (reopenOk)
        {
            for (auto& t : project.tracks)
                for (auto& c : t.clips)
                    if (c.id == cid)
                        persistOk = c.kind == "audio" && c.warpEnabled && (int)c.warpMarkers.size() == 2;
        }

        // 重新载入原 ALS 后导出 ALS，确认导出器保留 Warp 标记
        juce::String reReport;
        runAlsImportSmoke(file, reReport);
        ti = -1; ci = -1;
        for (int t = 0; t < (int)project.tracks.size() && ti < 0; ++t)
            for (int c = 0; c < (int)project.tracks[(size_t)t].clips.size(); ++c)
                if (project.tracks[(size_t)t].clips[(size_t)c].kind == "audio"
                    && project.tracks[(size_t)t].clips[(size_t)c].warpEnabled)
                { ti = t; ci = c; break; }
        bool exportOk = false;
        juce::String exportErr;
        if (ti >= 0 && ci >= 0)
        {
            const juce::File resDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                .getParentDirectory().getChildFile("Resources");
            const juce::File alsOut = saveDir.getChildFile("warp_ui_smoke_export.als");
            alsOut.deleteFile();
            sl::AlsExportStats st;
            exportOk = sl::exportAlsFile(alsOut, project, store, resDir, st, &exportErr);
        }

        report = "warpClipFound=1\nmarkersBefore=" + juce::String(markersBefore)
                 + "\n" + interaction
                 + "\nsaveOk=" + juce::String(saveOk ? "1" : "0")
                 + "\nreopenOk=" + juce::String(reopenOk ? "1" : "0")
                 + "\npersistOk=" + juce::String(persistOk ? "1" : "0")
                 + "\nalsExportOk=" + juce::String(exportOk ? "1" : "0")
                 + (exportErr.isNotEmpty() ? ("\nalsExportErr=" + exportErr) : juce::String())
                 + "\nRESULT=" + (interactionOk && saveOk && reopenOk && persistOk && exportOk ? "PASS" : "FAIL");
        return interactionOk && saveOk && reopenOk && persistOk && exportOk;
    }

    bool sl::ui::MainComponent::runProjectFlowSmoke(const juce::File& dir, juce::String& report)
    {
        dir.createDirectory();
        auto old = dir.getChildFile("flow_smoke.aistudio");
        old.deleteFile();

        // 模拟当前已有已保存工程，再执行「新建工程」分步加载
        projectFile = dir.getChildFile("previous_project.aistudio");
        projectDirty = true;
        startNewProjectLoad();
        const bool overlayActive = loadingActive && loadingOverlay.isVisible();
        int ticks = 0;
        while (loadingActive && ticks < 40)
        {
            loadingNextMs = 0.0;
            advanceLoading();
            ++ticks;
        }
        const bool newOk = loaded && !loadingActive && !loadingOverlay.isVisible()
                           && projectFile.getFullPathName().isEmpty()
                           && project.tracks.size() == 4 && !projectDirty;
        const bool newFileEmpty = projectFile.getFullPathName().isEmpty();

        // 写入一个 MIDI 片段与内置效果器，模拟编辑后保存
        bool edited = false;
        if (!project.tracks.empty())
        {
            auto& t = project.tracks[0];
            t.name = "流程测试轨";
            Clip c;
            c.id = newId("c"); c.kind = "midi"; c.name = "流程测试片段";
            c.lengthBeats = 4.0; c.notes = { { 60, 0.0, 1.0, 90 }, { 64, 1.0, 1.0, 92 }, { 67, 2.0, 2.0, 95 } };
            t.clips.push_back(c);
            EffectSlot fx;
            fx.id = newId("fx"); fx.type = "eq"; fx.params = FxDefaults::forType("eq");
            t.inserts.push_back(fx);
            markDirty();
            edited = true;
        }
        const bool dirtyBeforeSave = projectDirty;
        const auto outFile = dir.getChildFile("flow_smoke.aistudio");
        const bool saveAsOk = saveProjectToFile(outFile, false);
        const bool afterSaveAs = saveAsOk && outFile.existsAsFile() && projectFile == outFile
                                 && project.name == "flow_smoke" && !projectDirty && project.tracks.size() == 4;

        // 修改后通过已有 projectFile 直接保存
        bool saveAgain = false;
        bool dirtyAgain = false;
        if (!project.tracks.empty())
        {
            project.tracks[0].volume = 0.55;
            markDirty();
            dirtyAgain = projectDirty;
            saveAgain = saveProject(false) && !projectDirty;
        }

        // 重新从 .aistudio 打开
        const bool reopenOk = loadProjectFile(outFile);
        int noteCount = 0, fxCount = 0;
        double vol = -1.0;
        if (reopenOk && !project.tracks.empty())
        {
            vol = project.tracks[0].volume;
            fxCount = (int)project.tracks[0].inserts.size();
            for (auto& t : project.tracks) for (auto& c : t.clips) noteCount += (int)c.notes.size();
        }
        const bool roundOk = reopenOk && noteCount == 3 && fxCount == 1 && std::abs(vol - 0.55) < 1.0e-4
                             && projectFile == outFile && !projectDirty && project.tracks.size() == 4;

        report = "overlayActive=" + juce::String(overlayActive ? "1" : "0")
                 + "\nloadingTicks=" + juce::String(ticks)
                 + "\nnewProjectOk=" + juce::String(newOk ? "1" : "0")
                 + "\noverlayHiddenAfter=" + juce::String(loadingOverlay.isVisible() ? "0" : "1")
                 + "\nnewTracks=" + juce::String((int)project.tracks.size())
                 + "\nnewProjectFileEmpty=" + juce::String(newFileEmpty ? "1" : "0")
                 + "\nedited=" + juce::String(edited ? "1" : "0")
                 + "\ndirtyBeforeSave=" + juce::String(dirtyBeforeSave ? "1" : "0")
                 + "\nsaveAsOk=" + juce::String(saveAsOk ? "1" : "0")
                 + "\nafterSaveAs=" + juce::String(afterSaveAs ? "1" : "0")
                 + "\nsaveFile=" + projectFile.getFullPathName() + " size=" + juce::String(outFile.getSize())
                 + "\nprojectName=" + project.name
                 + "\ndirtyAgain=" + juce::String(dirtyAgain ? "1" : "0")
                 + "\nsaveAgain=" + juce::String(saveAgain ? "1" : "0")
                 + "\nreopenOk=" + juce::String(reopenOk ? "1" : "0")
                 + "\nroundNotes=" + juce::String(noteCount) + " fx=" + juce::String(fxCount) + " vol=" + juce::String(vol, 2)
                 + "\nroundOk=" + juce::String(roundOk ? "1" : "0")
                 + "\nstatus=" + statusText;
        return newOk && overlayActive && edited && dirtyBeforeSave && saveAsOk && afterSaveAs && dirtyAgain && saveAgain && roundOk;
    }

    bool sl::ui::MainComponent::runDeviceChainSmoke(const juce::String& smallPluginName, const juce::String& largePluginName, juce::String& report)
    {
        juce::StringArray lines;
        project = makeEmptyProject();
        loaded = true;
        selectedTrack = 0;
        arrangement.setProject(&project);
        inspector.setProject(&project);
        deviceChain.setMasterMode(false);
        deviceChain.setProject(&project, selectedTrack);
        engine.rebuild(project);
        lines.add("pluginHostTypes=" + juce::String(vst.getNumPlugins()));

        auto findDesc = [&](const juce::String& wanted, juce::PluginDescription& out) -> bool
        {
            for (int i = 0; i < vst.getNumPlugins(); ++i)
            {
                auto d = vst.getPlugin(i);
                if (d.name.equalsIgnoreCase(wanted) || d.name.containsIgnoreCase(wanted)) { out = d; return true; }
            }
            return false;
        };

        bool smallOk = false, largeOk = false;
        juce::PluginDescription smallDesc, largeDesc;
        const bool haveSmall = findDesc(smallPluginName, smallDesc);
        const bool haveLarge = findDesc(largePluginName, largeDesc);
        lines.add("smallFound=" + juce::String(haveSmall ? "1" : "0") + " name=" + smallDesc.name);
        lines.add("largeFound=" + juce::String(haveLarge ? "1" : "0") + " name=" + largeDesc.name);

        if (haveSmall)
        {
            addVstPlugin(smallDesc, false);
            const auto trackId = project.tracks[0].id;
            const int idx = (int)project.tracks[0].inserts.size() - 1;
            auto* plugin = engine.getFxPlugin(trackId, idx, false);
            const bool loadedPlugin = plugin != nullptr;
            const bool embedded = deviceChain.isEditorEmbedded();
            const bool externalBefore = plugin != nullptr && vst.isEditorOpenExternally(plugin);
            const auto hintBefore = deviceChain.getEditorHint();
            bool externalAfter = false;
            bool embeddedAfterForce = true;
            if (plugin != nullptr)
            {
                deviceChain.openActiveInWindow();
                externalAfter = vst.isEditorOpenExternally(plugin);
                embeddedAfterForce = deviceChain.isEditorEmbedded();
            }
            lines.add("smallLoaded=" + juce::String(loadedPlugin ? "1" : "0")
                      + " embedded=" + juce::String(embedded ? "1" : "0")
                      + " externalBefore=" + juce::String(externalBefore ? "1" : "0")
                      + " forceExternal=" + juce::String(externalAfter ? "1" : "0")
                      + " embeddedAfterForce=" + juce::String(embeddedAfterForce ? "1" : "0")
                      + " hint=" + hintBefore);
            smallOk = loadedPlugin && embedded && !externalBefore && externalAfter && !embeddedAfterForce;
        }
        if (haveLarge)
        {
            addVstPlugin(largeDesc, false);
            const auto trackId = project.tracks[0].id;
            const int idx = (int)project.tracks[0].inserts.size() - 1;
            auto* plugin = engine.getFxPlugin(trackId, idx, false);
            const bool loadedPlugin = plugin != nullptr;
            const bool external = plugin != nullptr && vst.isEditorOpenExternally(plugin);
            const bool embedded = deviceChain.isEditorEmbedded();
            lines.add("largeLoaded=" + juce::String(loadedPlugin ? "1" : "0")
                      + " autoExternal=" + juce::String(external ? "1" : "0")
                      + " embedded=" + juce::String(embedded ? "1" : "0")
                      + " hint=" + deviceChain.getEditorHint());
            largeOk = loadedPlugin && external && !embedded;
        }
        vst.closeAllEditors();
        deviceChain.releaseEmbeddedEditor();
        lines.add(std::string(smallOk && largeOk ? "RESULT=PASS" : "RESULT=FAIL").c_str());
        report = lines.joinIntoString("\n");
        return smallOk && largeOk;
    }

    void MainComponent::openGenerator()
    {
        auto* d = new GeneratorDialog();
        d->onStatus = [this](const juce::String& s) { setStatus(s); };
        d->onDone = [this](ComposeResult r) { applyGenerated(std::move(r)); };
        showDialog(this, "AI 创作 · 本地五轨灵感生成", d, 580, 420);
    }

    void MainComponent::applyGenerated(ComposeResult res)
    {
        if (!res.ok || res.stems.empty()) return;
        bool hasContent = false;
        for (auto& t : project.tracks) if (!t.clips.empty()) hasContent = true;
        if (!hasContent)
        {
            project.tracks.clear();
            project.bpm = res.bpm;
            project.key = res.key;
            bpmLabel.setText(juce::String(project.bpm, 1) + " BPM", juce::dontSendNotification);
        }
        setStatus("正在写入 " + juce::String((int)res.stems.size()) + " 条生成分轨素材…");
        int firstNew = -1;
        const double secPerBeat = 60.0 / juce::jmax(20.0, project.bpm);
        for (auto& stem : res.stems)
        {
            Asset asset;
            const auto id = store.storeAudioBufferAsAsset(stem.buffer, res.sampleRate, stem.name, "ai", stem.role, asset);
            if (id.isEmpty()) continue;
            project.assets[asset.id] = asset;
            Track t;
            t.id = newId("track");
            t.name = stem.name;
            t.kind = "audio";
            t.role = stem.role;
            t.color = defaultColorForRole(stem.role);
            t.volume = 0.8;
            Clip c;
            c.id = newId("clip");
            c.kind = "audio";
            c.name = stem.name;
            c.assetId = asset.id;
            c.startBeats = 0.0;
            c.offsetSec = 0.0;
            c.durationSec = asset.durationSec;
            c.lengthBeats = juce::jmax(0.25, asset.durationSec / secPerBeat);
            t.clips.push_back(c);
            project.tracks.push_back(t);
            if (firstNew < 0) firstNew = (int)project.tracks.size() - 1;
        }
        if (firstNew < 0)
        {
            setStatus("生成的文件写入失败");
            return;
        }
        selectedTrack = firstNew;
        refreshAllAfterTrackListChange();
        const auto& tr = project.tracks[(size_t)firstNew];
        if (!tr.clips.empty())
        {
            arrangement.setSelectedClip(firstNew, tr.clips.front().id, true);
            clipEditor.setTarget(&project, firstNew, tr.clips.front().id);
        }
        inspector.setSelectedTrack(firstNew);
        markDirty();
        saveProject(false);
        setStatus("AI 创作完成：《" + res.title + "》· 风格 " + res.style + " · " + juce::String((int)res.stems.size()) + " 条分轨已加入，切换「现场混音」让 AI 自动混音");
    }

    void MainComponent::openSplitDialog()
    {
        auto* d = new SplitDialog(store, neural, project, selectedTrack);
        d->onStatus = [this](const juce::String& s) { setStatus(s); };
        d->onFinished = [this](SplitResult r) { applySplitResult(std::move(r)); };
        showDialog(this, "智能拆轨 · HT-Demucs 神经网络", d, 560, 330);
    }

    void MainComponent::applySplitResult(SplitResult res)
    {
        if (!res.ok || res.stems.empty()) return;
        if (res.sourceTrackIndex < 0 || res.sourceTrackIndex >= (int)project.tracks.size()) return;
        const int srcIdx = res.sourceTrackIndex;
        double startBeats = 0.0;
        for (auto& c : project.tracks[(size_t)srcIdx].clips)
            if (c.kind == "audio") { startBeats = c.startBeats; break; }
        setStatus("正在写入 " + juce::String((int)res.stems.size()) + " 条拆轨素材…");
        const double secPerBeat = 60.0 / juce::jmax(20.0, project.bpm);
        int firstNew = -1;
        for (auto& stem : res.stems)
        {
            Asset asset;
            const auto id = store.storeAudioBufferAsAsset(stem.buffer, stem.sampleRate, stem.name, "stem", stem.role, asset);
            if (id.isEmpty()) continue;
            project.assets[asset.id] = asset;
            Track t;
            t.id = newId("track");
            t.name = stem.name + " · 拆轨";
            t.kind = "audio";
            t.role = stem.role == "vocals" ? "vocal" : stem.role;
            t.color = defaultColorForRole(t.role);
            t.volume = 0.8;
            Clip c;
            c.id = newId("clip");
            c.kind = "audio";
            c.name = stem.name;
            c.assetId = asset.id;
            c.startBeats = startBeats;
            c.offsetSec = 0.0;
            c.durationSec = asset.durationSec;
            c.lengthBeats = juce::jmax(0.25, asset.durationSec / secPerBeat);
            t.clips.push_back(c);
            project.tracks.push_back(t);
            if (firstNew < 0) firstNew = (int)project.tracks.size() - 1;
        }
        if (firstNew < 0) { setStatus("拆轨素材写入失败"); return; }
        if (res.keepOriginal)
        {
            project.tracks[(size_t)srcIdx].muted = true;
        }
        else
        {
            project.tracks.erase(project.tracks.begin() + srcIdx);
            if (firstNew > srcIdx) --firstNew;
            firstNew = juce::jlimit(0, (int)project.tracks.size() - 1, firstNew);
        }
        selectedTrack = firstNew;
        refreshAllAfterTrackListChange();
        if (selectedTrack >= 0 && selectedTrack < (int)project.tracks.size() && !project.tracks[(size_t)selectedTrack].clips.empty())
        {
            const auto cid = project.tracks[(size_t)selectedTrack].clips.front().id;
            arrangement.setSelectedClip(selectedTrack, cid, true);
            clipEditor.setTarget(&project, selectedTrack, cid);
        }
        inspector.setSelectedTrack(selectedTrack);
        markDirty();
        saveProject(false);
        setStatus("智能拆轨完成：新增 " + juce::String((int)res.stems.size()) + " 条分轨（HT-Demucs）。选中某条分轨后点击「转 MIDI」可生成该乐器的 MIDI");
    }

    void MainComponent::openTranscribeDialog()
    {
        auto* d = new TranscribeDialog(store, neural, project, selectedTrack);
        d->onStatus = [this](const juce::String& s) { setStatus(s); };
        d->onFinished = [this](TranscribeResult r) { applyTranscribeResult(std::move(r)); };
        showDialog(this, "转 MIDI · Basic Pitch 神经网络", d, 560, 310);
    }

    void MainComponent::applyTranscribeResult(TranscribeResult res)
    {
        if (!res.ok || res.notes.empty()) return;
        const int srcIdx = res.sourceTrackIndex;
        double startBeats = 0.0, srcDur = 0.0;
        juce::String color = defaultColorForRole(res.role);
        if (srcIdx >= 0 && srcIdx < (int)project.tracks.size())
        {
            color = project.tracks[(size_t)srcIdx].color;
            for (auto& c : project.tracks[(size_t)srcIdx].clips)
                if (c.kind == "audio") { startBeats = c.startBeats; srcDur = c.durationSec; break; }
        }
        Track t;
        t.id = newId("track");
        t.name = res.trackName + " · MIDI";
        t.kind = "midi";
        juce::String midiRole = res.role;
        if (midiRole == "import" || midiRole.isEmpty()) midiRole = "lead";
        t.role = midiRole;
        t.color = color;
        t.volume = 0.8;
        Clip c;
        c.id = newId("clip");
        c.kind = "midi";
        c.name = "MIDI · " + res.trackName;
        c.startBeats = startBeats;
        c.offsetSec = 0.0;
        c.durationSec = srcDur;
        double maxEnd = 0.0;
        for (auto& n : res.notes) maxEnd = juce::jmax(maxEnd, n.startBeats + n.durationBeats);
        const double barLen = sl::barLengthBeats(project.timeSigNum, project.timeSigDen);
        const double durBeats = srcDur > 0.0 ? srcDur / (60.0 / juce::jmax(20.0, project.bpm)) : 0.0;
        c.lengthBeats = juce::jmax(4.0, std::ceil(juce::jmax(maxEnd, durBeats) / barLen) * barLen);
        c.notes = res.notes;
        t.clips.push_back(c);
        project.tracks.push_back(t);
        selectedTrack = (int)project.tracks.size() - 1;
        setView(false);
        refreshAllAfterTrackListChange();
        const auto cid = project.tracks[(size_t)selectedTrack].clips.front().id;
        arrangement.setSelectedClip(selectedTrack, cid, true);
        clipEditor.setTarget(&project, selectedTrack, cid);
        inspector.setSelectedTrack(selectedTrack);
        markDirty();
        saveProject(false);
        setStatus("转 MIDI 完成：「" + res.trackName + "」→ " + juce::String((int)res.notes.size()) + " 个音符，已在钢琴卷帘打开，可直接改音符重新编曲");
    }

    void MainComponent::openPluginBrowser(bool instrumentMode)
    {
        auto* p = new PluginBrowserPanel(vst);
        p->onStatus = [this](const juce::String& s) { setStatus(s); };
        p->onAdd = [this](const juce::PluginDescription& d, bool asInst) { addVstPlugin(d, asInst); };
        showDialog(this, instrumentMode ? "VST3 音色插件 / 乐器" : "VST3 插件浏览器（效果器 / 音色）", p, 780, 600);
    }

    void MainComponent::addVstPlugin(const juce::PluginDescription& desc, bool asInstrument)
    {
        if (!loaded) return;
        if (asInstrument)
        {
            if (selectedTrack < 0 || selectedTrack >= (int)project.tracks.size() || project.tracks[(size_t)selectedTrack].kind != "midi")
            {
                setStatus("请先在编曲视图选中一条 MIDI 轨，再添加音色插件（VSTi）");
                return;
            }
            auto& tr = project.tracks[(size_t)selectedTrack];
            const auto trId = tr.id;
            const auto trName = tr.name;
            EffectSlot s;
            s.id = newId("inst");
            s.type = "vst3i";
            s.pluginId = desc.createIdentifierString();
            s.pluginName = desc.name;
            s.pluginFormat = desc.pluginFormatName;
            const auto slotId = s.id;
            tr.instruments.clear();
            tr.instruments.push_back(s);
            rebuildEngineSafe();
            const bool okLoaded = engine.getFxPlugin(trId, 0, true) != nullptr;
            deviceChain.setMasterMode(false);
            deviceChain.setProject(&project, selectedTrack);
            if (okLoaded) deviceChain.openSlot(slotId, true, false);
            markDirty();
            setStatus(okLoaded ? ("已为「" + trName + "」加载音色插件：" + desc.name + " · 界面已映射到底部设备链或独立插件窗口")
                               : ("音色插件加载失败（可能不兼容 / 未授权）：" + desc.name));
            return;
        }
        EffectSlot s;
        s.id = newId("fx");
        s.type = "vst3";
        s.pluginId = desc.createIdentifierString();
        s.pluginName = desc.name;
        s.pluginFormat = desc.pluginFormatName;
        const auto slotId = s.id;
        juce::String targetId, targetName;
        int slotIdx = -1;
        if (pluginTargetMaster)
        {
            project.masterFx.push_back(s);
            slotIdx = (int)project.masterFx.size() - 1;
            targetId = "master";
            targetName = "主输出";
        }
        else
        {
            if (selectedTrack < 0 || selectedTrack >= (int)project.tracks.size())
            {
                setStatus("请先选择一个轨道，再添加效果插件");
                return;
            }
            auto& tr = project.tracks[(size_t)selectedTrack];
            tr.inserts.push_back(s);
            slotIdx = (int)tr.inserts.size() - 1;
            targetId = tr.id;
            targetName = tr.name;
        }
        pluginTargetMaster = pluginTargetMaster && targetId == "master";
        rebuildEngineSafe();
        const bool okLoaded = engine.getFxPlugin(targetId, slotIdx, false) != nullptr;
        if (targetId == "master")
        {
            deviceChain.setMasterMode(true);
            deviceChain.refresh();
        }
        else
        {
            deviceChain.setMasterMode(false);
            deviceChain.setProject(&project, selectedTrack);
        }
        if (okLoaded) deviceChain.openSlot(slotId, false, false);
        markDirty();
        pluginTargetMaster = false;
        setStatus(okLoaded ? ("已添加效果插件：" + desc.name + " → " + targetName + " · 界面已映射到底部设备链或独立插件窗口")
                           : ("插件加载失败（可能不兼容 / 需要壳插件宿主）：" + desc.name));
    }

    void MainComponent::openMidiPanel()
    {
        auto* p = new MidiPanel(midi, engine, [this] { return arrangement.getSelectedTrack(); });
        p->onStatus = [this](const juce::String& s) { setStatus(s); };
        showDialog(this, "MIDI 设备与实体控台", p, 680, 660);
    }

    void MainComponent::openExportDialog()
    {
        auto* d = new ExportDialog(store, engine, project);
        d->onStatus = [this](const juce::String& s) { setStatus(s); };
        showDialog(this, "导出 · 母带 / 分轨 / MIDI", d, 560, 360);
    }

    void MainComponent::openAudioSettings()
    {
        auto* d = new AudioSettingsPanel(engine);
        d->onStatus = [this](const juce::String& s) { setStatus(s); };
        showDialog(this, "音频设备设置", d, 560, 460);
    }

    void MainComponent::openDjRemixDialog()
    {
        if (!loaded)
        {
            setStatus("请先载入或新建一个工程，再使用 DJ Remix");
            return;
        }
        if (remixController && remixController->isRunning())
        {
            setStatus("DJ Remix 正在运行，请等待当前工作进程完成或取消");
            return;
        }
        auto* dlg = new RemixConfigDialog(store, project, selectedTrack);
        dlg->onStatus = [this](const juce::String& s) { setStatus(s); };
        dlg->onStart = [this](const RemixConfig& cfg)
        {
            if (!remixController)
                remixController = std::make_unique<RemixController>();
            remixController->onStatus = [this](const juce::String& s) { setStatus(s); };
            remixController->onCompleted = [this](const RemixJobResult& r)
            {
                if (!r.projectFile.existsAsFile())
                {
                    setStatus("DJ Remix 已完成，但未找到生成的工程文件：" + r.projectFile.getFullPathName());
                    return;
                }
                const bool ok = loadProjectFile(r.projectFile);
                if (ok)
                {
                    setStatus("DJ Remix 完成：" + r.title + " · " + juce::String(r.trackCount) + " 轨 / "
                              + juce::String(r.clipCount) + " Clip · " + juce::String(r.bpm, 2) + " BPM"
                              + (r.specialistUsed ? juce::String::fromUTF8(" · 专项大模型已分析段落与转场") : juce::String::fromUTF8(" · 规则引擎回退"))
                              + juce::String::fromUTF8(" · 已载入编曲视图，可人工微调并另存为 .aistudio"));
                    arrangement.repaint();
                }
                else
                {
                    setStatus("DJ Remix 工程已生成，但自动载入失败：" + r.projectFile.getFileName());
                }
            };
            remixController->onCancelled = [this]
            {
                setStatus("已取消 DJ Remix：独立工作进程已立即终止，当前工程未改动");
            };
            remixController->onFailed = [this](const juce::String& err)
            {
                setStatus("DJ Remix 未完成：" + err);
            };
            remixController->start(cfg, project, store, this, selectedTrack);
        };
        showDialog(this, "DJ Remix · AI 自动混音", dlg, 640, 596);
    }

    void MainComponent::openAiLogs()
    {
        auto* dlg = new RemixLogDialog(store);
        showDialog(this, "AI 操作日志 · DJ Remix", dlg, 840, 560);
    }

    void MainComponent::openStageMode()
    {
        if (!loaded)
        {
            setStatus("请先载入或新建一个工程，再进入傻瓜舞台模式");
            return;
        }
        auto* dlg = new StageModePanel(store, engine, project);
        showDialog(this, "傻瓜舞台模式 · 无硬件流程图演出", dlg, 1180, 720);
    }

    // ============================== AI ==============================
    void MainComponent::refreshAiState(const juce::String& summary)
    {
        if (summary.isNotEmpty()) aiLastSummary = summary;
        live.setAiState(aiRunning, aiMode, aiMixer.config.intervalMs, aiMixer.modelInfoText(), aiLastSummary);
    }

    void MainComponent::setAiRunning(bool run)
    {
        if (aiRunning == run) return;
        aiRunning = run;
        if (run)
        {
            lastAiMs = 0.0;
            live.appendAiLog("[" + timeStamp() + "] ── 启动 AI 现场混音监听（" + (aiMode == "control" ? "完全控制：自动应用偏移" : "建议模式：仅输出建议") +
                             "，每 " + juce::String(aiMixer.config.intervalMs / 1000.0, 1) + " 秒上报特征）──");
            setStatus("AI 现场混音已启动 · " + juce::String(aiMode == "control" ? "完全控制" : "建议模式"));
        }
        else
        {
            live.appendAiLog("[" + timeStamp() + "] ── 已停止 AI 监听 ──");
            setStatus("AI 现场混音已停止");
        }
        refreshAiState();
    }

    void MainComponent::setAiMode(const juce::String& mode)
    {
        const auto m = (mode == "control") ? juce::String("control") : juce::String("suggest");
        if (m == aiMode) { refreshAiState(); return; }
        aiMode = m;
        aiMixer.config.mode = aiMode;
        live.appendAiLog("[" + timeStamp() + "] 模式切换 → " + (aiMode == "control" ? "完全控制（AI 自动修改轨道偏移）" : "建议模式（右侧日志只给建议，不改音量）"));
        refreshAiState();
        setStatus("AI 混音模式：" + juce::String(aiMode == "control" ? "完全控制" : "建议模式"));
    }

    void MainComponent::setAiInterval(int ms)
    {
        ms = juce::jlimit(500, 10000, ms);
        if (aiMixer.config.intervalMs == ms) { refreshAiState(); return; }
        aiMixer.config.intervalMs = ms;
        lastAiMs = 0.0;
        live.appendAiLog("[" + timeStamp() + "] 上报间隔 → 每 " + juce::String(ms / 1000.0, 1) + " 秒");
        refreshAiState();
        setStatus("AI 上报间隔已设为 " + juce::String(ms / 1000.0, 1) + " 秒");
    }

    void MainComponent::runAiDecision(bool manual)
    {
        if (!loaded) return;
        if (project.tracks.empty())
        {
            setStatus("当前工程没有轨道，无法进行 AI 混音决策");
            return;
        }
        const auto te = engine.getTelemetry();
        std::vector<AiTrackState> states;
        states.reserve(project.tracks.size());
        for (size_t i = 0; i < project.tracks.size(); ++i)
        {
            const auto& t = project.tracks[i];
            AiTrackState s;
            s.id = t.id;
            s.name = t.name;
            s.role = t.role;
            s.aiTrimDb = t.aiTrimDb;
            s.muted = t.muted;
            s.solo = t.solo;
            s.locked = t.locked;
            s.aiLocked = t.aiLocked;
            if (i < te.tracks.size())
            {
                const auto& tt = te.tracks[i];
                s.levelDb = tt.levelDb;
                s.peakDb = tt.peakDb;
                s.bands[0] = tt.bands[0];
                s.bands[1] = tt.bands[1];
                s.bands[2] = tt.bands[2];
                s.centroidHz = tt.centroidHz;
                s.active = tt.active;
            }
            states.push_back(s);
        }
        AiMasterState ms;
        ms.peakDb = te.masterPeakDb;
        ms.aiTrimDb = project.masterAiTrimDb;
        ms.clipping = te.clipping;

        auto dec = aiMixer.decide(states, ms, aiMode);
        const juce::String ts = timeStamp();
        const juce::String engineName = dec.engineUsed == "v0" ? "V0 5×MLP" : "规则引擎";
        juce::String head = "[" + ts + "] " + engineName + (dec.fallback ? "（回退）" : "") + " · " + juce::String(dec.modelMs, 1) + " ms · 参与 " +
                            juce::String(dec.eligibleCount) + " 轨";
        if (dec.fallback && dec.modelError.isNotEmpty()) head << " · " << dec.modelError;
        live.appendAiLog(head);

        int applied = 0, suggested = 0, kept = 0;
        bool changedTracks = false, changedMaster = false;
        for (auto& a : dec.actions)
        {
            const bool actionable = (a.status == "ok" || a.status == "clamped") && std::abs(a.deltaDb) > 0.005;
            juce::String tag;
            if (actionable)
            {
                if (aiMode == "control")
                {
                    if (a.target == "master")
                    {
                        const double nv = clampd(a.newTrimDb, -aiMixer.config.maxMasterTrimDb, aiMixer.config.maxMasterTrimDb);
                        if (std::abs(nv - project.masterAiTrimDb) > 1e-4)
                        {
                            project.masterAiTrimDb = nv;
                            changedMaster = true;
                        }
                        tag = "已应用"; ++applied;
                    }
                    else
                    {
                        auto* t = project.findTrack(a.trackId);
                        if (t != nullptr && !t->aiLocked)
                        {
                            const double nv = clampd(a.newTrimDb, -aiMixer.config.maxTrimDb, aiMixer.config.maxTrimDb);
                            t->aiTrimDb = nv;
                            changedTracks = true;
                            tag = "已应用"; ++applied;
                        }
                        else tag = "已锁定跳过";
                    }
                }
                else
                {
                    tag = "建议"; ++suggested;
                }
            }
            else if (a.status == "ignored") { tag = "保持"; ++kept; }
            else if (a.status == "skipped") { tag = "跳过"; ++kept; }
            else if (a.status == "clamped") { tag = "到上限"; ++kept; }
            else if (a.status == "frozen") { tag = "冻结"; ++kept; }
            else tag = a.status;

            const juce::String who = a.target == "master" ? juce::String("总线 Master") : a.trackName;
            const juce::String deltaTxt = (a.deltaDb >= 0 ? "+" : "") + juce::String(a.deltaDb, 2) + " dB";
            juce::String line = "  • " + who + "  " + deltaTxt + " → 偏移 " + juce::String(a.newTrimDb, 2) + " dB  [" + tag + "]";
            if (a.reason.isNotEmpty()) line << " · " << a.reason;
            live.appendAiLog(line);
        }
        if (dec.actions.empty())
            live.appendAiLog("  • 无需调整：所有参与轨道均在死区 / 无有效声音");

        if (changedTracks) engine.updateTrackParams(project);
        if (changedMaster) engine.updateMasterParams(project);
        if (changedTracks || changedMaster)
        {
            live.refreshFromProject();
            inspector.refresh();
            arrangement.repaint();
            markDirty();
        }

        juce::String summary;
        if (applied > 0) summary = "已自动应用 " + juce::String(applied) + " 项调整（" + engineName + " · " + juce::String(dec.modelMs, 1) + " ms）";
        else if (suggested > 0) summary = "给出 " + juce::String(suggested) + " 条建议（建议模式未改动）· " + engineName + " · " + juce::String(dec.modelMs, 1) + " ms";
        else summary = "保持当前混音（无需调整）· " + engineName + " · " + juce::String(dec.modelMs, 1) + " ms";
        aiLastSummary = summary;
        live.setAiState(aiRunning, aiMode, aiMixer.config.intervalMs, aiMixer.modelInfoText(), aiLastSummary);
        if (manual) setStatus("AI 手动决策完成：" + summary);
    }

    void MainComponent::resetAiTrims()
    {
        if (!loaded) return;
        for (auto& t : project.tracks) t.aiTrimDb = 0.0;
        project.masterAiTrimDb = 0.0;
        engine.updateTrackParams(project);
        engine.updateMasterParams(project);
        aiMixer.resetHistory();
        live.refreshFromProject();
        inspector.refresh();
        arrangement.repaint();
        live.appendAiLog("[" + timeStamp() + "] 已清零全部 AI 偏移（轨道 + 主输出），防抖历史已重置");
        markDirty();
        setStatus("已清零全部 AI 偏移");
    }

    // ============================== MIDI 控台 ==============================
    void MainComponent::handleMidiAction(const juce::String& action, int index, double value)
    {
        if (!loaded) return;
        auto* t = (index >= 0 && index < (int)project.tracks.size()) ? &project.tracks[(size_t)index] : nullptr;
        if (action == "selectTrack")
        {
            if (index >= 0 && index < (int)project.tracks.size())
            {
                arrangement.setSelectedTrack(index, true);
                selectedTrack = index;
                inspector.setSelectedTrack(index);
                live.setSelectedTrack(index);
            }
            return;
        }
        if (action == "showLiveView") { if (!liveMode) setView(true); return; }
        if (action == "showArrangementView") { if (liveMode) setView(false); return; }
        if (action == "sessionScene")
        {
            const int row = juce::jlimit(0, 7, index);
            int launched = 0;
            for (int i = 0; i < (int)project.tracks.size(); ++i)
            {
                const int ci = sessionClipForRow(project.tracks[(size_t)i], row);
                if (ci >= 0) { engine.launchSessionClip(i, ci, true); ++launched; }
                else engine.stopSessionTrack(i);
            }
            if (launched > 0)
            {
                engine.setPlaying(true);
                syncTransportUi();
                setStatus("Session：启动场景 " + juce::String(row + 1) + "（" + juce::String(launched) + " 个片段）");
            }
            else setStatus("Session：场景 " + juce::String(row + 1) + " 为空，已停止对应轨道");
            live.repaint();
            return;
        }
        if (action == "sessionPad")
        {
            const int row = juce::jlimit(0, 7, (int)std::lround(value) - 1);
            if (index < 0 || index >= (int)project.tracks.size()) return;
            Track& tr = project.tracks[(size_t)index];
            const int ci = sessionClipForRow(tr, row);
            if (ci >= 0)
            {
                engine.launchSessionClip(index, ci, true);
                engine.setPlaying(true);
                syncTransportUi();
                setStatus("Session：" + tr.name + " · 场景 " + juce::String(row + 1) + " 播放「" + tr.clips[(size_t)ci].name + "」");
            }
            else
            {
                engine.stopSessionTrack(index);
                setStatus("Session：" + tr.name + " 场景 " + juce::String(row + 1) + " 空白槽 → 已停止该轨");
            }
            live.repaint();
            return;
        }
        if (action == "stopTrackClip")
        {
            if (index >= 0 && index < (int)project.tracks.size())
            {
                engine.stopSessionTrack(index);
                live.repaint();
                setStatus("Session：" + project.tracks[(size_t)index].name + " 已停止片段");
            }
            return;
        }
        if (action == "playPause") { togglePlay(); return; }
        if (action == "stop") { stopTransport(); return; }
        if (action == "record") { toggleRecord(); return; }
        if (action == "toggleLoop") { toggleLoop(); return; }
        if (action == "toggleAiMode") { setAiMode(aiMode == "control" ? "suggest" : "control"); return; }
        if (action == "aiDecide") { runAiDecision(true); return; }
        if (action == "aiReset") { resetAiTrims(); return; }
        if (action == "toggleView") { setView(!liveMode); return; }
        if (action == "launchScene")
        {
            engine.seekBeats(index * 4.0);
            engine.setPlaying(true);
            syncTransportUi();
            setStatus("控台场景触发：从第 " + juce::String(index + 1) + " 段开始播放");
            return;
        }
        if (t == nullptr) return;
        if (action == "toggleMute") { t->muted = !t->muted; setStatus(t->name + (t->muted ? " 已静音（MIDI 控台）" : " 取消静音（MIDI 控台）")); }
        else if (action == "toggleSolo") { t->solo = !t->solo; setStatus(t->name + (t->solo ? " 独奏（MIDI 控台）" : " 取消独奏（MIDI 控台）")); }
        else if (action == "toggleAiLock") { t->aiLocked = !t->aiLocked; setStatus(t->name + (t->aiLocked ? " 已锁定 AI" : " 允许 AI 调整")); }
        else if (action == "armTrack")
        {
            const bool newArm = !t->armed;
            for (auto& tt : project.tracks) tt.armed = false;
            t->armed = newArm && t->kind == "midi";
            setStatus(t->name + (t->armed ? " 已设为录音臂（ARM）" : " 取消录音臂"));
        }
        else if (action == "setVolume") { t->volume = juce::jlimit(0.0, 1.25, value * 1.25); setStatus(t->name + " 音量 → " + juce::String(gainToDb(t->volume), 1) + " dB（控台）"); }
        else if (action == "setPan") { t->pan = juce::jlimit(-1.0, 1.0, value * 2.0 - 1.0); setStatus(t->name + " 声像 → " + juce::String(t->pan, 2) + "（控台）"); }
        else if (action == "setSendA") { t->sendA = juce::jlimit(0.0, 1.0, value); setStatus(t->name + " Send A → " + juce::String(t->sendA * 100.0, 0) + "%（控台）"); }
        else if (action == "setSendB") { t->sendB = juce::jlimit(0.0, 1.0, value); setStatus(t->name + " Send B → " + juce::String(t->sendB * 100.0, 0) + "%（控台）"); }
        else return;
        engine.updateTrackParams(project);
        live.refreshFromProject();
        inspector.refresh();
        arrangement.repaint();
        markDirty();
    }

    // ============================== 定时器 ==============================
    void MainComponent::timerCallback()
    {
        advanceLoading();
        if (!loaded) return;
        const double now = juce::Time::getMillisecondCounterHiRes();
        const auto te = engine.getTelemetry();
        lastTelemetry = te;
        if (auto pw = engine.takePluginWarning(); pw.isNotEmpty()) setStatus(pw);

        if (te.recording != recBtn.getToggleState())
            recBtn.setToggleState(te.recording, juce::dontSendNotification);
        const auto wantedPlayText = te.playing ? juce::String("暂停") : juce::String("播放");
        if (playBtn.getButtonText() != wantedPlayText) playBtn.setButtonText(wantedPlayText);

        if (!liveMode)
        {
            arrangement.setPlayhead(te.positionBeats, te.playing);
            arrangement.advanceFollow();
            clipEditor.setPlayheadBeats(te.positionBeats);
        }
        else
        {
            live.updateTelemetry(te);
        }

        if (rebuildDueMs > 0.0 && now >= rebuildDueMs)
            rebuildEngineNow();

        if (aiRunning && now - lastAiMs >= aiMixer.config.intervalMs)
        {
            lastAiMs = now;
            runAiDecision(false);
        }
        if (now - lastLedMs >= 250.0)
        {
            lastLedMs = now;
            live.setSelectedTrack(selectedTrack);
            live.setSessionTrackOffset(midi.getTrackOffset());
            if (midi.isLaunchpadOpen())
                midi.updateLaunchpadLeds(project, te, selectedTrack, aiMode, aiRunning, liveMode);
        }

        const auto backend = engine.getCurrentDeviceTypeName();
        juce::String detail = (backend.isNotEmpty() ? backend + " · " : juce::String()) + juce::String(te.sampleRate) + " Hz · " + juce::String(te.blockSize) + " smp · CPU " +
                              juce::String(te.cpuPercent, 1) + "% · VST3 " + juce::String(vst.getNumPlugins()) +
                              " · MIDI 输入 " + juce::String(midi.getOpenInputCount()) + " · Launchpad " + juce::String(midi.getOpenOutputCount());
        if (detail != statusDetail)
        {
            statusDetail = detail;
            repaint(0, getHeight() - kStatusH, getWidth(), kStatusH);
        }
        // 顶部栏含主输出电平与时间码：走带/录制时 30Hz 刷新，静止时节流到 5Hz，避免空闲时持续做文字排版拖高 CPU
        static double lastTopRepaintMs = 0.0;
        const bool transportActive = te.playing || te.recording;
        if (transportActive || now - lastTopRepaintMs >= 200.0)
        {
            lastTopRepaintMs = now;
            repaint(0, 0, getWidth(), kTopH);
        }
    }

    void MainComponent::shutdown()
    {
        if (remixController) remixController->shutdown();
        stopTimer();
        deviceChain.prepareForEngineRebuild();
        if (loaded)
        {
            if (engine.isRecording()) captureRecording();
            saveProject(false);
        }
        if (midi.getOpenInputCount() > 0 || midi.getOpenOutputCount() > 0) midi.closeAll();
        vst.closeAllEditors();
        engine.shutdownDevice();
    }
}