#pragma once

#include "engine/AudioEngine.h"
#include "ui/ArrangementView.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace sluga
{

// Ableton Live 12 Session Clip Launcher Grid with Scenes & Print-to-Arrangement
class SessionView : public juce::Component
{
public:
    explicit SessionView(AudioEngine& engine);

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;

    void syncFromEngine(const Project& project, const EngineTelemetry& tel, int selectedTrackIdx);

    std::function<void(int)> onTrackSelected;
    std::function<void(ClipSelection)> onClipOpenedForEdit;
    std::function<void()> onProjectChanged;
    std::function<void(const juce::String&)> onInfoStatus;

private:
    static constexpr int kTopBarHeight = 30;
    static constexpr int kTrackHeaderH = 38;
    static constexpr int kSlotHeight = 36;
    static constexpr int kFooterHeight = 44;
    static constexpr int kMasterColW = 148;

    int getTrackColumnWidth() const;

    AudioEngine& audioEngine;
    Project cachedProject;
    EngineTelemetry lastTelemetry;
    int selectedTrack = 0;

    juce::ComboBox quantizeBox;
    juce::TextButton stopAllBtn { "Stop All Clips" };
    juce::TextButton printSceneBtn { "Print Scene -> Arr" };
    int lastLaunchedScene = 0;
};

} // namespace sluga
