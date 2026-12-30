#pragma once

#include "engine/AudioEngine.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace sluga
{

// Fender Studio Pro 8 Pattern / 16-Step Drum Sequencer
class StepSequencerView : public juce::Component
{
public:
    explicit StepSequencerView(AudioEngine& engine);

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;

    void syncFromEngine(const Project& project, const EngineTelemetry& tel, int selectedTrackIdx);

    std::function<void()> onProjectChanged;
    std::function<void(const juce::String&)> onInfoStatus;

private:
    static constexpr int kToolbarHeight = 32;
    static constexpr int kLabelWidth = 104;

    void commitPatternToTrackClip(Project& p, int trackIdx);

    AudioEngine& audioEngine;
    Project cachedProject;
    EngineTelemetry lastTelemetry;
    int selectedTrack = 0;
    uint32_t rngSeed = 777;

    juce::ComboBox kitBox;
    juce::Slider swingSlider;
    juce::TextButton randomBtn { "Groove Gen" };
    juce::TextButton clearBtn { "Clear" };
    juce::TextButton applyBtn { "Sync to Clip" };
};

} // namespace sluga
