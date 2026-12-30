#pragma once

#include "engine/AudioEngine.h"
#include "mixer/MixerRoutingGraph.h"
#include "mixer/MixerTypes.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace sluga
{

// Reusable settings clipboard for Copy/Paste Channel Settings (never overwrites name, colour, or input!)
struct ChannelSettingsClipboard
{
    bool valid = false;
    float volumeDb = 0.0f;
    float trimDb = 0.0f;
    float pan = 0.0f;
    bool phaseInvert = false;
    bool insertsBypassed = false;
    bool busMonoMode = false;
    BusMixFxType busMixFx = BusMixFxType::None;
    float busMixFxDrive = 0.35f;
    AutomationMode automationMode = AutomationMode::Read;
    std::vector<DeviceState> devices;
    std::vector<SendSlot> sends;
};

// Studio Console Mixer (Fender Studio Pro 8 + Ableton Live 12 workflow):
// - Virtualized O(visible) rendering for smooth 100+ channel scrolling
// - 60 fps lock-free Peak / Peak-Hold / RMS / LUFS meters with click-to-reset overload
// - Full 11-section channel strip anatomy with compact adaptive height
// - Drag-reorder & Alt+drag copy inserts, pre/post sends with DAG cycle guard
// - Multi-select (Ctrl/Shift) preserving relative dB, Groups, VCA, Bus Mix FX, Main Pre/Post Inserts, Listen Bus
// - Detachable into a separate multi-monitor window via MainComponent
class ConsoleMixerView : public juce::Component,
                         private juce::Timer
{
public:
    explicit ConsoleMixerView(AudioEngine& engine);
    ~ConsoleMixerView() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void timerCallback() override;

    void syncFromEngine(const Project& project, const EngineTelemetry& tel, int selectedTrackIdx);

    // Handle mixer shortcuts (Ctrl+C, Ctrl+V, Ctrl+G, Ctrl+Shift+G, Alt+G)
    bool handleKeyPress(const juce::KeyPress& key);

    // Window docking state (controlled by MainComponent)
    void setDetachedState(bool detached);
    bool isDetached() const noexcept { return detachedState; }

    // Programmatic mixer operations (used by context menu, shortcuts, and automated tests)
    void selectChannelById(const juce::String& trackId, bool toggleCtrl = false, bool rangeShift = false);
    const std::set<juce::String>& getSelectedChannelIds() const noexcept { return selectedChannelIds; }
    bool hasClipboardSettings() const noexcept { return clipboard.valid; }

    bool copyChannelSettings(const juce::String& sourceTrackId);
    bool pasteChannelSettings(const std::set<juce::String>& targetTrackIds);
    bool groupSelectedTracks();
    bool dissolveGroupForChannel(const juce::String& trackId);
    juce::String addVcaForSelectedChannels();
    juce::String addBusForSelectedChannels();
    juce::String addChannelOfType(TrackType type);
    void applyTrackPreset(const juce::String& trackId, const juce::String& presetName);
    void toggleSuspendGroups();

    // Inspection hooks for performance & virtualization acceptance tests
    int getLastRenderedChannelCount() const noexcept;
    int getVisibleChannelCount() const noexcept { return static_cast<int>(visibleTrackIndices.size()); }
    juce::Viewport& getStripsViewport() noexcept { return viewport; }

    // Callbacks to MainComponent
    std::function<void(int)> onTrackSelected;
    std::function<void()> onProjectChanged;
    std::function<void()> onExportWavRequested;
    std::function<void(bool)> onDetachRequested;
    std::function<void()> onCloseRequested;
    std::function<void()> onAudioIoSetupRequested;
    std::function<void(const juce::String&)> onInfoStatus;
    std::function<void(int, int)> onOpenBuiltInDeviceRequested; // (trackIndex, deviceIndex)

private:
    class ToolColumn;
    class ChannelListDrawer;
    class VirtualizedStripsCanvas;
    class MainAndListenPanel;

    struct MeterBallistics
    {
        float dispPeakL = 0.0f;
        float dispPeakR = 0.0f;
        float holdPeakL = 0.0f;
        float holdPeakR = 0.0f;
        int holdFramesL = 0;
        int holdFramesR = 0;
        float dispRmsL = 0.0f;
        float dispRmsR = 0.0f;
        bool clipL = false;
        bool clipR = false;

        void update60Fps(const MeterSnapshot& raw) noexcept;
        void resetClipVisual() noexcept { clipL = false; clipR = false; }
    };

    void rebuildVisibleIndices();
    int getStripWidth() const noexcept;
    void ensureValidSelection();
    std::set<juce::String> collectAffectedChannels(const juce::String& primaryTrackId,
                                                   bool checkLinkFader,
                                                   bool checkLinkMute,
                                                   bool checkLinkSolo,
                                                   bool checkLinkRecord) const;
    void showChannelContextMenu(const juce::String& trackId, juce::Point<int> screenPos);
    void showAddInsertMenu(const juce::String& trackId, bool isMainPre, bool isMainPost, juce::Point<int> screenPos);
    void showAddSendMenu(const juce::String& trackId, juce::Point<int> screenPos);
    void showOutputRoutingMenu(const juce::String& trackId, juce::Point<int> screenPos);
    void showInputRoutingMenu(const juce::String& trackId, juce::Point<int> screenPos);
    void showSettingsMenu(juce::Component* target);
    void showFilterMenu(juce::Component* target);
    void showCycleRejectedMessage(const juce::String& reason);
    void notifyStatus(const juce::String& msg);
    void notifyProjectChanged();

    AudioEngine& audioEngine;
    Project cachedProject;
    MixerExecutionPlan cachedPlan;
    EngineTelemetry lastTelemetry;
    uint64_t lastSyncedRevision = 0;
    int selectedTrackIndex = 0;

    std::set<juce::String> selectedChannelIds;
    juce::String anchorChannelId;
    ChannelSettingsClipboard clipboard;

    bool detachedState = false;
    bool showChannelListDrawer = false;

    std::vector<int> visibleTrackIndices; // Indices into cachedProject.tracks after filter + !hiddenInMixer
    std::vector<MeterBallistics> channelMeters;
    MeterBallistics mainMeterBallistics;
    MeterBallistics listenMeterBallistics;

    std::unique_ptr<ToolColumn> toolColumn;
    std::unique_ptr<ChannelListDrawer> channelListDrawer;
    juce::Viewport viewport;
    std::unique_ptr<VirtualizedStripsCanvas> stripsCanvas;
    std::unique_ptr<MainAndListenPanel> mainAndListenPanel;
};

} // namespace sluga
