#pragma once

#include "engine/AudioEngine.h"
#include "ui/ArrangementView.h"
#include "warp/AudioQuantizer.h"
#include "warp/TransientAnalyzer.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <optional>

namespace sluga
{

// Interactive Warp & Timestretch Editor docked in Sluga's bottom panel (Tab 5 / F5, or double-click audio clip).
//
// Features:
// - Warped stereo waveform rendering mapped pixel-by-pixel through WarpMap::beatToSource
// - Manual transient creation: double-click anywhere on the audio waveform/transient to add a
//   refined attack transient (Shift+double-click for exact sample), preserved across re-analysis
// - Direct transient stretching (Audio Bend workflow): drag ANY detected or manual transient
//   across the waveform to stretch it smoothly with optional Auto-Pin Neighbors
// - Real Warp Markers: drag to move beat (alters only adjacent segments), Shift/Alt+drag to slide
//   waveform under marker, double-click/Delete to remove, right-click context menu everywhere
// - Snap to grid (straight & triplet divisions), Undo/Redo, Lock Clip Start/End Bounds
// - Musical commands: Warp From Here, Set 1.1.1 Here, Halve BPM, Double BPM, Reset Warp
// - Auto-Warp with estimated BPM, confidence, and x0.5 / x2 tempo buttons
// - Audio Quantize (triplets, Strength 0..100 %, Swing 0..100 %) + phase-locked Drum Group linking
// - Track Tempo Mode (Don't Follow / Follow / Timestretch) + all 7 Warp Modes & mode-specific controls
class WarpEditor : public juce::Component
{
public:
    explicit WarpEditor(AudioEngine& engine);

    void paint(juce::Graphics& g) override;
    void resized() override;

    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;
    bool keyPressed(const juce::KeyPress& key) override;

    void setTargetClip(ClipSelection selection);
    bool selectFirstAudioClipInProject();
    void syncFromEngine(const Project& project, const EngineTelemetry& tel);

    // Programmatic transient & bend-stretch actions (shared by mouse UI, context menus, and automated tests)
    bool createManualTransientAtSample(int64_t approxSample,
                                       bool refineToAttack = true,
                                       bool alsoPromoteWarpMarker = true);
    bool removeManualTransientAtIndex(size_t transientIndex);
    std::optional<size_t> prepareTransientForBendStretch(size_t transientIndex, bool pinNeighbors);
    void setPinNeighborsEnabled(bool enabled);
    bool isPinNeighborsEnabled() const noexcept { return pinNeighborsBtn.getToggleState(); }

    std::function<void()> onProjectChanged;
    std::function<void(const juce::String&)> onInfoStatus;

private:
    static constexpr int kSidebarWidth = 344;
    static constexpr int kToolbarHeight = 28;
    static constexpr int kRulerHeight = 26;
    static constexpr int kCanvasLeftPad = 10;

    const Clip* findTargetClip(const Project& p, const Track** outTrack = nullptr) const;
    Clip* findTargetClipMutable(Project& p, Track** outTrack = nullptr) const;

    void refreshControlsFromClip();
    void updateModeSpecificControlVisibility(WarpMode effectiveMode);
    void pushRealtimeScalarParams();
    void mutateTargetClip(const std::function<void(Clip&, Track&, Project&)>& fn,
                          bool pushProjectUndo = true,
                          const juce::String& statusMsg = {});
    void mutateTargetClipWarpFast(const std::function<void(Clip&)>& fn,
                                  bool scheduleHqCache,
                                  bool pushProjectUndo = false,
                                  const juce::String& statusMsg = {});

    // Analysis, Auto-Warp & Quantize actions
    void runTransientReanalysis();
    void actionAutoWarp(double bpmMultiplier = 1.0);
    void actionQuantize();
    void actionWarpFromHere();
    void actionSet111Here();
    void actionHalveBpm();
    void actionDoubleBpm();
    void actionResetWarp();
    void actionUndoWarp();
    void actionRedoWarp();
    void actionClearManualTransients();
    void showWaveformContextMenu(const juce::MouseEvent& e,
                                 std::optional<size_t> markerHit,
                                 std::optional<size_t> transientHit);

    // Coordinate helpers inside waveformArea / rulerArea
    double xToBeat(int x) const noexcept;
    int beatToX(double beat) const noexcept;
    double getSelectedGridBeats() const noexcept;
    std::optional<size_t> hitTestRealMarker(int x, int y) const noexcept;
    std::optional<size_t> hitTestTransient(int x, int y) const noexcept;

    AudioEngine& audioEngine;
    Project cachedProject;
    EngineTelemetry lastTelemetry;
    ClipSelection target { 0, false, 0 };
    bool updatingUi = false;
    juce::String lastAutoModeLabel;

    // Viewport & interactive marker/transient state
    double pixelsPerBeat = 96.0;
    double scrollBeats = 0.0;
    int selectedMarkerIndex = -1;
    int selectedTransientIndex = -1;
    int hoveredMarkerIndex = -1;
    int hoveredTransientIndex = -1;

    enum class DragKind { None, ScrubRuler, MoveMarkerBeat, SlideMarkerSource };
    DragKind dragKind = DragKind::None;
    int dragMarkerIndex = -1;
    bool dragStartedFromTransient = false;
    double dragStartBeat = 0.0;
    int64_t dragStartSourceSample = 0;
    double dragSourceBpm = 120.0;
    double dragSourceSampleRate = 48000.0;
    int dragStartMouseX = 0;
    bool dragDidModify = false;

    // Left sidebar controls
    juce::TextButton warpToggleBtn { "WARP" };
    juce::ComboBox tempoModeBox;
    juce::ComboBox warpModeBox;
    juce::Slider pitchSemiSlider;
    juce::Slider pitchCentsSlider;

    // Mode-specific controls
    juce::ComboBox beatsPreserveBox;
    juce::ComboBox beatsLoopBox;
    juce::Slider beatsEnvSlider;
    juce::Slider tonesGrainSlider;
    juce::Slider textureGrainSlider;
    juce::Slider textureFluxSlider;
    juce::Slider proFormantsSlider;
    juce::Slider proEnvelopeSlider;
    juce::Label modeInfoLabel;

    // Auto-Warp & Analysis
    juce::TextButton autoWarpBtn { "Auto-Warp" };
    juce::TextButton halfTempoBtn { "x0.5" };
    juce::TextButton doubleTempoBtn { "x2" };
    juce::Slider sensitivitySlider;

    // Audio Quantize & Drum Group
    juce::ComboBox quantGridBox;
    juce::Slider quantStrengthSlider;
    juce::Slider quantSwingSlider;
    juce::TextButton quantizeBtn { "Quantize" };
    juce::ComboBox drumGroupBox;

    // Top waveform toolbar commands
    juce::TextButton cmdWarpFromHereBtn { "Warp From Here" };
    juce::TextButton cmdSet111Btn       { "Set 1.1.1" };
    juce::TextButton cmdHalveBpmBtn     { "/2 BPM" };
    juce::TextButton cmdDoubleBpmBtn    { "x2 BPM" };
    juce::TextButton cmdResetWarpBtn    { "Reset" };
    juce::TextButton pinNeighborsBtn    { "Pin" };
    juce::TextButton lockBoundsBtn      { "Lock" };
    juce::TextButton snapToggleBtn      { "Snap" };
    juce::TextButton undoWarpBtn        { "Undo" };
    juce::TextButton redoWarpBtn        { "Redo" };
    juce::TextButton zoomOutBtn         { "-" };
    juce::TextButton zoomInBtn          { "+" };
    juce::TextButton findAudioClipBtn   { "Open First Audio Clip" };

    // Layout rects
    juce::Rectangle<int> sidebarRect;
    juce::Rectangle<int> toolbarRect;
    juce::Rectangle<int> rulerRect;
    juce::Rectangle<int> waveformRect;
};

} // namespace sluga
