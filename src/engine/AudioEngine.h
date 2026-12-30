#pragma once

#include "dsp/Effects.h"
#include "dsp/Instruments.h"
#include "engine/PluginHost.h"
#include "mixer/MixerEngine.h"
#include "model/DawModel.h"
#include "warp/ClipWarpPlayer.h"
#include "warp/StretchCache.h"
#include "warp/TempoMap.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_dsp/juce_dsp.h>

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace sluga
{

struct MeterSnapshot
{
    float peakL = 0.0f;
    float peakR = 0.0f;
    float rmsL = 0.0f;
    float rmsR = 0.0f;
    float compGrDb = 0.0f;
    bool clipL = false;
    bool clipR = false;
};

struct EngineTelemetry
{
    bool playing = false;
    bool recording = false;
    double playheadBeat = 0.0;
    double sampleRate = 48000.0;
    int bufferSize = 512;
    int warpLatencySamples = 0;
    int mixerLatencySamples = 0;
    int hqCacheActiveCount = 0;
    int hqCachePendingJobs = 0;
    float cpuLoad = 0.0f;
    MeterSnapshot masterMeter;
    MeterSnapshot listenBusMeter;
    float limiterGrDb = 0.0f;
    float masterLufsMomentary = -70.0f;
    float masterLufsShortTerm = -70.0f;
    float masterLufsIntegrated = -70.0f;
    bool anySoloActive = false;
    std::vector<MeterSnapshot> trackMeters;
    juce::String activeDeviceName;
};

struct AppPreferences;

struct AudioDeviceStatusInfo
{
    bool asioCompiledIn = false;
    bool asioDriverAvailable = false;
    bool isAsioActive = false;
    bool hasHardwareControlPanel = false;
    juce::String currentDeviceType;
    juce::String currentDeviceName;
    juce::StringArray availableDeviceTypes;
    juce::StringArray availableAsioDevices;
    double sampleRate = 48000.0;
    int bufferSizeSamples = 512;
    int inputLatencySamples = 0;
    int outputLatencySamples = 0;
    double inputLatencyMs = 0.0;
    double outputLatencyMs = 0.0;
    double roundTripLatencyMs = 0.0;
};

class AudioEngine : public juce::AudioIODeviceCallback,
                    public juce::MidiInputCallback
{
public:
    static constexpr int kFftOrder = 9; // 512 points
    static constexpr int kFftSize = 1 << kFftOrder;

    explicit AudioEngine(bool enableStretchCache = true);
    ~AudioEngine() override;

    // Audio hardware & ASIO initialization (safe to skip in headless tests)
    juce::String initializeAudioDevice(const AppPreferences* savedPrefs = nullptr);
    juce::String applyAudioPreferences(const AppPreferences& prefs);
    AppPreferences captureAudioPreferences(const AppPreferences& basePrefs) const;
    AudioDeviceStatusInfo getAudioDeviceStatus() const;
    bool openAsioControlPanel(juce::String* errorMsg = nullptr);
    void playAudioTestTone();
    void shutdownAudioDevice();
    void prepareOffline(double sampleRate,
                        int blockSize,
                        StretchQualityMode quality = StretchQualityMode::RealTime);

    juce::AudioDeviceManager& getDeviceManager() { return deviceManager; }
    PluginHost& getPluginHost() { return pluginHost; }
    MixerEngine& getMixerEngine() noexcept { return mixerEngine; }
    const MixerEngine& getMixerEngine() const noexcept { return mixerEngine; }

    // Background HQ StretchCache management
    StretchCache& getStretchCache() noexcept { return stretchCache; }
    const StretchCache& getStretchCache() const noexcept { return stretchCache; }
    void setStretchCacheEnabled(bool enabled);
    void setStretchCacheDirectory(const juce::File& dir);
    void setStretchCacheMaxSizeMb(int maxMb);
    void clearStretchCache();
    bool isClipUsingHqCache(int trackIndex, bool isSession, int clipIndex) const;
    StretchQualityMode getCurrentWarpQuality() const noexcept { return currentWarpQuality; }

    // Thread-safe project access & mutations
    Project getProjectCopy() const;
    TempoMap getTempoMapCopy() const;
    MixerExecutionPlan getMixerPlanCopy() const;
    void setProject(const Project& newProject, bool pushUndo = true, bool resetDirty = false);
    void mutateProject(const std::function<void(Project&)>& mutator, bool pushUndo = true);
    void mutateMixerFast(const std::function<void(Project&)>& mutator,
                         bool routingOrSoloChanged,
                         bool pushUndo = false);
    // Fast RT-friendly WarpMap & transient mutation for interactive dragging (skips Mixer DAG rebuild & optional HQ cache)
    void mutateClipWarpFast(int trackIndex, bool isSession, int clipIndex,
                            const std::function<void(Clip&)>& mutator,
                            bool scheduleHqCache,
                            bool pushUndo = false);
    void clearUndoHistory();

    // Lock-free meter clip & LUFS reset
    void resetChannelClip(int trackIndex) noexcept;
    void resetMainClip() noexcept;
    void resetAllClips() noexcept;
    void resetLufsMeter() noexcept;

    // Fast lock-free RT warp parameter update during playback (no engine rebuild / no click)
    void updateClipWarpParametersRealtime(int trackIndex, bool isSession, int clipIndex,
                                          const WarpParameters& params, double sourceBpm);

    // Reported algorithmic stretch engine & mixer PDC latency
    int getReportedWarpLatencySamples() const noexcept { return reportedWarpLatencyAtomic.load(std::memory_order_relaxed); }
    int getReportedMixerLatencySamples() const noexcept { return reportedMixerLatencyAtomic.load(std::memory_order_relaxed); }

    bool isDirty() const { return projectRevisionAtomic.load(std::memory_order_relaxed) != savedRevisionAtomic.load(std::memory_order_relaxed); }
    void markProjectClean() { savedRevisionAtomic.store(projectRevisionAtomic.load(std::memory_order_relaxed), std::memory_order_relaxed); }
    void markProjectDirty() { projectRevisionAtomic.fetch_add(1, std::memory_order_relaxed); }
    uint64_t getProjectRevision() const { return projectRevisionAtomic.load(std::memory_order_relaxed); }

    void captureAllPluginStates(Project& targetProject);
    void restoreAllPluginStates(const Project& sourceProject);
    void applyProjectSampleRate(double requestedSampleRate);
    double getCurrentSampleRate() const { return currentSampleRate; }

    bool undo();
    bool redo();
    bool canUndo() const;
    bool canRedo() const;

    // Transport Controls
    void play();
    void stop();
    void togglePlay();
    void toggleRecord();
    void returnToZero();
    void setPlayheadBeat(double beat);
    void scrubToBeat(double beat); // Auditions a short smooth scrub window while stopped
    double getPlayheadBeat() const { return playheadBeatAtomic.load(std::memory_order_relaxed); }
    bool isPlaying() const { return playingAtomic.load(std::memory_order_relaxed); }
    bool isRecording() const { return recordingAtomic.load(std::memory_order_relaxed); }

    // Session Clip Launcher (Ableton Live 12 workflow)
    void launchSessionClip(int trackIndex, int sceneIndex);
    void stopSessionTrack(int trackIndex);
    void launchScene(int sceneIndex);
    void stopAllSessionClips();
    void printSceneToArrangement(int sceneIndex, double targetBeat);

    // Live MIDI / Auditioning (QWERTY keyboard, Piano Roll click, Chord Assistant audition)
    void setSelectedTrackIndex(int idx);
    int getSelectedTrackIndex() const { return selectedTrackIndexAtomic.load(std::memory_order_relaxed); }
    void sendLiveNoteOn(int trackIndex, int midiNote, float velocity);
    void sendLiveNoteOff(int trackIndex, int midiNote);
    void auditionChord(int trackIndex, const std::vector<int>& midiNotes, float velocity = 0.8f);

    // Audio file I/O
    bool loadAudioFile(const juce::File& file, AudioBufferData& outData, juce::String* errorMsg = nullptr);
    bool importAudioFileToTrack(const juce::File& file, int trackIndex, double startBeat, juce::String* errorMsg = nullptr);
    bool exportMasterWav(const juce::File& destFile, double startBeat, double endBeat,
                         double exportSampleRate = 48000.0, juce::String* errorMsg = nullptr);

    // Offline / deterministic rendering (used by WAV export and C++ unit tests)
    void renderBlock(const float* const* inputChannelData, int numInputChannels,
                     float* const* outputChannelData, int numOutputChannels,
                     int numSamples, bool offlineMode = false);
    void renderBlockWithListen(const float* const* inputChannelData, int numInputChannels,
                               float* const* outputChannelData, int numOutputChannels,
                               juce::AudioBuffer<float>* listenOut,
                               int numSamples, bool offlineMode = false);

    // Lock-free real-time UI Telemetry & FFT Spectrum (60 fps safe without projectLock)
    EngineTelemetry getTelemetry() const;
    void copySpectrumMagnitudes(std::array<float, kFftSize / 2>& outMagnitudes) const;

    // AudioIODeviceCallback
    void audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                          int numInputChannels,
                                          float* const* outputChannelData,
                                          int numOutputChannels,
                                          int numSamples,
                                          const juce::AudioIODeviceCallbackContext& context) override;
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;

    // MidiInputCallback
    void handleIncomingMidiMessage(juce::MidiInput* source, const juce::MidiMessage& message) override;

private:
    static constexpr int kMaxArrangementWarpPlayers = 16;

    struct TrackRuntime
    {
        SlugaPolySynth polySynth;
        ImpactDrumRack drumRack;

        // Preallocated real-time lock-free audio clip warp players (zero audio-thread allocations)
        std::array<ClipWarpPlayer, kMaxArrangementWarpPlayers> arrangementWarpPlayers;
        std::array<uint64_t, kMaxArrangementWarpPlayers> arrangementPlayerHashes {};
        std::array<juce::String, kMaxArrangementWarpPlayers> arrangementPlayerIds;
        int activeArrangementPlayerCount = 0;

        ClipWarpPlayer sessionWarpPlayer;
        uint64_t sessionPlayerHash = 0;
        juce::String sessionPlayerClipId;

        double sessionPlayBeat = 0.0;
        std::array<bool, 128> activeNotes {};

        void prepare(double sr, int blockSize, StretchQualityMode quality = StretchQualityMode::RealTime);
        void resetAllNotes();
        void resetWarpPlayers() noexcept;
    };

    struct LiveMidiEvent
    {
        int trackIndex = 0;
        int pitch = 60;
        float velocity = 0.8f;
        bool isNoteOn = true;
    };

    struct SourceRenderContext
    {
        AudioEngine* engine = nullptr;
        const float* const* inputChannelData = nullptr;
        int numInputChannels = 0;
        bool playing = false;
        bool offlineMode = false;
        bool wrappedLoop = false;
        double curBeat = 0.0;
        double blockBeats = 0.0;
        int scrubRem = 0;
        int scrubAge = 0;
        int scrubTotal = 2160;
        double scrubBeat = 0.0;
        std::atomic<int> maxReportedWarpLatency { 0 };
        std::atomic<int> activeHqCacheCount { 0 };
    };

    struct MetronomeRenderContext
    {
        AudioEngine* engine = nullptr;
        double curBeat = 0.0;
        double blockBeats = 0.0;
    };

    static void renderTrackSourceCallback(void* ctx, int trackIndex,
                                          juce::AudioBuffer<float>& workBuf, int numSamples) noexcept;
    static void renderMetronomeCallback(void* ctx, juce::AudioBuffer<float>& mainBuf, int numSamples) noexcept;

    void ensureRuntimeCount(size_t count);
    void rebuildTempoMapFromProject();
    void rebuildMixerPlanLocked();
    ClipWarpConfig makeClipWarpConfig(const Clip& clip,
                                      const Track& track,
                                      StretchQualityMode quality,
                                      uint64_t& outCombinedHash) const;
    void scheduleStretchCacheForSlot(size_t trackIndex,
                                     bool isSession,
                                     int slotIndex,
                                     const juce::String& clipId,
                                     const ClipWarpConfig& cfg);
    void syncWarpPlayersFromProject(StretchQualityMode quality = StretchQualityMode::RealTime);
    void drainLiveMidiQueue();
    void renderMetronome(juce::AudioBuffer<float>& masterBuf, double blockStartBeat, double blockEndBeat,
                         const Project& p, int numSamples);
    void finishRecordingCommit();
    void pushSpectrumSamples(const float* left, const float* right, int numSamples);

    juce::AudioDeviceManager deviceManager;
    juce::AudioFormatManager formatManager;
    PluginHost pluginHost;

    mutable juce::CriticalSection projectLock;
    Project project;
    TempoMap activeTempoMap;
    ProjectHistory history;

    std::vector<std::unique_ptr<TrackRuntime>> runtimes;
    MixerEngine mixerEngine;
    std::shared_ptr<std::atomic<bool>> stretchCacheAlive { std::make_shared<std::atomic<bool>>(true) };
    StretchCache stretchCache;

    // Live MIDI FIFO protected by tiny spinlock
    juce::SpinLock midiQueueLock;
    std::vector<LiveMidiEvent> pendingMidiEvents;

    // Metronome synth state (preallocated DeviceState for zero RT allocations)
    double metroPhase = 0.0;
    float metroEnv = 0.0f;
    float metroFreq = 1000.0f;
    int lastMetroStep = -1;
    ImpactDrumRack metroDrumRack;
    DeviceState metroDrumDeviceState;

    // Live Audio Recording buffer (up to 5 minutes at 48kHz stereo, grown on demand on start)
    bool recordingActiveInternal = false;
    int recordTrackIndex = -1;
    double recordStartBeat = 0.0;
    std::vector<float> recLeft;
    std::vector<float> recRight;

    // Transport, scrub & dirty state atomics
    std::atomic<bool> playingAtomic { false };
    std::atomic<bool> recordingAtomic { false };
    std::atomic<double> playheadBeatAtomic { 0.0 };
    std::atomic<bool> transportAnchorResetAtomic { true };
    std::atomic<double> scrubBeatAtomic { 0.0 };
    std::atomic<int> scrubRemainingSamplesAtomic { 0 };
    std::atomic<int> scrubTotalSamplesAtomic { 2160 };
    std::atomic<int> reportedWarpLatencyAtomic { 0 };
    std::atomic<int> reportedMixerLatencyAtomic { 0 };
    std::atomic<int> hqCacheActiveCountAtomic { 0 };
    std::atomic<bool> anySoloActiveAtomic { false };
    std::atomic<int> selectedTrackIndexAtomic { 0 };
    std::atomic<uint64_t> projectRevisionAtomic { 0 };
    std::atomic<uint64_t> savedRevisionAtomic { 0 };
    std::atomic<float> cpuLoadAtomic { 0.0f };

    // Audio-thread drift-free sample-counted transport anchor
    bool transportAnchorValid = false;
    double transportAnchorSec = 0.0;
    int64_t transportElapsedSamples = 0;

    double currentSampleRate = 48000.0;
    int currentBlockSize = 512;
    StretchQualityMode currentWarpQuality = StretchQualityMode::RealTime;
    bool wasPlayingPrevBlock = false;
    bool audioDeviceStarted = false;

    // FFT Spectrum ring buffer
    juce::dsp::FFT forwardFft { kFftOrder };
    juce::dsp::WindowingFunction<float> fftWindow { kFftSize, juce::dsp::WindowingFunction<float>::hann };
    std::array<float, kFftSize> fftFifo {};
    int fftFifoIndex = 0;
    mutable juce::SpinLock fftLock;
    std::array<float, kFftSize / 2> spectrumBins {};
};

} // namespace sluga
