#pragma once

#include "warp/IStretchEngine.h"

#include <cstdint>
#include <vector>

namespace sluga
{

// Multi-voice stereo-coherent granular synthesis timestretch & pitch-shift engine ("Texture" mode)
// designed for pads, ambient drones, soundscapes, and noise textures.
//
// Algorithm:
// - Fixed-size 16-voice overlapping Hann-windowed granular cloud (4x nominal density, zero allocs).
// - User-controllable Grain Size (15..260 ms) and Fluctuation (0..100 %):
//     * Fluctuation modulates grain source-position scatter, spawn timing jitter, and grain length
//       variation via a deterministic per-stream SplitMix64 PRNG to break up granular comb-ringing
//       on ambient pads while keeping seek/loop passes 100 % reproducible.
// - Smooth amplitude-to-constant-power window normalization keeps RMS steady across jittered clouds.
// - Native per-grain decoupled pitch shifting (-24..+24 st) with Catmull-Rom cubic interpolation
//   for downward/unity pitch and dynamic Kaiser-windowed sinc anti-aliasing for upward pitch shifts.
// - Linked stereo grains guarantee bit-identical L/R output on identical mono signals and full
//   stereo separation on wide stereo sources.
// - Bit-exact bypass when timeRatio == 1.0 and pitchSemitones == 0.0.
// - Real-time safe: zero allocations, locks, disk I/O, or exceptions in process()/flush()/reset()/seek().
class TextureEngine final : public IStretchEngine
{
public:
    TextureEngine();
    ~TextureEngine() override = default;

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

    WarpMode getMode() const noexcept override { return WarpMode::Texture; }
    const char* getEngineName() const noexcept override { return "Sluga Granular Texture"; }

    // Texture-specific parameters (RT-safe)
    void setTextureParameters(float grainSizeMs, float fluctuationPercent) noexcept;
    float getGrainSizeMs() const noexcept { return grainSizeMs; }
    float getFluctuationPercent() const noexcept { return fluctuationPercent; }

private:
    struct GrainVoice
    {
        bool active = false;
        double readPos = 0.0;
        double pitchRate = 1.0;
        int age = 0;
        int length = 1;
    };

    static constexpr int kMaxVoices = 16;
    static constexpr int kHannTableSize = 4096;
    static constexpr int kSincOversample = 512;
    static constexpr int kKaiserTableSize = 2048;

    void buildTables();
    float lookupHann(double normalizedPhase) const noexcept;
    float lookupSinc(double x) const noexcept;
    float lookupKaiser(double normalizedAbsPos) const noexcept;
    double nextRandomBipolar() noexcept;

    void pushOneInputFrame(const float* const* inputChannels, int idx) noexcept;
    void readRingSample(double pos, double pitchRate, float& outL, float& outR) const noexcept;
    double findPhaseAlignedStartPos(double nominalStartPos, int grainLen, bool allowEndPad) const noexcept;
    int computeLookaheadSamples() const noexcept;
    int computeNominalGrainSamples() const noexcept;
    void spawnGrain(int initialAge, bool allowJitter, bool allowEndPad) noexcept;
    void renderOneOutputSample(float* const* outputChannels, int outIdx, bool allowEndPad) noexcept;
    void advanceVirtualCursor() noexcept;
    void resetVirtualAnchor() noexcept;

    double sampleRate = 48000.0;
    int maxBlockSize = 512;
    int numChannels = 2;
    StretchQualityMode qualityMode = StretchQualityMode::RealTime;

    // Parameters
    double targetTimeRatio = 1.0;
    double targetSpeed = 1.0;
    double currentSpeed = 1.0;
    double smoothingCoeff = 1.0;
    double pitchSemitones = 0.0;
    double pitchReadRate = 1.0;
    float grainSizeMs = 60.0f;       // 15..260 ms
    float fluctuationPercent = 25.0f; // 0..100 %

    // Precomputed lookup tables
    std::vector<float> hannTable;
    std::vector<float> sincTable;
    std::vector<float> kaiserTable;
    int baseAaHalfTaps = 8;
    int maxAaHalfTaps = 36;
    double maxSincX = 10.0;
    double kaiserBeta = 8.5;

    // Preallocated per-channel power-of-two ring buffer
    std::vector<std::vector<float>> ringBuffers;
    std::vector<float> ringMonoBuffer;
    int ringCapacity = 0;
    int ringMask = 0;
    int64_t ringWritePos = 0;

    // Granular voice pool & deterministic scheduler
    GrainVoice voices[kMaxVoices];
    int samplesUntilNextSpawn = 0;
    bool firstOutputPending = true;
    uint64_t rngState = 0x9E3779B97F4A7C15ULL;

    // Drift-free anchored virtual source timeline cursor
    double virtualSourcePos = 0.0;
    double anchorSourcePos = 0.0;
    int64_t anchorOutSamples = 0;
    double anchorSpeed = 1.0;

    // Streaming & exact-length offline flush state
    bool usedGranularEngine = false;
    bool flushing = false;
    int64_t flushEndInputPos = 0;
    double expectedOutExact = 0.0;
    int64_t totalOutEmitted = 0;
    int64_t targetFinalOutFrames = 0;
    int64_t logicalSourceCursor = 0;
};

} // namespace sluga
