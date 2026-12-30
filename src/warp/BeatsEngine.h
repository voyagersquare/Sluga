#pragma once

#include "warp/IStretchEngine.h"

#include <cstdint>
#include <vector>

namespace sluga
{

// Transient-slicing timestretch engine ("Beats" mode) optimized for drums and rhythmic loops.
//
// Algorithm:
// - Cuts audio at transient onsets (or musical grid subdivisions 1/4, 1/8, 1/16, 1/32).
// - Preserves each slice's transient attack 1:1 untouched (zero phase smearing, < 1 ms alignment).
// - Stretches only the tail when slowing down (timeRatio > 1.0) using the selected BeatsLoopMode:
//     * Off          : smooth equal-power fade-out after slice body, silence until next onset
//     * Forward      : click-free equal-power crossfaded forward loop of post-attack tail
//     * BackAndForth : click-free equal-power ping-pong reversal of post-attack tail
// - Applies musical transient Envelope (0..100) decay shaping while preserving initial attack punch.
// - Bit-identical bypass at unity timeRatio (1.0), 0 semitones pitch, and Envelope == 100.
// - Real-time safe: zero allocations, locks, or exceptions inside process() / flush() / reset() / seek().
class BeatsEngine final : public IStretchEngine
{
public:
    BeatsEngine();
    ~BeatsEngine() override = default;

    void prepare(double sampleRate,
                 int maxBlockSize,
                 int numChannels,
                 StretchQualityMode quality = StretchQualityMode::RealTime) override;

    void reset() noexcept override;
    void seek(int64_t sourceSample) noexcept override;

    void setTimeRatio(double timeRatio) noexcept override;
    void setPitchSemitones(double semitones) noexcept override;
    void setFormant(float preservePercent, float envelopeOrShift = 128.0f) noexcept override;

    int getLatency() const noexcept override;

    int process(const float* const* inputChannels,
                int numInputSamples,
                float* const* outputChannels,
                int numOutputSamples,
                int* inputSamplesConsumed = nullptr) noexcept override;

    int flush(float* const* outputChannels, int maxOutputSamples) noexcept override;

    int getRequiredInputSamples(int desiredOutputSamples) const noexcept override;
    bool isBypassActive() const noexcept override;

    WarpMode getMode() const noexcept override { return WarpMode::Beats; }
    const char* getEngineName() const noexcept override { return "Sluga Transient-Slice Beats"; }

    // Beats-specific configuration (call setTransientMarkers off the audio thread; scalar setters are RT-safe)
    void setBeatsParameters(BeatsPreserve preserve, BeatsLoopMode loopMode, float envelope0to100) noexcept;
    void setSourceTempoBpm(double bpm) noexcept;
    void setTransientMarkers(const std::vector<int64_t>& transientSamples);
    void clearTransientMarkers();

private:
    struct SliceVoice
    {
        bool active = false;
        double readPos = 0.0;
        double sliceStart = 0.0;
        double sliceEnd = 0.0;
        double tailLoopStart = 0.0;
        double tailLoopEnd = 0.0;
        int direction = 1;           // +1 forward, -1 backward
        int64_t samplesPlayed = 0;   // Output samples elapsed since slice onset
        bool inTailPhase = false;
        bool gatedOff = false;
        int gateFadeRemaining = 0;
        int gateFadeTotal = 1;
        int fadeInRemaining = 0;
        int fadeInTotal = 1;
    };

    static constexpr int kMaxOnlineTransients = 4096;

    void pushOneInputFrame(const float* const* inputChannels, int idx) noexcept;
    void runOnlineTransientDetector(float monoSample, int64_t samplePos) noexcept;
    int64_t findNextBoundaryAfter(int64_t pos, int64_t maxKnownSample) const noexcept;
    void triggerSliceAt(int64_t sliceStartSample, int64_t maxKnownSample, bool isFirstSlice) noexcept;
    void updateCurrentSliceEnd(int64_t maxKnownSample) noexcept;
    float readInterpolatedSample(int channel, double pos) const noexcept;
    float computeEnvelopeGain(const SliceVoice& voice) const noexcept;
    void renderOneOutputSample(float* const* outputChannels, int outIndex, int64_t maxKnownSample) noexcept;
    void advanceVirtualCursor() noexcept;
    void resetVirtualAnchor() noexcept;

    double sampleRate = 48000.0;
    int maxBlockSize = 512;
    int numChannels = 2;
    StretchQualityMode qualityMode = StretchQualityMode::RealTime;

    // Beats parameters
    BeatsPreserve preserveMode = BeatsPreserve::Transients;
    BeatsLoopMode loopMode = BeatsLoopMode::BackAndForth;
    float envelopePercent = 100.0f;
    double sourceTempoBpm = 120.0;

    // Pre-analyzed clip transient markers (optional, sorted ascending)
    std::vector<int64_t> externalTransients;
    bool useExternalTransients = false;

    // Fixed-size lock-free ring of online-detected transients (zero allocs in process())
    std::vector<int64_t> onlineTransients;
    int onlineTransientCount = 0;
    int onlineTransientWriteIdx = 0;

    // Online causal onset detector state (high-pass + fast/slow RMS ratio)
    float hpPrevIn = 0.0f;
    float hpPrevOut = 0.0f;
    float fastEnv = 0.0f;
    float slowEnv = 1e-5f;
    float fastAlpha = 0.1f;
    float slowAlpha = 0.005f;
    int64_t lastOnlineOnsetPos = -100000;
    int64_t minOnlineGapSamples = 1440; // ~30 ms

    // Preallocated per-channel power-of-two ring buffer
    std::vector<std::vector<float>> ringBuffers;
    int ringCapacity = 0;
    int ringMask = 0;
    int onlineLookaheadSamples = 576; // ~12 ms
    int sliceCrossfadeSamples = 144;  // ~3 ms
    int tailCrossfadeSamples = 384;   // ~8 ms

    // Virtual source timeline cursor (exact 1/timeRatio progression, zero drift)
    int64_t ringWritePos = 0;
    int64_t virtualIndex = 0;
    double virtualFrac = 0.0;
    int64_t anchorVirtualIndex = 0;
    double anchorVirtualFrac = 0.0;
    int64_t anchorOutSamples = 0;
    double anchorSpeed = 1.0;

    // Active slice playback & crossfade voice
    SliceVoice primaryVoice;
    SliceVoice fadeOutVoice;
    int xfadeRemaining = 0;
    int xfadeTotal = 1;
    bool xfadePreserveIncomingAttack = false;
    int64_t lastTriggeredSliceStart = -1;
    int64_t currentExpectedNextBoundary = -1;

    // Speed & pitch parameters
    double targetTimeRatio = 1.0;
    double targetSpeed = 1.0;
    double currentSpeed = 1.0;
    double smoothingCoeff = 1.0;
    double pitchSemitones = 0.0;
    double pitchReadRate = 1.0;

    // Offline flush state
    bool flushing = false;
    int64_t flushEndInputPos = 0;
    int64_t logicalSourceCursor = 0;
};

} // namespace sluga
