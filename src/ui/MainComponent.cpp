#include "ui/MainComponent.h"

#include <map>

namespace sluga
{

// =============================================================================
// Draggable Horizontal Dock Splitter Bar (Resizes Docked Mixer / Bottom Panels)
// =============================================================================
class MainComponent::DockResizeBar : public juce::Component
{
public:
    explicit DockResizeBar(MainComponent& ownerRef) : owner(ownerRef)
    {
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(dragging || hovered ? theme::accentCyan.withAlpha(0.55f) : theme::borderStrong);
        const int cx = getWidth() / 2;
        g.setColour(dragging || hovered ? theme::textPrimary : theme::textMuted);
        g.fillRoundedRectangle(static_cast<float>(cx - 24), 1.0f, 48.0f, static_cast<float>(getHeight() - 2), 1.5f);
    }

    void mouseEnter(const juce::MouseEvent&) override { hovered = true; repaint(); }
    void mouseExit(const juce::MouseEvent&) override  { hovered = false; repaint(); }

    void mouseDown(const juce::MouseEvent& e) override
    {
        dragging = true;
        startScreenY = e.getScreenY();
        startHeight = owner.bottomDockHeightPx;
        repaint();
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (!dragging)
            return;
        const int dy = startScreenY - e.getScreenY();
        owner.setBottomDockHeight(startHeight + dy);
    }

    void mouseUp(const juce::MouseEvent&) override
    {
        if (!dragging)
            return;
        dragging = false;
        const int h = owner.bottomDockHeightPx;
        owner.audioEngine.mutateMixerFast([h](Project& p) { p.mixerSettings.dockedHeightPx = h; }, false, false);
        repaint();
    }

private:
    MainComponent& owner;
    bool hovered = false;
    bool dragging = false;
    int startScreenY = 0;
    int startHeight = 310;
};

// =============================================================================
// Native Resizable Multi-Monitor Window for Detached Studio Console Mixer
// =============================================================================
class MainComponent::DetachedMixerWindow : public juce::DocumentWindow
{
public:
    DetachedMixerWindow(ConsoleMixerView& mixerView, MainComponent& ownerRef)
        : DocumentWindow("Sluga DAW - Console Mixer",
                         theme::bgDarkest,
                         DocumentWindow::allButtons),
          owner(ownerRef)
    {
        setUsingNativeTitleBar(true);
        setContentNonOwned(&mixerView, false);
        setResizable(true, true);
        setResizeLimits(640, 220, 4096, 2160);
        centreWithSize(1180, 480);
        addKeyListener(&owner);
        setVisible(true);
    }

    ~DetachedMixerWindow() override
    {
        removeKeyListener(&owner);
        clearContentComponent();
    }

    void closeButtonPressed() override
    {
        juce::MessageManager::callAsync([safeOwner = juce::Component::SafePointer<MainComponent>(&owner)]() {
            if (safeOwner != nullptr)
                safeOwner->setMixerDetached(false);
        });
    }

private:
    MainComponent& owner;
};

MainComponent::MainComponent(bool startAudioHardware)
    : fileController(
          audioEngine,
          [this](const juce::String& status) { setInfoText(status); },
          [this]() { forceUiRefresh(); },
          [this]() { if (onQuitApproved) onQuitApproved(); }),
      transportBar(audioEngine),
      inspectorPanel(audioEngine),
      browserPanel(audioEngine),
      arrangementView(audioEngine),
      sessionView(audioEngine),
      deviceChainView(audioEngine),
      pianoRollView(audioEngine),
      stepSequencerView(audioEngine),
      consoleMixerView(audioEngine),
      warpEditor(audioEngine)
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
    addChildComponent(warpEditor);

    dockResizeBar = std::make_unique<DockResizeBar>(*this);
    addAndMakeVisible(*dockResizeBar);

    auto initTabBtn = [this](juce::TextButton& b, BottomTab tab, const juce::Colour& col) {
        b.setColour(juce::TextButton::buttonOnColourId, col);
        b.onClick = [this, tab] { setBottomTab(tab); };
        addAndMakeVisible(b);
    };
    initTabBtn(tabDevicesBtn, BottomTab::DeviceChain, theme::accentCyan);
    initTabBtn(tabPianoBtn,   BottomTab::PianoRoll, theme::accentViolet);
    initTabBtn(tabStepsBtn,   BottomTab::StepSequencer, theme::accentAmber);
    initTabBtn(tabMixerBtn,   BottomTab::ConsoleMixer, theme::accentGreen);
    initTabBtn(tabWarpBtn,    BottomTab::WarpEditor, theme::accentAmber);

    // Wire callbacks to FileMenuController & panels
    transportBar.onFileMenu = [this] { fileController.showFileMenu(transportBar.getFileButton()); };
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

    auto openClipEditor = [this](ClipSelection sel, const juce::String& sourceLabel) {
        selectTrack(sel.trackIndex);
        const auto proj = audioEngine.getProjectCopy();
        bool isAudioClip = false;
        if (sel.trackIndex >= 0 && sel.trackIndex < static_cast<int>(proj.tracks.size()))
        {
            const auto& tr = proj.tracks[static_cast<size_t>(sel.trackIndex)];
            if (sel.isSession && sel.clipIndex >= 0 && sel.clipIndex < kNumSessionScenes
                && tr.sessionClips[static_cast<size_t>(sel.clipIndex)].has_value())
            {
                isAudioClip = (tr.sessionClips[static_cast<size_t>(sel.clipIndex)]->type == ClipType::Audio);
            }
            else if (!sel.isSession && sel.clipIndex >= 0 && sel.clipIndex < static_cast<int>(tr.arrangementClips.size()))
            {
                isAudioClip = (tr.arrangementClips[static_cast<size_t>(sel.clipIndex)].type == ClipType::Audio);
            }
        }

        if (isAudioClip)
        {
            warpEditor.setTargetClip(sel);
            setBottomTab(BottomTab::WarpEditor);
            setInfoText("Editing " + sourceLabel + " Audio clip in Warp & Timestretch Editor");
        }
        else
        {
            pianoRollView.setTargetClip(sel);
            setBottomTab(BottomTab::PianoRoll);
            setInfoText("Editing " + sourceLabel + " MIDI clip in Scale-Locked Piano Roll");
        }
    };

    arrangementView.onTrackSelected = [this](int idx) { selectTrack(idx); };
    arrangementView.onClipOpenedForEdit = [openClipEditor](ClipSelection sel) { openClipEditor(sel, "Arrangement"); };
    arrangementView.onProjectChanged = [this] { forceUiRefresh(); };
    arrangementView.onInfoStatus = [this](const juce::String& s) { setInfoText(s); };

    sessionView.onTrackSelected = [this](int idx) { selectTrack(idx); };
    sessionView.onClipOpenedForEdit = [openClipEditor](ClipSelection sel) { openClipEditor(sel, "Session"); };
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
    consoleMixerView.onExportWavRequested = [this] { fileController.actionExportAudio(ExportScope::FullSong); };
    consoleMixerView.onDetachRequested = [this](bool detach) { setMixerDetached(detach); };
    consoleMixerView.onCloseRequested = [this]() {
        if (isMixerDetached())
            setMixerDetached(false);
        else
        {
            showBottomDock = false;
            transportBar.setPanelToggles(showInspector, showBrowser, showBottomDock);
            resized();
        }
    };
    consoleMixerView.onAudioIoSetupRequested = [this]() { openAudioSettingsDialog(); };
    consoleMixerView.onInfoStatus = [this](const juce::String& s) { setInfoText(s); };
    consoleMixerView.onOpenBuiltInDeviceRequested = [this](int trackIdx, int /*devIdx*/) {
        selectTrack(trackIdx);
        setBottomTab(BottomTab::DeviceChain);
        setInfoText("Otvoren ugradjeni plugin u Device Chainu");
    };

    warpEditor.onProjectChanged = [this] { forceUiRefresh(); };
    warpEditor.onInfoStatus = [this](const juce::String& s) { setInfoText(s); };

    bottomDockHeightPx = std::clamp(audioEngine.getProjectCopy().mixerSettings.dockedHeightPx, 180, 560);
    setMainViewMode(MainViewMode::Arrangement);
    setBottomTab(BottomTab::DeviceChain);
    transportBar.setPanelToggles(showInspector, showBrowser, showBottomDock);
    selectTrack(2); // Default focus on Twin Guitar track so users immediately see PolySynth + Fender Amp + EQ!
    warpEditor.selectFirstAudioClipInProject();
    audioEngine.markProjectClean();
    forceUiRefresh();

    startTimerHz(30);
    setSize(1440, 860);
}

MainComponent::~MainComponent()
{
    stopTimer();
    setMixerDetached(false);
    removeKeyListener(this);
    setLookAndFeel(nullptr);
}

void MainComponent::setInfoText(const juce::String& text)
{
    infoViewText = text;
    repaint(statusBarRect);
}

juce::String MainComponent::getWindowTitle() const
{
    return fileController.buildWindowTitle();
}

void MainComponent::updateWindowTitleIfNeeded()
{
    const auto title = fileController.buildWindowTitle();
    if (title != lastWindowTitle)
    {
        lastWindowTitle = title;
        if (onWindowTitleChanged)
            onWindowTitleChanged(title);
    }
}

void MainComponent::requestApplicationClose()
{
    fileController.actionExit();
}

void MainComponent::openProjectFromExternalPath(const juce::File& slugaFile)
{
    if (slugaFile.existsAsFile())
        fileController.actionOpenSpecificProject(slugaFile);
}

void MainComponent::checkCrashRecoveryOnStartup()
{
    fileController.checkAndOfferCrashRecovery();
}

void MainComponent::markCleanShutdown()
{
    fileController.markCleanShutdown();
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

void MainComponent::setBottomDockHeight(int heightPx)
{
    const int maxAllowed = std::max(220, getHeight() - 220);
    bottomDockHeightPx = std::clamp(heightPx, 175, std::min(620, maxAllowed));
    resized();
}

void MainComponent::setMixerDetached(bool detached)
{
    if (detached == isMixerDetached())
        return;

    if (detached)
    {
        removeChildComponent(&consoleMixerView);
        consoleMixerView.setVisible(true);
        consoleMixerView.setDetachedState(true);
        detachedMixerWindow = std::make_unique<DetachedMixerWindow>(consoleMixerView, *this);
        if (activeBottomTab == BottomTab::ConsoleMixer)
            setBottomTab(BottomTab::DeviceChain);
        setInfoText("Mikser je odvojen u zaseban prozor (moze se prebaciti na drugi monitor)");
    }
    else
    {
        detachedMixerWindow.reset();
        consoleMixerView.setDetachedState(false);
        addChildComponent(consoleMixerView);
        setBottomTab(BottomTab::ConsoleMixer);
        setInfoText("Mikser je ponovo pripojen ispod aranzmana");
    }
    resized();
}

void MainComponent::setBottomTab(BottomTab tab)
{
    if (tab == BottomTab::ConsoleMixer && isMixerDetached())
    {
        if (detachedMixerWindow)
            detachedMixerWindow->toFront(true);
        return;
    }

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
    tabWarpBtn.setToggleState(tab == BottomTab::WarpEditor, juce::dontSendNotification);

    deviceChainView.setVisible(showBottomDock && tab == BottomTab::DeviceChain);
    pianoRollView.setVisible(showBottomDock && tab == BottomTab::PianoRoll);
    stepSequencerView.setVisible(showBottomDock && tab == BottomTab::StepSequencer);
    if (!isMixerDetached())
        consoleMixerView.setVisible(showBottomDock && tab == BottomTab::ConsoleMixer);
    warpEditor.setVisible(showBottomDock && tab == BottomTab::WarpEditor);
    resized();
}

void MainComponent::selectTrack(int trackIndex)
{
    const auto proj = audioEngine.getProjectCopy();
    selectedTrackIndex = std::clamp(trackIndex, 0, std::max(0, static_cast<int>(proj.tracks.size()) - 1));
    audioEngine.setSelectedTrackIndex(selectedTrackIndex);
    pianoRollView.setTargetClip({ selectedTrackIndex, false, 0 });
    if (selectedTrackIndex >= 0 && selectedTrackIndex < static_cast<int>(proj.tracks.size()))
    {
        const auto& tr = proj.tracks[static_cast<size_t>(selectedTrackIndex)];
        for (size_t ci = 0; ci < tr.arrangementClips.size(); ++ci)
        {
            if (tr.arrangementClips[ci].type == ClipType::Audio && tr.arrangementClips[ci].audio.isValid())
            {
                warpEditor.setTargetClip({ selectedTrackIndex, false, static_cast<int>(ci) });
                break;
            }
        }
    }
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
    warpEditor.syncFromEngine(proj, tel);
    updateWindowTitleIfNeeded();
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
        const int maxDock = std::max(175, area.getHeight() - 160);
        const int clampedH = std::clamp(bottomDockHeightPx, 175, maxDock);
        auto dockArea = area.removeFromBottom(clampedH);
        if (dockResizeBar)
        {
            dockResizeBar->setVisible(true);
            dockResizeBar->setBounds(dockArea.removeFromTop(5));
        }

        bottomTabBarRect = dockArea.removeFromTop(28);
        auto tabs = bottomTabBarRect.reduced(8, 3);
        tabDevicesBtn.setVisible(true);
        tabPianoBtn.setVisible(true);
        tabStepsBtn.setVisible(true);
        tabMixerBtn.setVisible(true);
        tabWarpBtn.setVisible(true);
        tabDevicesBtn.setBounds(tabs.removeFromLeft(130)); tabs.removeFromLeft(4);
        tabPianoBtn.setBounds(tabs.removeFromLeft(116)); tabs.removeFromLeft(4);
        tabStepsBtn.setBounds(tabs.removeFromLeft(152)); tabs.removeFromLeft(4);
        tabMixerBtn.setBounds(tabs.removeFromLeft(134)); tabs.removeFromLeft(4);
        tabWarpBtn.setBounds(tabs.removeFromLeft(126));

        deviceChainView.setBounds(dockArea);
        pianoRollView.setBounds(dockArea);
        stepSequencerView.setBounds(dockArea);
        if (!isMixerDetached())
            consoleMixerView.setBounds(dockArea);
        warpEditor.setBounds(dockArea);
    }
    else
    {
        bottomTabBarRect = {};
        if (dockResizeBar)
            dockResizeBar->setVisible(false);
        tabDevicesBtn.setVisible(false);
        tabPianoBtn.setVisible(false);
        tabStepsBtn.setVisible(false);
        tabMixerBtn.setVisible(false);
        tabWarpBtn.setVisible(false);
        deviceChainView.setVisible(false);
        pianoRollView.setVisible(false);
        stepSequencerView.setVisible(false);
        if (!isMixerDetached())
            consoleMixerView.setVisible(false);
        warpEditor.setVisible(false);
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
    else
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
    const auto proj = audioEngine.getProjectCopy();
    juce::String pdcPart;
    if (tel.mixerLatencySamples > 0)
        pdcPart = "  |  PDC: " + juce::String(tel.mixerLatencySamples) + " smp";

    const juce::String rightStats =
        "Keys: A-K [Oct C" + juce::String(keyboardOctave) + "]  |  "
        + juce::String(static_cast<int>(tel.sampleRate)) + " Hz / " + juce::String(proj.bitDepth) + "-bit  |  "
        + juce::String(tel.bufferSize) + " smp" + pdcPart + "  |  "
        + tel.activeDeviceName;

    g.setColour(theme::textMuted);
    g.setFont(juce::Font(juce::FontOptions(10.5f)));
    g.drawText(rightStats, sr.removeFromRight(560), juce::Justification::centredRight, true);

    g.setColour(theme::accentAmber);
    g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
    g.drawText("INFO", sr.removeFromLeft(36), juce::Justification::centredLeft, false);

    g.setColour(theme::textSecondary);
    g.setFont(juce::Font(juce::FontOptions(10.5f)));
    g.drawText(infoViewText, sr, juce::Justification::centredLeft, true);
}

// =============================================================================
// Global Drag-and-Drop (.sluga, .mid, Audio)
// =============================================================================
bool MainComponent::isInterestedInFileDrag(const juce::StringArray& files)
{
    for (const auto& f : files)
    {
        const auto ext = juce::File(f).getFileExtension().toLowerCase();
        if (ext == ".sluga" || ext == ".mid" || ext == ".midi"
            || ext == ".wav" || ext == ".aiff" || ext == ".aif"
            || ext == ".flac" || ext == ".ogg" || ext == ".mp3")
            return true;
    }
    return false;
}

void MainComponent::filesDropped(const juce::StringArray& files, int /*x*/, int /*y*/)
{
    fileController.handleDroppedFiles(files);
}

// =============================================================================
// Edit & Studio Menus
// =============================================================================
void MainComponent::showEditMenu()
{
    const bool hasOpen = fileController.getProjectManager().hasOpenProject();
    juce::PopupMenu m;
    m.addItem(1, "Undo\tCtrl+Z", hasOpen && audioEngine.canUndo());
    m.addItem(2, "Redo\tCtrl+Y", hasOpen && audioEngine.canRedo());
    m.addSeparator();
    m.addItem(3, "Add Synth / MIDI Track", hasOpen);
    m.addItem(4, "Add Drum Track (Impact Rack)", hasOpen);
    m.addItem(5, "Add Guitar Track (Twin & Tweed Amp)", hasOpen);
    m.addItem(6, "Add Audio Track", hasOpen);
    m.addSeparator();
    m.addItem(7, "Delete Selected Track", hasOpen && audioEngine.getProjectCopy().tracks.size() > 1);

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
    m.addItem(3, "Load Studio Demo Session");
    m.addItem(4, "Toggle Arrangement / Session / Split\tTab");
    m.addItem(5, "Open Console Mixer\tF4");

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
                fileController.getProjectManager().initializeWithDemoSession();
                setInfoText("Loaded Sluga Studio Demo Session (C Minor)");
                forceUiRefresh();
                break;
            case 4:
                setMainViewMode(static_cast<MainViewMode>((static_cast<int>(mainViewMode) + 1) % 3));
                break;
            case 5:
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

// =============================================================================
// Keyboard Shortcuts + File Menu Shortcuts + Computer Musical Typing
// =============================================================================
bool MainComponent::keyPressed(const juce::KeyPress& key, juce::Component* originatingComponent)
{
    if (dynamic_cast<juce::TextEditor*>(originatingComponent) != nullptr)
        return false;

    // 1. All File Menu shortcuts first (Alt+F, Alt+F4, Ctrl+N/O/W/S/Shift+S/Alt+S/I/Shift+I/Shift+E/,)
    if (fileController.handleKeyPress(key, transportBar.getFileButton()))
        return true;

    // 1b. Studio Console Mixer shortcuts (Ctrl+C, Ctrl+V, Ctrl+G, Ctrl+Shift+G, Alt+G)
    if (isMixerDetached() || (showBottomDock && activeBottomTab == BottomTab::ConsoleMixer))
    {
        if (consoleMixerView.handleKeyPress(key))
            return true;
    }

    // 2. Transport, View & Undo/Redo shortcuts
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
    if (key == juce::KeyPress::F5Key) { setBottomTab(BottomTab::WarpEditor); return true; }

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
