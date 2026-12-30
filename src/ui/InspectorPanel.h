#pragma once

#include "engine/AudioEngine.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace sluga
{

// Left Panel: Fender Studio Pro 8 Track Inspector + Channel Overview + Chord Assistant
class InspectorPanel : public juce::Component
{
public:
    explicit InspectorPanel(AudioEngine& engine);

    void paint(juce::Graphics& g) override;
    void resized() override;

    void syncFromProject(const Project& project, int selectedTrackIdx);

    std::function<void()> onProjectChanged;
    std::function<void(const juce::String&)> onInfoStatus;

private:
    AudioEngine& audioEngine;
    Project cachedProject;
    int selectedTrack = 0;
    bool updatingUi = false;

    juce::TextEditor trackNameEditor;
    juce::TextButton muteBtn { "M" };
    juce::TextButton soloBtn { "S" };
    juce::TextButton armBtn { "R" };
    juce::TextButton monBtn { "IN" };

    juce::Slider volSlider;
    juce::Slider trimSlider; // Fender Studio Pro 8.2 Trim Gain!
    juce::Slider panSlider;
    juce::Slider sendASlider;
    juce::Slider sendBSlider;
    juce::ComboBox tempoModeBox;

    juce::TextButton addDeviceBtn { "+ Add FX / Amp / VST3" };

    // Fender Studio Pro 8 Chord Assistant (7 diatonic chord pads + progression drop)
    std::array<juce::TextButton, 7> chordButtons;
    std::vector<ChordInfo> currentChords;
    juce::TextButton dropProgBtn { "Insert Chord Progression" };

    juce::Rectangle<int> insertsArea;
    juce::Rectangle<int> headerArea;
    juce::Rectangle<int> chordHeaderArea;

    void showAddDeviceMenu();
    void showDropProgressionMenu();
};

} // namespace sluga
