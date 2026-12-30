#pragma once

#include "engine/AudioEngine.h"
#include "ui/ArrangementView.h"
#include "ui/BrowserPanel.h"
#include "ui/ConsoleMixerView.h"
#include "ui/DeviceChainView.h"
#include "ui/InspectorPanel.h"
#include "ui/PianoRollView.h"
#include "ui/SessionView.h"
#include "ui/SlugaLookAndFeel.h"
#include "ui/StepSequencerView.h"
#include "ui/TransportBar.h"

#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <memory>
#include <set>

namespace sluga
{

enum class BottomTab
{
    DeviceChain = 0,
    PianoRoll,
    StepSequencer,
    ConsoleMixer
};

class MainComponent : public juce::Component,
                      public juce::Timer,
                      public juce::KeyListener
{
public:
    explicit MainComponent(bool startAudioHardware = true);
    ~MainComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void timerCallback() override;

    // Keyboard shortcuts + Ableton-style QWERTY musical typing
    using juce::Component::keyPressed;
    using juce::Component::keyStateChanged;
    bool keyPressed(const juce::KeyPress& key, juce::Component* originatingComponent) override;
    bool keyStateChanged(bool isKeyDown, juce::Component* originatingComponent) override;

    // Programmatic view helpers (also used by automated UI snapshot preview)
    void setMainViewMode(MainViewMode mode);
    void setBottomTab(BottomTab tab);
    void selectTrack(int trackIndex);
    void forceUiRefresh();

    AudioEngine& getAudioEngine() { return audioEngine; }
    ArrangementView& getArrangementView() { return arrangementView; }

private:
    void showFileMenu();
    void showEditMenu();
    void showStudioMenu();
    void openAudioSettingsDialog();
    void saveProjectDialog(bool forceSaveAs);
    void openProjectDialog();
    void importAudioDialog();
    void exportWavDialog();
    void setInfoText(const juce::String& text);

    SlugaLookAndFeel lookAndFeel;
    AudioEngine audioEngine;

    TransportBar transportBar;
    InspectorPanel inspectorPanel;
    BrowserPanel browserPanel;
    ArrangementView arrangementView;
    SessionView sessionView;

    DeviceChainView deviceChainView;
    PianoRollView pianoRollView;
    StepSequencerView stepSequencerView;
    ConsoleMixerView consoleMixerView;

    juce::TextButton tabDevicesBtn { "1  Device Chain" };
    juce::TextButton tabPianoBtn   { "2  Piano Roll" };
    juce::TextButton tabStepsBtn   { "3  Pattern Sequencer" };
    juce::TextButton tabMixerBtn   { "4  Console Mixer" };

    MainViewMode mainViewMode = MainViewMode::Arrangement;
    BottomTab activeBottomTab = BottomTab::DeviceChain;
    bool showInspector = true;
    bool showBrowser = true;
    bool showBottomDock = true;
    int selectedTrackIndex = 0;

    juce::File currentProjectFile;
    juce::String infoViewText = "Ready - Press Space to play demo session, Tab to switch Arrangement/Session/Split, or A-K to play live notes.";
    int keyboardOctave = 4;
    std::set<int> heldQwertyNotes;

    std::unique_ptr<juce::FileChooser> activeFileChooser;
    juce::Rectangle<int> bottomTabBarRect;
    juce::Rectangle<int> statusBarRect;
};

} // namespace sluga
