#pragma once

#include "engine/AudioEngine.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace sluga
{

struct ClipSelection
{
    int trackIndex = 0;
    bool isSession = false;
    int clipIndex = 0; // arrangement clip index OR session scene index
};

// Center Timeline: Fender Studio Pro 8 Overview + Markers + Chord Track + Ableton Arrangement Clips + Automation
class ArrangementView : public juce::Component,
                        public juce::FileDragAndDropTarget
{
public:
    explicit ArrangementView(AudioEngine& engine);

    void paint(juce::Graphics& g) override;
    void resized() override;

    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    // OS Audio file drag-and-drop onto timeline
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    void syncFromEngine(const Project& project, const EngineTelemetry& tel, int selectedTrackIdx);
    void setScrollBeats(double beats) { scrollBeats = std::max(0.0, beats); repaint(); }

    std::function<void(int)> onTrackSelected;
    std::function<void(ClipSelection)> onClipOpenedForEdit;
    std::function<void()> onProjectChanged;
    std::function<void(const juce::String&)> onInfoStatus;

private:
    static constexpr int kHeaderWidth = 196;
    static constexpr int kOverviewHeight = 18;
    static constexpr int kMarkerHeight = 20;
    static constexpr int kChordHeight = 22;
    static constexpr int kRulerHeight = 24;
    static constexpr int kTopFixedHeight = kOverviewHeight + kMarkerHeight + kChordHeight + kRulerHeight;
    static constexpr int kTrackHeight = 68;
    static constexpr int kAutoLaneHeight = 46;

    double xToBeat(int x) const;
    int beatToX(double beat) const;
    double snapBeat(double beat) const;
    int getTrackRowTop(int trackIndex) const;
    int getTrackTotalHeight(int trackIndex) const;
    int hitTestTrack(int y, bool* outInAutoLane = nullptr) const;
    int hitTestClip(int trackIndex, int x) const;
    double getOverviewTotalBeats() const;

    void showClipContextMenu(int trackIndex, int clipIndex, juce::Point<int> pos);
    void showAddTrackMenu(juce::Point<int> pos);

    AudioEngine& audioEngine;
    Project cachedProject;
    EngineTelemetry lastTelemetry;
    int selectedTrack = 0;

    double pixelsPerBeat = 42.0;
    double scrollBeats = 0.0;
    int scrollY = 0;
    double gridSnapBeats = 0.5;

    enum class DragMode { None, ScrubOverview, SeekPlayhead, MoveClip, ResizeClip, LoopStart, LoopEnd, DrawAutomation };
    DragMode dragMode = DragMode::None;
    int dragTrackIdx = -1;
    int dragClipIdx = -1;
    double dragStartBeatOffset = 0.0;

    juce::TextButton addTrackBtn { "+ Track" };
    juce::ComboBox snapBox;
};

} // namespace sluga
