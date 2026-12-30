#pragma once

#include "engine/AudioEngine.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace sluga
{

// Ableton Live 12 Horizontal Signal Chain Rack with Fender Amp, EQ+FFT, Comp+GR, PolySynth, Drum Pads & VST3
class DeviceChainView : public juce::Component
{
public:
    explicit DeviceChainView(AudioEngine& engine);
    ~DeviceChainView() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    void syncFromEngine(const Project& project, const EngineTelemetry& tel, int selectedTrackIdx);

    std::function<void()> onProjectChanged;
    std::function<void(const juce::String&)> onInfoStatus;

private:
    class DeviceCard;

    void rebuildCardsIfNeeded();

    AudioEngine& audioEngine;
    Project cachedProject;
    EngineTelemetry lastTelemetry;
    int selectedTrack = 0;
    juce::String lastStructureSignature;

    juce::Viewport viewport;
    juce::Component rackContainer;
    std::vector<std::unique_ptr<DeviceCard>> cards;
    juce::TextButton addDeviceBtn { "+ Add Device" };
};

} // namespace sluga
