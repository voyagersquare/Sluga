#pragma once

#include "warp/IStretchEngine.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace RubberBand
{
class RubberBandStretcher;
}

namespace sluga
{

// Polyphonic spectral timestretch & pitch-shift engine implementing Complex and Complex Pro
// behind IStretchEngine, backed by Rubber Band Library R3 (v4.0, OptionEngineFiner).
//
// Profiles:
// - RealTime mode          : R3 OptionWindowShort + OptionChannelsTogether + OptionThreadingNever
//                            (lower latency & lower CPU during interactive editing/playback).
// - HighQualityOffline mode: R3 OptionWindowStandard full multi-resolution STFT
//                            (long window for bass, short windows for highs) for StretchCache & Export.
// - Complex                : Polyphonic spectral stretching & pitch shifting (formants shift naturally).
// - ComplexPro             : Full R3 quality + continuous Formants preservation (0..100 %) and
//                            spectral Envelope weighting (0..256, unity at 128).
// - Bit-exact bypass       : Unity speed, 0 semitones pitch, and neutral formant envelope bypasses
//                            spectral processing completely for 0.0f difference vs input.
class SpectralEngine final : public IStretchEngine
{
public:
    explicit SpectralEngine(bool proMode = false);
    ~SpectralEngine() override;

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

    WarpMode getMode() const noexcept override
    {
        return isProMode ? WarpMode::ComplexPro : WarpMode::Complex;
    }

    const char* getEngineName() const noexcept override
    {
        return isProMode ? "Sluga Spectral Complex Pro (R3)" : "Sluga Spectral Complex (R3)";
    }

    bool isComplexPro() const noexcept { return isProMode; }

private:
    static constexpr int kScratchChunk = 1024;

    void applyParametersToStretcher() noexcept;
    void primeStartPadIfNeeded() noexcept;
    void drainStartDelay() noexcept;

    bool isProMode = false;
    double sampleRate = 48000.0;
    int maxBlockSize = 512;
    int numChannels = 2;
    StretchQualityMode qualityMode = StretchQualityMode::RealTime;

    std::unique_ptr<RubberBand::RubberBandStretcher> stretcher;

    // Preallocated zero-pad & discard scratch buffers (zero allocations in process()/flush())
    std::vector<std::vector<float>> zeroPadBuffers;
    std::vector<std::vector<float>> discardBuffers;
    const float* zeroPadPtrs[2] = { nullptr, nullptr };
    float* discardPtrs[2] = { nullptr, nullptr };

    // Target parameters
    double targetTimeRatio = 1.0;
    double pitchSemitones = 0.0;
    double pitchScale = 1.0;
    float formantsPercent = 100.0f;  // 0..100 % (ComplexPro)
    float formantEnvelope = 128.0f;  // 0..256, default 128 = neutral (ComplexPro)

    // Streaming & exact-length flush tracking
    int cachedLatencySamples = 0;
    bool primed = false;
    bool usedSpectralEngine = false;
    bool flushing = false;
    bool finalPadSent = false;
    int64_t startDelayRemaining = 0;
    int64_t totalInputFramesFed = 0;
    double expectedOutputFramesExact = 0.0;
    int64_t totalOutputFramesEmitted = 0;
    int64_t targetFinalOutputFrames = 0;
    int64_t logicalSourceCursor = 0;
};

} // namespace sluga
