#pragma once

#include "model/MusicTheory.h"
#include "warp/WarpMap.h"
#include "warp/WarpTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace sluga
{

constexpr int kNumSessionScenes = 8;
constexpr int kNumDrumRows = 8;
constexpr int kNumStepSeqSteps = 16;

enum class ClipType
{
    Midi = 0,
    Audio
};

struct AudioBufferData
{
    std::shared_ptr<juce::AudioBuffer<float>> buffer;
    double sampleRate = 48000.0;
    juce::String sourceFilePath;
    std::vector<float> waveformPeaks; // 256 normalized peak samples for UI drawing

    void rebuildPeaks(int numBins = 256);
    bool isValid() const { return buffer != nullptr && buffer->getNumSamples() > 0; }
};

struct Clip
{
    juce::String id;
    juce::String name = "Clip";
    ClipType type = ClipType::Midi;
    double startBeat = 0.0;
    double lengthBeats = 4.0;
    double loopLengthBeats = 4.0;
    bool looping = true;
    bool muted = false;
    juce::Colour colour { 0xff38bdf8 };
    float gainDb = 0.0f;
    double fadeInBeats = 0.0;
    double fadeOutBeats = 0.0;
    std::vector<MidiNote> notes;
    AudioBufferData audio;

    // Warp & Timestretch state (Audio clips)
    bool warpEnabled = true;
    double startTimeSeconds = 0.0; // Anchor absolute time for TrackTempoMode::DontFollow
    double sourceBpm = 120.0;
    WarpParameters warpParams;
    WarpMap warpMap;
    AnalysisSummary analysisSummary;

    void initializeWarpFromAudio(double fallbackBpm = 120.0, bool runAutoAnalysis = true);
    uint64_t computeWarpConfigHash(double outputSampleRate, TrackTempoMode trackMode) const noexcept;
};

struct AutomationPoint
{
    double beat = 0.0;
    float value = 0.75f; // normalized 0..1
};

struct AutomationLane
{
    juce::String parameterName = "Volume";
    bool enabled = false;
    std::vector<AutomationPoint> points;

    float evaluateAt(double beat, float fallback) const;
    void setPoint(double beat, float value);
};

enum class DeviceType
{
    PolySynth = 0,
    DrumRack,
    FenderAmp,
    ParametricEQ,
    StudioCompressor,
    StudioVerb,
    StereoDelay,
    Vst3Plugin
};

constexpr int kProjectFormatVersion = 3;

struct DeviceState
{
    juce::String id;
    juce::String name;
    DeviceType type = DeviceType::ParametricEQ;
    bool bypassed = false;
    int presetIndex = 0;
    juce::String pluginIdentifier; // VST3 identifier string when type == Vst3Plugin
    juce::String vst3StateBase64;  // Persisted VST3 binary preset/state chunk
    std::map<juce::String, float> params;

    float getParam(const juce::String& key, float defaultVal) const;
    void setParam(const juce::String& key, float val);

    static DeviceState makeDefault(DeviceType type);
};

enum class TrackType
{
    Midi = 0,
    Audio,
    Drum,
    Guitar
};

struct StepPattern
{
    std::array<std::array<float, kNumStepSeqSteps>, kNumDrumRows> steps {};
    float swing = 0.0f;
    int kitIndex = 0;

    static const std::array<juce::String, kNumDrumRows>& getRowNames();
    static const std::array<int, kNumDrumRows>& getRowMidiPitches();
    std::vector<MidiNote> toMidiNotes(double clipLengthBeats = 4.0) const;
};

struct Track
{
    juce::String id;
    juce::String name = "Track";
    TrackType type = TrackType::Midi;
    juce::Colour colour { 0xff38bdf8 };

    juce::String inputBus = "In 1-2";
    juce::String outputBus = "Master";

    float volumeDb = 0.0f;   // -60..+6 dB
    float trimDb = 0.0f;     // Fender Studio Pro 8.2 Trim Automation offset (-18..+18 dB)
    float pan = 0.0f;        // -1..+1
    float sendADb = -24.0f;  // Send A -> Studio Verb
    float sendBDb = -60.0f;  // Send B -> Stereo Delay

    bool muted = false;
    bool soloed = false;
    bool armed = false;
    bool monitorInput = false;
    bool showAutomation = false;

    // Warp track behavior on tempo changes & multi-track phase-locked drum grouping
    TrackTempoMode tempoMode = TrackTempoMode::Timestretch;
    int warpGroupId = 0; // 0 = ungrouped; > 0 = shared phase-locked drum group ID

    std::vector<DeviceState> devices;
    std::vector<Clip> arrangementClips;
    std::array<std::optional<Clip>, kNumSessionScenes> sessionClips;

    int activeSessionSlot = -1;
    int queuedSessionSlot = -1;

    AutomationLane volumeAutomation;
    StepPattern stepPattern;

    static Track makeNew(TrackType type, int index);
};

struct Marker
{
    double beat = 0.0;
    juce::String name = "Section";
    juce::Colour colour { 0xfff59e0b };
};

struct TempoEvent
{
    double beat = 0.0;
    double bpm = 120.0;
    bool linearRampToNext = false;
};

struct ChordEvent
{
    double startBeat = 0.0;
    double lengthBeats = 4.0;
    juce::String symbol = "Cm";
    std::vector<int> midiNotes;
};

enum class MetronomeMode
{
    Click = 0,
    DrumGroove // Fender Studio Pro 8 signature Drum Metronome
};

enum class LaunchQuantize
{
    Immediate = 0,
    OneBeat,
    OneBar
};

struct Project
{
    int formatVersion = kProjectFormatVersion;
    juce::String title = "Sluga Studio Session";
    juce::String author;
    juce::String notes;
    juce::String projectDirectory;

    double sampleRate = 48000.0; // 44100, 48000, 88200, 96000, 192000
    int bitDepth = 24;           // 16, 24, 32 (32-bit float)

    double bpm = 120.0;
    int timeSigNumerator = 4;
    int timeSigDenominator = 4;
    int keyRoot = 0; // C
    ScaleType keyScale = ScaleType::NaturalMinor;

    bool loopEnabled = true;
    double loopStartBeat = 0.0;
    double loopEndBeat = 16.0;

    bool metronomeEnabled = false;
    MetronomeMode metronomeMode = MetronomeMode::DrumGroove;
    float metronomeGain = 0.55f;

    LaunchQuantize launchQuantize = LaunchQuantize::OneBar;

    float masterVolumeDb = -1.0f;
    bool masterLimiterEnabled = true;
    bool dimSoloEnabled = true; // Fender Studio Pro 8.2 Dim Solo (-12dB context instead of full mute)
    float returnAVerbDb = -5.0f;
    float returnBDelayDb = -8.0f;

    std::array<juce::String, kNumSessionScenes> sceneNames {
        "1 Intro", "2 Groove", "3 Chorus", "4 Breakdown",
        "5 Bridge", "6 Drop", "7 Outro", "8 Jam"
    };

    std::vector<TempoEvent> tempoMap;
    std::vector<Marker> markers;
    std::vector<ChordEvent> chordTrack;
    std::vector<Track> tracks;

    static Project createDefaultDemoProject();
    static Project createEmptyProject();
    static Project createBuiltInTemplate(const juce::String& templateKey);
    static juce::StringArray getBuiltInTemplateNames();
};

juce::String makeUniqueId(const juce::String& prefix);

class ProjectHistory
{
public:
    void clear();
    void pushSnapshot(const juce::String& jsonState);
    bool canUndo() const;
    bool canRedo() const;
    juce::String undo(const juce::String& currentJson);
    juce::String redo(const juce::String& currentJson);

private:
    std::vector<juce::String> undoStack;
    std::vector<juce::String> redoStack;
    static constexpr size_t kMaxHistory = 64;
};

} // namespace sluga
