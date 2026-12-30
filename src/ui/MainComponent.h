#pragma once

#include "engine/AudioEngine.h"
#include "ui/ArrangementView.h"
#include "ui/BrowserPanel.h"
#include "ui/ConsoleMixerView.h"
#include "ui/DeviceChainView.h"
#include "ui/FileMenuController.h"
#include "ui/InspectorPanel.h"
#include "ui/PianoRollView.h"
#include "ui/SessionView.h"
#include "ui/SlugaLookAndFeel.h"
#include "ui/StepSequencerView.h"
#include "ui/TransportBar.h"
#include "ui/WarpEditor.h"

#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include <set>

namespace sluga
{

enum class BottomTab
{
    DeviceChain = 0,
    PianoRoll,
    StepSequencer,
    ConsoleMixer,
    WarpEditor
};

class MainComponent : public juce::Component,
                      public juce::Timer,
                      public juce::KeyListener,
                      public juce::FileDragAndDropTarget
{
public:
    explicit MainComponent(bool startAudioHardware = true);
    ~MainComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void timerCallback() override;

    // Keyboard shortcuts + File menu shortcuts (Alt+F, Ctrl+N/O/W/S/I/E/,, Alt+F4) + QWERTY typing
    using juce::Component::keyPressed;
    using juce::Component::keyStateChanged;
    bool keyPressed(const juce::KeyPress& key, juce::Component* originatingComponent) override;
    bool keyStateChanged(bool isKeyDown, juce::Component* originatingComponent) override;

    // Global Drag-and-Drop (.sluga projects, MIDI files, audio files)
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    // Window lifecycle & Explorer integration hooks
    void requestApplicationClose();
    void openProjectFromExternalPath(const juce::File& slugaFile);
    void checkCrashRecoveryOnStartup();
    void markCleanShutdown();
    juce::String getWindowTitle() const;

    std::function<void(const juce::String&)> onWindowTitleChanged;
    std::function<void()> onQuitApproved;

    // Programmatic view helpers
    void setMainViewMode(MainViewMode mode);
    void setBottomTab(BottomTab tab);
    void setBottomDockHeight(int heightPx);
    void setMixerDetached(bool detached);
    bool isMixerDetached() const noexcept { return detachedMixerWindow != nullptr; }
    void selectTrack(int trackIndex);
    void forceUiRefresh();

    AudioEngine& getAudioEngine() { return audioEngine; }
    ArrangementView& getArrangementView() { return arrangementView; }
    ConsoleMixerView& getConsoleMixerView() { return consoleMixerView; }
    WarpEditor& getWarpEditor() { return warpEditor; }
    FileMenuController& getFileMenuController() { return fileController; }

private:
    class DockResizeBar;
    class DetachedMixerWindow;

    void showEditMenu();
    void showStudioMenu();
    void openAudioSettingsDialog();
    void setInfoText(const juce::String& text);
    void updateWindowTitleIfNeeded();

    SlugaLookAndFeel lookAndFeel;
    AudioEngine audioEngine;
    FileMenuController fileController;

    TransportBar transportBar;
    InspectorPanel inspectorPanel;
    BrowserPanel browserPanel;
    ArrangementView arrangementView;
    SessionView sessionView;

    DeviceChainView deviceChainView;
    PianoRollView pianoRollView;
    StepSequencerView stepSequencerView;
    ConsoleMixerView consoleMixerView;
    WarpEditor warpEditor;

    std::unique_ptr<DockResizeBar> dockResizeBar;
    std::unique_ptr<DetachedMixerWindow> detachedMixerWindow;

    juce::TextButton tabDevicesBtn { "1  Device Chain" };
    juce::TextButton tabPianoBtn   { "2  Piano Roll" };
    juce::TextButton tabStepsBtn   { "3  Pattern Sequencer" };
    juce::TextButton tabMixerBtn   { "4  Console Mixer" };
    juce::TextButton tabWarpBtn    { "5  Warp Editor" };

    MainViewMode mainViewMode = MainViewMode::Arrangement;
    BottomTab activeBottomTab = BottomTab::DeviceChain;
    bool showInspector = true;
    bool showBrowser = true;
    bool showBottomDock = true;
    int bottomDockHeightPx = 310;
    int selectedTrackIndex = 0;

    juce::String lastWindowTitle;
    juce::String infoViewText = "Ready - Press Space to play demo session, Alt+F for File Menu, Tab to switch Arrangement/Session/Split, or A-K to play notes.";
    int keyboardOctave = 4;
    std::set<int> heldQwertyNotes;

    juce::Rectangle<int> bottomTabBarRect;
    juce::Rectangle<int> statusBarRect;
};

} // namespace sluga
