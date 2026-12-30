#pragma once

#include "engine/AudioEngine.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <vector>

namespace sluga
{

// Right Panel: Ableton Live 12 Smart Browser + Studio Pro Drag/Double-Click Loader
class BrowserPanel : public juce::Component,
                     public juce::ListBoxModel
{
public:
    explicit BrowserPanel(AudioEngine& engine);

    void paint(juce::Graphics& g) override;
    void resized() override;
    void refreshItems();

    // ListBoxModel
    int getNumRows() override;
    void paintListBoxItem(int rowNumber, juce::Graphics& g, int width, int height, bool rowIsSelected) override;
    void listBoxItemDoubleClicked(int row, const juce::MouseEvent&) override;

    std::function<void()> onProjectChanged;
    std::function<void(const juce::String&)> onInfoStatus;

private:
    struct BrowserEntry
    {
        juce::String name;
        juce::String category; // "Inst", "Amp", "FX", "VST3", "Chord"
        juce::String subtitle;
        DeviceType deviceType = DeviceType::ParametricEQ;
        int presetIdx = -1;
        juce::String pluginId;
        juce::Colour tagColour;
    };

    void rebuildFilteredList();
    void activateEntry(int row);

    AudioEngine& audioEngine;
    juce::TextEditor searchBox;
    std::array<juce::TextButton, 5> catBtns; // All, Inst, Amp, FX, VST3
    int activeCategory = 0;
    juce::ListBox listBox;
    juce::TextButton loadSelectedBtn { "+ Load to Track" };
    juce::TextButton scanVstBtn { "Scan VST3" };

    std::vector<BrowserEntry> allEntries;
    std::vector<BrowserEntry> filteredEntries;
};

} // namespace sluga
