#pragma once

#include "engine/AudioEngine.h"
#include "ui/ArrangementView.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace sluga
{

// Ableton Live 12 Scale-Aware Piano Roll + MIDI Generators & Transforms + Velocity Lane
class PianoRollView : public juce::Component
{
public:
    explicit PianoRollView(AudioEngine& engine);

    void paint(juce::Graphics& g) override;
    void resized() override;

    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    void setTargetClip(ClipSelection sel);
    void syncFromEngine(const Project& project, const EngineTelemetry& tel);

    std::function<void()> onProjectChanged;
    std::function<void(const juce::String&)> onInfoStatus;

private:
    static constexpr int kToolbarHeight = 32;
    static constexpr int kKeyboardWidth = 54;
    static constexpr int kVelocityHeight = 46;
    static constexpr int kMinNote = 24; // C1
    static constexpr int kMaxNote = 88; // E6

    Clip* getEditableClip(Project& p) const;
    const Clip* getReadOnlyClip(const Project& p) const;

    int beatToX(double beat) const;
    double xToBeat(int x) const;
    int pitchToY(int pitch) const;
    int yToPitch(int y) const;
    double snapBeat(double beat) const;

    void applyTransform(const std::function<void(std::vector<MidiNote>&, const Clip&, const Project&)>& fn,
                        const juce::String& statusMsg);

    AudioEngine& audioEngine;
    Project cachedProject;
    EngineTelemetry lastTelemetry;
    ClipSelection selection { 0, false, 0 };

    double pixelsPerBeat = 84.0;
    int rowHeight = 14;
    int topVisiblePitch = 72; // C5 near top
    double gridSnap = 0.25;
    bool scaleHighlight = true;
    bool scaleLock = true;
    uint32_t seedCounter = 101;

    juce::ComboBox gridBox;
    juce::TextButton scaleLockBtn { "Scale Lock" };
    juce::TextButton quantizeBtn { "Quantize" };
    juce::TextButton humanizeBtn { "Humanize" };
    juce::TextButton arpBtn { "Arp" };
    juce::TextButton strumBtn { "Strum" };
    juce::TextButton invertBtn { "Invert" };
    juce::TextButton euclidBtn { "Euclidean" };
    juce::TextButton seedBtn { "Melody Seed" };
    juce::TextButton clearBtn { "Clear" };

    enum class DragOp { None, MoveNote, ResizeNote, Velocity };
    DragOp dragOp = DragOp::None;
    int dragNoteIdx = -1;
    double dragBeatOffset = 0.0;
    int lastAuditionedPitch = -1;
};

} // namespace sluga
