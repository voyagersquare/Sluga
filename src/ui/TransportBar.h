#pragma once

#include "engine/AudioEngine.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace sluga
{

enum class MainViewMode
{
    Arrangement = 0,
    Session,
    Split // Simultaneous Session + Arrangement hybrid!
};

class TransportBar : public juce::Component
{
public:
    explicit TransportBar(AudioEngine& engine);

    void paint(juce::Graphics& g) override;
    void resized() override;

    void syncFromEngine(const Project& proj, const EngineTelemetry& tel);
    void setActiveViewMode(MainViewMode mode);
    void setPanelToggles(bool showInspector, bool showBrowser, bool showBottom);
    juce::Component* getFileButton() { return &fileBtn; }

    // Callbacks to MainComponent
    std::function<void()> onFileMenu;
    std::function<void()> onEditMenu;
    std::function<void()> onStudioMenu;
    std::function<void(MainViewMode)> onViewModeChanged;
    std::function<void(bool)> onInspectorToggled;
    std::function<void(bool)> onBrowserToggled;
    std::function<void(bool)> onBottomToggled;
    std::function<void()> onProjectChanged;
    std::function<void(const juce::String&)> onInfoHover;

private:
    AudioEngine& audioEngine;
    EngineTelemetry lastTelemetry;
    double cachedBpm = 120.0;
    int cachedTimeSigNum = 4;

    juce::TextButton fileBtn { "File" };
    juce::TextButton editBtn { "Edit" };
    juce::TextButton studioBtn { "Studio" };

    juce::Slider bpmSlider;
    juce::ComboBox keyRootBox;
    juce::ComboBox keyScaleBox;
    juce::TextButton metroBtn { "Click" };
    juce::TextButton metroModeBtn { "Drum" };

    juce::TextButton rtzBtn { "|<" };
    juce::TextButton playBtn { "PLAY" };
    juce::TextButton stopBtn { "STOP" };
    juce::TextButton recBtn { "REC" };
    juce::TextButton loopBtn { "LOOP" };

    juce::TextButton arrViewBtn { "ARR" };
    juce::TextButton sessViewBtn { "SESS" };
    juce::TextButton splitViewBtn { "SPLIT" };

    juce::TextButton inspToggleBtn { "INSP" };
    juce::TextButton brwsToggleBtn { "BRWS" };
    juce::TextButton dockToggleBtn { "DOCK" };

    juce::Rectangle<int> timecodeRect;
    juce::Rectangle<int> meterRect;
    juce::Rectangle<int> cpuRect;
    juce::Rectangle<int> brandRect;

    bool updatingUi = false;
};

} // namespace sluga
