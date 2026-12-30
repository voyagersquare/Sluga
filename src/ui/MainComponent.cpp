#include "ui/MainComponent.h"
#include "model/ProjectSerializer.h"

#include <map>

namespace sluga
{

MainComponent::MainComponent(bool startAudioHardware)
    : transportBar(audioEngine),
      inspectorPanel(audioEngine),
      browserPanel(audioEngine),
      arrangementView(audioEngine),
      sessionView(audioEngine),
      deviceChainView(audioEngine),
      pianoRollView(audioEngine),
      stepSequencerView(audioEngine),
      consoleMixerView(audioEngine)
{
    setLookAndFeel(&lookAndFeel);
    setWantsKeyboardFocus(true);
    addKeyListener(this);

    if (startAudioHardware)
    {
        const auto err = audioEngine.initializeAudioDevice();
        if (err.isNotEmpty())
            infoViewText = "Audio notice: " + err + " (Open Studio -> Audio Settings to configure WASAPI/ASIO)";
    }

    addAndMakeVisible(transportBar);
    addAndMakeVisible(inspectorPanel);
    addAndMakeVisible(browserPanel);
    addAndMakeVisible(arrangementView);
    addChildComponent(sessionView);

    addAndMakeVisible(deviceChainView);
    addChildComponent(pianoRollView);
    addChildComponent(stepSequencerView);
    addChildComponent(consoleMixerView);

    auto initTabBtn = [this](juce::TextButton& b, BottomTab tab, const juce::Colour& col) {
        b.setColour(juce::TextButton::buttonOnColourId, col);
        b.onClick = [this, tab] { setBottomTab(tab); };
        addAndMakeVisible(b);
    };
    initTabBtn(tabDevicesBtn, BottomTab::DeviceChain, theme::accentCyan);
    initTabBtn(tabPianoBtn,   BottomTab::PianoRoll, theme::accentViolet);
    initTabBtn(tabStepsBtn,   BottomTab::StepSequencer, theme::accentAmber);
    initTabBtn(tabMixerBtn,   BottomTab::ConsoleMixer, theme::accentGreen);

    // Wire callbacks
    transportBar.onFileMenu = [this] { showFileMenu(); };
    transportBar.onEditMenu = [this] { showEditMenu(); };
    transportBar.onStudioMenu = [this] { showStudioMenu(); };
    transportBar.onViewModeChanged = [this](MainViewMode m) { setMainViewMode(m); };
    transportBar.onInspectorToggled = [this](bool on) { showInspector = on; resized(); };
    transportBar.onBrowserToggled = [this](bool on) { showBrowser = on; resized(); };
    transportBar.onBottomToggled = [this](bool on) { showBottomDock = on; resized(); };
    transportBar.onProjectChanged = [this] { forceUiRefresh(); };

    inspectorPanel.onProjectChanged = [this] { forceUiRefresh(); };
    inspectorPanel.onInfoStatus = [this](const juce::String& s) { setInfoText(s); };

    browserPanel.onProjectChanged = [this] { forceUiRefresh(); };
    browserPanel.onInfoStatus = [this](const juce::String& s) { setInfoText(s); };

    arrangementView.onTrackSelected = [this](int idx) { selectTrack(idx); };
    arrangementView.onClipOpenedForEdit = [this](ClipSelection sel) {
        selectTrack(sel.trackIndex);
        pianoRollView.setTargetClip(sel);
        setBottomTab(BottomTab::PianoRoll);
        setInfoText("Editing clip in Scale-Locked Piano Roll");
    };
    arrangementView.onProjectChanged = [this] { forceUiRefresh(); };
    arrangementView.onInfoStatus = [this](const juce::String& s) { setInfoText(s); };

    sessionView.onTrackSelected = [this](int idx) { selectTrack(idx); };
    sessionView.onClipOpenedForEdit = [this](ClipSelection sel) {
        selectTrack(sel.trackIndex);
        pianoRollView.setTargetClip(sel);
        setBottomTab(BottomTab::PianoRoll);
        setInfoText("Editing Session clip in Piano Roll");
    };
    sessionView.onProjectChanged = [this] { forceUiRefresh(); };
    sessionView.onInfoStatus = [this](const juce::String& s) { setInfoText(s); };

    deviceChainView.onProjectChanged = [this] { forceUiRefresh(); };
    deviceChainView.onInfoStatus = [this](const juce::String& s) { setInfoText(s); };

    pianoRollView.onProjectChanged = [this] { forceUiRefresh(); };
    pianoRollView.onInfoStatus = [this](const juce::String& s) { setInfoText(s); };

    stepSequencerView.onProjectChanged = [this] { forceUiRefresh(); };
    stepSequencerView.onInfoStatus = [this](const juce::String& s) { setInfoText(s); };

    consoleMixerView.onTrackSelected = [this](int idx) { selectTrack(idx); };
    consoleMixerView.onProjectChanged = [this] { forceUiRefresh(); };
    consoleMixerView.onExportWavRequested = [this] { exportWavDialog(); };

    setMainViewMode(MainViewMode::Arrangement);
    setBottomTab(BottomTab::DeviceChain);
    transportBar.setPanelToggles(showInspector, showBrowser, showBottomDock);
    selectTrack(2); // Default focus on Twin Guitar track so users immediately see PolySynth + Fender Amp + EQ!
    forceUiRefresh();

    startTimerHz(30);
    setSize(1440, 860);
}

MainComponent::~MainComponent()
{
    stopTimer();
    removeKeyListener(this);
    setLookAndFeel(nullptr);
}

void MainComponent::setInfoText(const juce::String& text)
{
    infoViewText = text;
    repaint(statusBarRect);
}

void MainComponent::setMainViewMode(MainViewMode mode)
{
    mainViewMode = mode;
    transportBar.setActiveViewMode(mode);
    arrangementView.setVisible(mode == MainViewMode::Arrangement || mode == MainViewMode::Split);
    sessionView.setVisible(mode == MainViewMode::Session || mode == MainViewMode::Split);
    resized();
    repaint();
}

void MainComponent::setBottomTab(BottomTab tab)
{
    activeBottomTab = tab;
    if (!showBottomDock)
    {
        showBottomDock = true;
        transportBar.setPanelToggles(showInspector, showBrowser, showBottomDock);
    }

    tabDevicesBtn.setToggleState(tab == BottomTab::DeviceChain, juce::dontSendNotification);
    tabPianoBtn.setToggleState(tab == BottomTab::PianoRoll, juce::dontSendNotification);
    tabStepsBtn.setToggleState(tab == BottomTab::StepSequencer, juce::dontSendNotification);
    tabMixerBtn.setToggleState(tab == BottomTab::ConsoleMixer, juce::dontSendNotification);

    deviceChainView.setVisible(showBottomDock && tab == BottomTab::DeviceChain);
    pianoRollView.setVisible(showBottomDock && tab == BottomTab::PianoRoll);
    stepSequencerView.setVisible(showBottomDock && tab == BottomTab::StepSequencer);
    consoleMixerView.setVisible(showBottomDock && tab == BottomTab::ConsoleMixer);
    resized();
}

void MainComponent::selectTrack(int trackIndex)
{
    const auto proj = audioEngine.getProjectCopy();
    selectedTrackIndex = std::clamp(trackIndex, 0, std::max(0, static_cast<int>(proj.tracks.size()) - 1));
    audioEngine.setSelectedTrackIndex(selectedTrackIndex);
    pianoRollView.setTargetClip({ selectedTrackIndex, false, 0 });
    forceUiRefresh();
}

void MainComponent::forceUiRefresh()
{
    const auto proj = audioEngine.getProjectCopy();
    const auto tel = audioEngine.getTelemetry();
    if (selectedTrackIndex >= static_cast<int>(proj.tracks.size()))
        selectedTrackIndex = std::max(0, static_cast<int>(proj.tracks.size()) - 1);

    transportBar.syncFromEngine(proj, tel);
    inspectorPanel.syncFromProject(proj, selectedTrackIndex);
    arrangementView.syncFromEngine(proj, tel, selectedTrackIndex);
    sessionView.syncFromEngine(proj, tel, selectedTrackIndex);
    deviceChainView.syncFromEngine(proj, tel, selectedTrackIndex);
    pianoRollView.syncFromEngine(proj, tel);
    stepSequencerView.syncFromEngine(proj, tel, selectedTrackIndex);
    consoleMixerView.syncFromEngine(proj, tel, selectedTrackIndex);
    repaint(statusBarRect);
}

void MainComponent::timerCallback()
{
    forceUiRefresh();
}

void MainComponent::resized()
{
    auto area = getLocalBounds();
    transportBar.setBounds(area.removeFromTop(52));
    statusBarRect = area.removeFromBottom(24);

    if (showBottomDock)
    {
        auto dockArea = area.removeFromBottom(262);
        bottomTabBarRect = dockArea.removeFromTop(28);
        auto tabs = bottomTabBarRect.reduced(8, 3);
        tabDevicesBtn.setVisible(true);
        tabPianoBtn.setVisible(true);
        tabStepsBtn.setVisible(true);
        tabMixerBtn.setVisible(true);
        tabDevicesBtn.setBounds(tabs.removeFromLeft(130)); tabs.removeFromLeft(4);
        tabPianoBtn.setBounds(tabs.removeFromLeft(116)); tabs.removeFromLeft(4);
        tabStepsBtn.setBounds(tabs.removeFromLeft(152)); tabs.removeFromLeft(4);
        tabMixerBtn.setBounds(tabs.removeFromLeft(134));

        deviceChainView.setBounds(dockArea);
        pianoRollView.setBounds(dockArea);
        stepSequencerView.setBounds(dockArea);
        consoleMixerView.setBounds(dockArea);
    }
    else
    {
        bottomTabBarRect = {};
        tabDevicesBtn.setVisible(false);
        tabPianoBtn.setVisible(false);
        tabStepsBtn.setVisible(false);
        tabMixerBtn.setVisible(false);
        deviceChainView.setVisible(false);
        pianoRollView.setVisible(false);
        stepSequencerView.setVisible(false);
        consoleMixerView.setVisible(false);
    }

    inspectorPanel.setVisible(showInspector);
    if (showInspector)
        inspectorPanel.setBounds(area.removeFromLeft(238));

    browserPanel.setVisible(showBrowser);
    if (showBrowser)
        browserPanel.setBounds(area.removeFromRight(242));

    if (mainViewMode == MainViewMode::Arrangement)
    {
        arrangementView.setBounds(area);
    }
    else if (mainViewMode == MainViewMode::Session)
    {
        sessionView.setBounds(area);
    }
    else // Split Hybrid Mode (Session Launcher + Arrangement Timeline side-by-side!)
    {
        auto leftHalf = area.removeFromLeft(static_cast<int>(area.getWidth() * 0.42f));
        sessionView.setBounds(leftHalf);
        area.removeFromLeft(2);
        arrangementView.setBounds(area);
    }
}

void MainComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::bgDarkest);

    if (!bottomTabBarRect.isEmpty())
    {
        g.setColour(theme::bgPanel);
        g.fillRect(bottomTabBarRect);
        g.setColour(theme::borderStrong);
        g.fillRect(bottomTabBarRect.getX(), bottomTabBarRect.getY(), bottomTabBarRect.getWidth(), 1);
        g.setColour(theme::borderSubtle);
        g.fillRect(bottomTabBarRect.getX(), bottomTabBarRect.getBottom() - 1, bottomTabBarRect.getWidth(), 1);
    }

    // Bottom Status / Ableton Info View Strip
    g.setColour(theme::bgPanel.darker(0.25f));
    g.fillRect(statusBarRect);
    g.setColour(theme::borderSubtle);
    g.fillRect(statusBarRect.getX(), statusBarRect.getY(), statusBarRect.getWidth(), 1);

    auto sr = statusBarRect.reduced(10, 0);
    const auto tel = audioEngine.getTelemetry();
    const juce::String rightStats =
        "Keys: A-K [Oct C" + juce::String(keyboardOctave) + "]  |  "
        + juce::String(static_cast<int>(tel.sampleRate)) + " Hz  |  "
        + juce::String(tel.bufferSize) + " smp  |  "
        + tel.activeDeviceName;

    g.setColour(theme::textMuted);
    g.setFont(juce::Font(juce::FontOptions(10.5f)));
    g.drawText(rightStats, sr.removeFromRight(460), juce::Justification::centredRight, true);

    g.setColour(theme::accentAmber);
    g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
    g.drawText("INFO", sr.removeFromLeft(36), juce::Justification::centredLeft, false);

    g.setColour(theme::textSecondary);
    g.setFont(juce::Font(juce::FontOptions(10.5f)));
    g.drawText(infoViewText, sr, juce::Justification::centredLeft, true);
}

// =============================================================================
// Menus & Dialogs
// =============================================================================
void MainComponent::showFileMenu()
{
    juce::PopupMenu m;
    m.addItem(1, "New Empty Project");
    m.addItem(2, "Load Studio Demo Session");
    m.addSeparator();
    m.addItem(3, "Open Project (.sluga)...");
    m.addItem(4, "Save Project  (Ctrl+S)");
    m.addItem(5, "Save Project As...");
    m.addSeparator();
    m.addItem(6, "Import Audio File (WAV/FLAC/OGG/MP3)...");
    m.addItem(7, "Export Master Mixdown (.wav 24-bit)...");

    m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ 110, 50, 1, 1 }), [this](int c) {
        switch (c)
        {
            case 1:
                audioEngine.stop();
                audioEngine.setProject(Project::createEmptyProject());
                currentProjectFile = juce::File();
                setInfoText("Created new empty Sluga project");
                forceUiRefresh();
                break;
            case 2:
                audioEngine.stop();
                audioEngine.setProject(Project::createDefaultDemoProject());
                currentProjectFile = juce::File();
                setInfoText("Loaded Sluga Studio Demo Session (C Minor)");
                forceUiRefresh();
                break;
            case 3: openProjectDialog(); break;
            case 4: saveProjectDialog(false); break;
            case 5: saveProjectDialog(true); break;
            case 6: importAudioDialog(); break;
            case 7: exportWavDialog(); break;
            default: break;
        }
    });
}

void MainComponent::showEditMenu()
{
    juce::PopupMenu m;
    m.addItem(1, "Undo  (Ctrl+Z)", audioEngine.canUndo());
    m.addItem(2, "Redo  (Ctrl+Y)", audioEngine.canRedo());
    m.addSeparator();
    m.addItem(3, "Add Synth / MIDI Track");
    m.addItem(4, "Add Drum Track (Impact Rack)");
    m.addItem(5, "Add Guitar Track (Twin & Tweed Amp)");
    m.addItem(6, "Add Audio Track");
    m.addSeparator();
    m.addItem(7, "Delete Selected Track");

    m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ 158, 50, 1, 1 }), [this](int c) {
        switch (c)
        {
            case 1: if (audioEngine.undo()) { setInfoText("Undid last action"); forceUiRefresh(); } break;
            case 2: if (audioEngine.redo()) { setInfoText("Redid action"); forceUiRefresh(); } break;
            case 3:
            case 4:
            case 5:
            case 6:
            {
                TrackType tt = TrackType::Midi;
                if (c == 4) tt = TrackType::Drum;
                else if (c == 5) tt = TrackType::Guitar;
                else if (c == 6) tt = TrackType::Audio;
                int idx = 0;
                audioEngine.mutateProject([tt, &idx](Project& p) {
                    idx = static_cast<int>(p.tracks.size());
                    p.tracks.push_back(Track::makeNew(tt, idx));
                });
                selectTrack(idx);
                setInfoText("Added new track");
                break;
            }
            case 7:
                audioEngine.mutateProject([this](Project& p) {
                    if (p.tracks.size() > 1 && selectedTrackIndex < static_cast<int>(p.tracks.size()))
                        p.tracks.erase(p.tracks.begin() + selectedTrackIndex);
                });
                selectTrack(std::max(0, selectedTrackIndex - 1));
                setInfoText("Deleted track");
                break;
            default: break;
        }
    });
}

void MainComponent::showStudioMenu()
{
    juce::PopupMenu m;
    m.addItem(1, "Audio & MIDI Device Settings (WASAPI / ASIO / ALSA)...");
    m.addItem(2, "Scan VST3 Plugin Folders");
    m.addSeparator();
    m.addItem(3, "Toggle Arrangement / Session / Split  (Tab)");
    m.addItem(4, "Open Console Mixer  (F4)");

    m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ 206, 50, 1, 1 }), [this](int c) {
        switch (c)
        {
            case 1: openAudioSettingsDialog(); break;
            case 2:
                audioEngine.getPluginHost().scanDefaultVst3Directories();
                browserPanel.refreshItems();
                setInfoText("Scanned VST3 directories: " + juce::String(audioEngine.getPluginHost().getAvailablePlugins().size()) + " plugin(s)");
                break;
            case 3:
                setMainViewMode(static_cast<MainViewMode>((static_cast<int>(mainViewMode) + 1) % 3));
                break;
            case 4:
                setBottomTab(BottomTab::ConsoleMixer);
                break;
            default: break;
        }
    });
}

void MainComponent::openAudioSettingsDialog()
{
    auto* selector = new juce::AudioDeviceSelectorComponent(
        audioEngine.getDeviceManager(), 0, 2, 0, 2, true, false, true, false);
    selector->setSize(520, 420);

    juce::DialogWindow::LaunchOptions opts;
    opts.content.setOwned(selector);
    opts.dialogTitle = "Sluga Studio - Audio & MIDI Settings";
    opts.dialogBackgroundColour = theme::bgPanel;
    opts.escapeKeyTriggersCloseButton = true;
    opts.useNativeTitleBar = true;
    opts.resizable = false;
    opts.launchAsync();
}

void MainComponent::saveProjectDialog(bool forceSaveAs)
{
    if (!forceSaveAs && currentProjectFile != juce::File())
    {
        juce::String err;
        if (ProjectSerializer::saveToFile(audioEngine.getProjectCopy(), currentProjectFile, &err))
            setInfoText("Saved project: " + currentProjectFile.getFileName());
        else
            setInfoText("Save failed: " + err);
        return;
    }

    activeFileChooser = std::make_unique<juce::FileChooser>(
        "Save Sluga Project",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("MySong.sluga"),
        "*.sluga");

    activeFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            const auto f = fc.getResult();
            if (f == juce::File()) return;
            const auto target = f.hasFileExtension(".sluga") ? f : f.withFileExtension(".sluga");
            juce::String err;
            if (ProjectSerializer::saveToFile(audioEngine.getProjectCopy(), target, &err))
            {
                currentProjectFile = target;
                setInfoText("Saved project: " + target.getFullPathName());
            }
            else
            {
                setInfoText("Save failed: " + err);
            }
        });
}

void MainComponent::openProjectDialog()
{
    activeFileChooser = std::make_unique<juce::FileChooser>(
        "Open Sluga Project",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory),
        "*.sluga");

    activeFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            const auto f = fc.getResult();
            if (!f.existsAsFile()) return;
            Project loaded;
            juce::String err;
            if (ProjectSerializer::loadFromFile(f, loaded, &err))
            {
                audioEngine.stop();
                audioEngine.setProject(loaded);
                currentProjectFile = f;
                setInfoText("Opened project: " + f.getFileName());
                forceUiRefresh();
            }
            else
            {
                setInfoText("Failed to open project: " + err);
            }
        });
}

void MainComponent::importAudioDialog()
{
    activeFileChooser = std::make_unique<juce::FileChooser>(
        "Import Audio File",
        juce::File::getSpecialLocation(juce::File::userMusicDirectory),
        "*.wav;*.aiff;*.aif;*.flac;*.ogg;*.mp3");

    activeFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            const auto f = fc.getResult();
            if (!f.existsAsFile()) return;
            juce::String err;
            if (audioEngine.importAudioFileToTrack(f, selectedTrackIndex, audioEngine.getPlayheadBeat(), &err))
            {
                setInfoText("Imported audio: " + f.getFileName());
                forceUiRefresh();
            }
            else
            {
                setInfoText("Audio import error: " + err);
            }
        });
}

void MainComponent::exportWavDialog()
{
    activeFileChooser = std::make_unique<juce::FileChooser>(
        "Export Master Mixdown (24-bit Stereo WAV)",
        juce::File::getSpecialLocation(juce::File::userMusicDirectory).getChildFile("Sluga_Master.wav"),
        "*.wav");

    activeFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            const auto f = fc.getResult();
            if (f == juce::File()) return;
            const auto target = f.hasFileExtension(".wav") ? f : f.withFileExtension(".wav");
            const auto p = audioEngine.getProjectCopy();
            const double endB = std::max(16.0, p.loopEndBeat);
            juce::String err;
            if (audioEngine.exportMasterWav(target, 0.0, endB, 48000.0, &err))
                setInfoText("Exported 24-bit WAV master to: " + target.getFullPathName());
            else
                setInfoText("WAV Export failed: " + err);
        });
}

// =============================================================================
// Keyboard Shortcuts + Computer Musical Typing (Ableton Live Style)
// =============================================================================
bool MainComponent::keyPressed(const juce::KeyPress& key, juce::Component* originatingComponent)
{
    if (dynamic_cast<juce::TextEditor*>(originatingComponent) != nullptr)
        return false;

    if (key == juce::KeyPress::spaceKey)
    {
        audioEngine.togglePlay();
        return true;
    }
    if (key == juce::KeyPress::tabKey)
    {
        setMainViewMode(static_cast<MainViewMode>((static_cast<int>(mainViewMode) + 1) % 3));
        return true;
    }
    if (key == juce::KeyPress::homeKey)
    {
        audioEngine.returnToZero();
        return true;
    }
    if (key.getModifiers().isCommandDown())
    {
        const auto ch = juce::CharacterFunctions::toLowerCase(key.getTextCharacter());
        if (ch == 'z')
        {
            if (key.getModifiers().isShiftDown()) audioEngine.redo();
            else audioEngine.undo();
            forceUiRefresh();
            return true;
        }
        if (ch == 'y') { audioEngine.redo(); forceUiRefresh(); return true; }
        if (ch == 's') { saveProjectDialog(key.getModifiers().isShiftDown()); return true; }
        if (ch == 'o') { openProjectDialog(); return true; }
        return false;
    }

    const auto lower = juce::CharacterFunctions::toLowerCase(key.getTextCharacter());
    if (lower == 'l')
    {
        audioEngine.mutateProject([](Project& p) { p.loopEnabled = !p.loopEnabled; }, false);
        forceUiRefresh();
        return true;
    }
    if (lower == 'z') { keyboardOctave = std::max(1, keyboardOctave - 1); setInfoText("Musical Keyboard Octave: C" + juce::String(keyboardOctave)); return true; }
    if (lower == 'x') { keyboardOctave = std::min(6, keyboardOctave + 1); setInfoText("Musical Keyboard Octave: C" + juce::String(keyboardOctave)); return true; }
    if (key == juce::KeyPress::F1Key) { setBottomTab(BottomTab::DeviceChain); return true; }
    if (key == juce::KeyPress::F2Key) { setBottomTab(BottomTab::PianoRoll); return true; }
    if (key == juce::KeyPress::F3Key) { setBottomTab(BottomTab::StepSequencer); return true; }
    if (key == juce::KeyPress::F4Key) { setBottomTab(BottomTab::ConsoleMixer); return true; }

    static const std::map<juce::juce_wchar, int> kKeyToSemi = {
        { 'a', 0 }, { 'w', 1 }, { 's', 2 }, { 'e', 3 }, { 'd', 4 },
        { 'f', 5 }, { 't', 6 }, { 'g', 7 }, { 'y', 8 }, { 'h', 9 },
        { 'u', 10 }, { 'j', 11 }, { 'k', 12 }
    };
    if (auto it = kKeyToSemi.find(lower); it != kKeyToSemi.end())
    {
        const int note = (keyboardOctave + 1) * 12 + it->second;
        if (heldQwertyNotes.insert(note).second)
            audioEngine.sendLiveNoteOn(selectedTrackIndex, note, 0.86f);
        return true;
    }

    return false;
}

bool MainComponent::keyStateChanged(bool /*isKeyDown*/, juce::Component* originatingComponent)
{
    if (dynamic_cast<juce::TextEditor*>(originatingComponent) != nullptr || heldQwertyNotes.empty())
        return false;

    static const std::map<int, int> kSemiToChar = {
        { 0, 'A' }, { 1, 'W' }, { 2, 'S' }, { 3, 'E' }, { 4, 'D' },
        { 5, 'F' }, { 6, 'T' }, { 7, 'G' }, { 8, 'Y' }, { 9, 'H' },
        { 10, 'U' }, { 11, 'J' }, { 12, 'K' }
    };

    for (auto it = heldQwertyNotes.begin(); it != heldQwertyNotes.end(); )
    {
        const int semi = *it - (keyboardOctave + 1) * 12;
        bool stillDown = false;
        if (auto cIt = kSemiToChar.find(semi); cIt != kSemiToChar.end())
            stillDown = juce::KeyPress::isKeyCurrentlyDown(cIt->second);
        if (!stillDown)
        {
            audioEngine.sendLiveNoteOff(selectedTrackIndex, *it);
            it = heldQwertyNotes.erase(it);
        }
        else
        {
            ++it;
        }
    }
    return false;
}

} // namespace sluga
