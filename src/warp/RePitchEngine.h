#pragma once

#include "warp/IStretchEngine.h"

#include <cstdint>
#include <vector>

namespace sluga
{

// High-quality tape/varispeed resampling engine ("Re-Pitch" mode) using a Kaiser-windowed
// sinc interpolation filter with continuous dynamic anti-aliasing cutoff scaling.
//
// Characteristics:
// - Pitch strictly follows playback speed (speed = 1.0 / timeRatio).
// - Zero allocations, locks, or exceptions inside process() / flush() / reset() / seek().
// - Bit-exact bypass when timeRatio == 1.0 (zero modification of input samples).
// - Drift-free anchored double/int64 read cursor (verified over 10+ minutes at 192 kHz).
// - Mono-to-stereo identical: identical fractional phase & filter weights across all channels.
// - RealTime mode: 32-tap base Kaiser(beta=9.5) sinc (expands up to 144 taps at 0.25x for >90 dB AA).
// - HighQualityOffline mode: 64-tap base Kaiser(beta=11.0) sinc (expands up to 288 taps at 0.25x for >105 dB AA).
class RePitchEngine final : public IStretchEngine
{
public:
    RePitchEngine();
    ~RePitchEngine() override = default;

    void prepare(double sampleRate,
                 int maxBlockSize,
                 int numChannels,
                 StretchQualityMode quality = StretchQualityMode::RealTime) override;

    void reset() noexcept override;
    void seek(int64_t sourceSample) noexcept override;

    void setTimeRatio(double timeRatio) noexcept override;
    // In Re-Pitch mode, pitch is physically coupled to speed (1.0 / timeRatio), so independent
    // pitchSemitones is recorded for inspection only and does not decouple pitch from speed.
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

    WarpMode getMode() const noexcept override { return WarpMode::RePitch; }
    const char* getEngineName() const noexcept override { return "Sluga Windowed-Sinc Re-Pitch"; }

private:
    static constexpr int kSincOversample = 1024;
    static constexpr int kKaiserTableSize = 4096;
    static constexpr int kPolyphasePhases = 512;

    void buildFilterTables();
    float lookupSinc(double x) const noexcept;
    float lookupKaiser(double normalizedAbsPos) const noexcept;
    void synthesizeSamplePolyphase(float* const* outputChannels, int outIndex) noexcept;
    void synthesizeSampleDynamicAA(float* const* outputChannels, int outIndex, double cutoff, int halfWidth) noexcept;
    void advanceCursorOneOutputSample() noexcept;
    void resetAnchor() noexcept;

    double sampleRate = 48000.0;
    int maxBlockSize = 512;
    int numChannels = 2;
    StretchQualityMode qualityMode = StretchQualityMode::RealTime;

    int baseHalfTaps = 16;   // 16 in RT (32-tap base), 32 in HQ (64-tap base)
    int baseTotalTaps = 32;
    int maxHalfTaps = 72;    // Supports down to timeRatio = 0.25 (4x speed) with full AA
    double kaiserBeta = 9.5;

    // Precomputed polyphase table for speed <= 1.0 (zero transcendental/table lookups per tap)
    std::vector<float> polyphaseTable; // (kPolyphasePhases + 1) * baseTotalTaps

    // Precomputed 1D lookup tables for continuous anti-aliasing when speed > 1.0
    std::vector<float> sincTable;
    std::vector<float> kaiserTable;
    double maxSincX = 18.0;

    // Preallocated per-channel power-of-two ring buffer
    std::vector<std::vector<float>> ringBuffers;
    int ringCapacity = 0;
    int ringMask = 0;

    // Absolute 64-bit stream coordinates (zero cumulative drift)
    int64_t ringWritePos = 0;
    int64_t readIndex = 0;
    double readFrac = 0.0;

    // Drift-free constant-speed segment anchor
    int64_t anchorReadIndex = 0;
    double anchorReadFrac = 0.0;
    int64_t anchorOutSamples = 0;
    double anchorSpeed = 1.0;

    // Parameter state & click-free smoothing (real-time only)
    double targetTimeRatio = 1.0;
    double targetSpeed = 1.0;
    double currentSpeed = 1.0;
    double smoothingCoeff = 1.0;
    double requestedPitchSemitones = 0.0;

    // Flush state for exact-length offline renders
    bool flushing = false;
    int64_t flushEndInputPos = 0;
    int64_t logicalSourceCursor = 0;
};

} // namespace sluga
