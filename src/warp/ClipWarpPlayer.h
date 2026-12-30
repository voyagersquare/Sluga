#pragma once

#include "warp/IStretchEngine.h"
#include "warp/TempoMap.h"
#include "warp/WarpMap.h"
#include "warp/WarpTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace sluga
{

struct ClipWarpConfig
{
    std::shared_ptr<const juce::AudioBuffer<float>> sourceBuffer;
    double sourceSampleRate = 48000.0;
    WarpMap warpMap;
    WarpParameters params;
    TrackTempoMode tempoMode = TrackTempoMode::Timestretch;
    bool warpEnabled = true;
    bool muted = false;

    double startBeat = 0.0;
    double lengthBeats = 4.0;
    double loopLengthBeats = 4.0;
    bool looping = false;
    double startTimeSeconds = 0.0; // Anchor time for TrackTempoMode::DontFollow
    double sourceBpm = 120.0;

    float gainDb = 0.0f;
    double fadeInBeats = 0.0;
    double fadeOutBeats = 0.0;
    std::vector<int64_t> transientSamples;
    uint64_t configHash = 0;
};

// Real-time lock-free audio clip playback engine powering Sluga's Warp & Timestretch pipeline.
//
// Guarantees on the audio thread (renderBlock / renderScrub / resetPlaybackState / getLatencySamples):
// - Zero heap allocations, zero mutex locks, zero disk I/O, zero exceptions.
// - Lock-free triple-buffered snapshot swap for clip edits, WarpMap changes, and mode switches.
// - Lock-free scalar parameter mailbox for live Pitch / Formant / Grain Size / Fluctuation tweaks.
// - Supports all 3 TrackTempoMode behaviors: DontFollow, Follow, Timestretch (with TempoMap automation).
// - Handles transport loop, clip internal loop, playhead jump seek (micro-crossfade), and scrub audition.
// - Reports active IStretchEngine latency for PDC and pre-rolls clip starts for < 1 ms grid alignment.
// - Includes lock-free RT -> HQ StretchCache crossfade hook (10 ms equal-power blend) for Phase 7.
class ClipWarpPlayer
{
public:
    ClipWarpPlayer();
    ~ClipWarpPlayer() = default;

    // Allocates all internal scratch buffers & engines off the audio thread.
    void prepare(double outputSampleRate,
                 int maxBlockSize,
                 StretchQualityMode quality = StretchQualityMode::RealTime);

    // Off-RT thread: prepares a new immutable clip config & engine in an idle triple-buffer slot
    // and publishes it atomically to the audio thread (wait-free consumer).
    void publishConfig(const ClipWarpConfig& config);

    // Off-RT thread: fast lock-free scalar parameter update (Pitch, Formant, Grain Size, Fluctuation, Beats).
    // Passing a new non-zero updatedConfigHash invalidates any stale HQ cache slot smoothly back to RT.
    void updateParametersLockFree(const WarpParameters& params,
                                  double sourceBpm = 120.0,
                                  uint64_t updatedConfigHash = 0) noexcept;

    // Off-RT thread (Phase 7 StretchCache hook): publishes a pre-rendered HQ stretched buffer
    // matching expectedConfigHash; the audio thread crossfades smoothly from RT -> HQ over ~10 ms.
    void publishHqCacheBuffer(std::shared_ptr<const juce::AudioBuffer<float>> hqBuffer,
                              double hqSampleRate,
                              uint64_t matchingConfigHash);
    void clearHqCacheBuffer();

    // Audio thread (RT-safe): resets streaming continuity (e.g. on transport stop).
    void resetPlaybackState() noexcept;

    // Audio thread (RT-safe): renders warped/followed/unwarped clip audio ADDITIVELY into dstL/dstR.
    // Returns true if this clip produced non-silent audio during the block.
    bool renderBlock(float* dstL,
                     float* dstR,
                     int numSamples,
                     double blockStartBeat,
                     const TempoMap& tempoMap,
                     bool transportWrappedLoop = false) noexcept;

    // Audio thread (RT-safe): renders a smooth Hann-windowed scrub snippet at scrubBeat when stopped.
    bool renderScrubBlock(float* dstL,
                          float* dstR,
                          int numSamples,
                          double scrubBeat,
                          int scrubAgeSamples,
                          int scrubDurationSamples) noexcept;

    // Audio thread (RT-safe): reports the active IStretchEngine's algorithmic latency in samples.
    int getReportedEngineLatencySamples() const noexcept;

    // True when currently playing back from an HQ cache buffer (or crossfading to it).
    bool isUsingHqCache() const noexcept { return usingHqCacheAtomic.load(std::memory_order_relaxed); }

    uint64_t getActiveConfigHash() const noexcept;

private:
    static constexpr int kNumSlots = 3;
    static constexpr int kScratchSamples = 4096;
    static constexpr int kMicroFadeSamples = 96; // ~2 ms click-free seek/loop transition

    struct SnapshotSlot
    {
        ClipWarpConfig config;
        std::unique_ptr<IStretchEngine> engine;
        WarpMode engineMode = WarpMode::Complex;
        StretchQualityMode engineQuality = StretchQualityMode::RealTime;
        double engineSampleRate = 48000.0;
        bool valid = false;
    };

    struct ParamMailboxSlot
    {
        WarpParameters params;
        double sourceBpm = 120.0;
        uint64_t configHash = 0;
    };

    struct HqCacheSlot
    {
        std::shared_ptr<const juce::AudioBuffer<float>> buffer;
        double sampleRate = 48000.0;
        uint64_t configHash = 0;
        bool valid = false;
    };

    void consumePendingUpdates() noexcept;
    void readSourceInterpolated(const juce::AudioBuffer<float>& src,
                                double pos,
                                float& outL,
                                float& outR) const noexcept;
    void primeStretchEngineAt(SnapshotSlot& slot, int64_t targetSourceSample, double initialRatio) noexcept;
    bool renderUnstretchedTimeline(const ClipWarpConfig& cfg,
                                   float* dstL,
                                   float* dstR,
                                   int numSamples,
                                   double blockStartBeat,
                                   const TempoMap& tempoMap,
                                   bool dontFollowMode) noexcept;
    bool renderTimestretched(SnapshotSlot& slot,
                             float* dstL,
                             float* dstR,
                             int numSamples,
                             double blockStartBeat,
                             const TempoMap& tempoMap,
                             bool transportWrappedLoop,
                             int splitDepth = 0) noexcept;
    float computeClipFadeGain(const ClipWarpConfig& cfg, double effLocalBeat) const noexcept;
    static float dbToLinearGain(float db) noexcept;

    double outputSampleRate = 48000.0;
    int maxBlockSize = 512;
    StretchQualityMode qualityMode = StretchQualityMode::RealTime;

    // Triple-buffered lock-free config + engine slots
    std::array<SnapshotSlot, kNumSlots> slots;
    std::atomic<int> activeSlotIndex { 0 };
    std::atomic<int> pendingSlotIndex { -1 };

    // Triple-buffered lock-free scalar parameter mailbox
    std::array<ParamMailboxSlot, kNumSlots> paramSlots;
    std::atomic<int> activeParamIndex { 0 };
    std::atomic<int> pendingParamIndex { -1 };

    // Triple-buffered lock-free HQ cache hook (Phase 7 StretchCache)
    std::array<HqCacheSlot, kNumSlots> cacheSlots;
    std::atomic<int> activeCacheIndex { 0 };
    std::atomic<int> pendingCacheIndex { -1 };
    std::atomic<bool> usingHqCacheAtomic { false };

    // Preallocated scratch buffers (zero heap allocations in renderBlock)
    std::vector<float> engineOutL;
    std::vector<float> engineOutR;
    std::vector<float> cacheOutL;
    std::vector<float> cacheOutR;
    std::vector<float> primeDiscardL;
    std::vector<float> primeDiscardR;

    // Audio-thread-only streaming state
    bool streamingActive = false;
    double lastRenderedBeat = -1.0;
    int64_t sourceFeedCursor = 0;
    double smoothedTimeRatio = 1.0;
    float lastOutL = 0.0f;
    float lastOutR = 0.0f;
    bool microFadeArmed = false;
    float microStepL = 0.0f;
    float microStepR = 0.0f;
    int microFadeRemaining = 0;
    int cacheCrossfadeRemaining = 0;
    int cacheCrossfadeTotal = 480; // ~10 ms at 48 kHz
    bool wasUsingHqCache = false;
    std::atomic<int> reportedLatencyAtomic { 0 };
};

} // namespace sluga
