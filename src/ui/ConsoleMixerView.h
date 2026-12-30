#pragma once

#include "engine/AudioEngine.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include <vector>

namespace sluga
{

// Fender Studio Pro 8 Console Mixing Desk: Channel Strips + Returns A/B + Master Bus with Dim Solo & Limiter
class ConsoleMixerView : public juce::Component
{
public:
    explicit ConsoleMixerView(AudioEngine& engine);
    ~ConsoleMixerView() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    void syncFromEngine(const Project& project, const EngineTelemetry& tel, int selectedTrackIdx);

    std::function<void(int)> onTrackSelected;
    std::function<void()> onProjectChanged;
    std::function<void()> onExportWavRequested;

private:
    class ChannelStrip;
    class MasterStrip;

    void rebuildStripsIfNeeded();

    AudioEngine& audioEngine;
    Project cachedProject;
    EngineTelemetry lastTelemetry;
    int selectedTrack = 0;
    juce::String lastStripSignature;

    juce::Viewport viewport;
    juce::Component stripsContainer;
    std::vector<std::unique_ptr<ChannelStrip>> strips;
    std::unique_ptr<MasterStrip> masterStrip;
};

} // namespace sluga
