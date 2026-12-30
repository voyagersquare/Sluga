#pragma once

#include "warp/WarpTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <cstdint>
#include <memory>

namespace sluga
{

// Unified interface for all time-stretching and pitch-shifting engines behind Sluga's Warp system.
//
// Core conventions:
// - Internal audio format: 32-bit float, 44.1 kHz to 192 kHz, mono (1 ch) or stereo (2 ch).
// - Strict timeRatio definition: timeRatio = outputDuration / inputDuration
//     * timeRatio = 1.0 -> original speed (exact bypass when pitch == 0 and no formant shift)
//     * timeRatio = 2.0 -> output is twice as long (half playback speed)
//     * timeRatio = 0.5 -> output is half as long (double playback speed)
//     * Allowed range: [0.25, 4.0], recommended: [0.5, 2.0].
// - Real-time safety: reset(), seek(), setTimeRatio(), setPitchSemitones(), setFormant(),
//   getLatency(), process(), and flush() MUST NOT allocate memory, lock mutexes, access disk,
//   or throw exceptions.
class IStretchEngine
{
public:
    virtual ~IStretchEngine() = default;

    // Allocates all internal workspaces, FFT plans, and lookup tables. Called off the audio thread.
    virtual void prepare(double sampleRate,
                         int maxBlockSize,
                         int numChannels,
                         StretchQualityMode quality = StretchQualityMode::RealTime) = 0;

    // Clears internal DSP delay lines and state without freeing preallocated memory.
    virtual void reset() noexcept = 0;

    // Repositions logical source cursor to sourceSample and resets streaming continuity cleanly.
    virtual void seek(int64_t sourceSample) noexcept = 0;

    // Sets outputDuration / inputDuration ratio, clamped to [kMinStretchTimeRatio, kMaxStretchTimeRatio].
    virtual void setTimeRatio(double timeRatio) noexcept = 0;

    // Sets independent pitch shift in semitones (for modes where pitch is decoupled from speed).
    virtual void setPitchSemitones(double semitones) noexcept = 0;

    // Sets formant preservation percentage [0..100] and optional spectral envelope/timbre weighting.
    virtual void setFormant(float preservePercent, float envelopeOrShift = 128.0f) noexcept = 0;

    // Reports algorithmic latency in samples (for transport/track PDC compensation).
    virtual int getLatency() const noexcept = 0;

    // Streaming audio processing. Consumes up to numInputSamples and writes up to numOutputSamples.
    // Returns the actual number of output samples written (<= numOutputSamples).
    // If inputSamplesConsumed is non-null, writes how many input samples were consumed.
    virtual int process(const float* const* inputChannels,
                        int numInputSamples,
                        float* const* outputChannels,
                        int numOutputSamples,
                        int* inputSamplesConsumed = nullptr) noexcept = 0;

    // Drains remaining buffered samples at the end of an offline finite clip render.
    // Returns the number of output samples written (0 when fully flushed).
    virtual int flush(float* const* outputChannels, int maxOutputSamples) noexcept = 0;

    // Estimates how many input samples are needed to produce desiredOutputSamples at the current ratio.
    virtual int getRequiredInputSamples(int desiredOutputSamples) const noexcept;

    // True when engine is currently in bit-identical unity bypass (timeRatio == 1, pitch == 0, no formant shift).
    virtual bool isBypassActive() const noexcept = 0;

    virtual WarpMode getMode() const noexcept = 0;
    virtual const char* getEngineName() const noexcept = 0;
};

// Deterministic offline rendering helper exercising IStretchEngine::prepare/reset/set*/process/flush.
// Guarantees output buffer length matches std::llround(input.getNumSamples() * timeRatio) within <= 1 sample.
struct OfflineStretchResult
{
    juce::AudioBuffer<float> buffer;
    int64_t expectedSamples = 0;
    int64_t actualSamples = 0;
    bool bypassed = false;
};

OfflineStretchResult renderOfflineStretch(IStretchEngine& engine,
                                          const juce::AudioBuffer<float>& input,
                                          double sampleRate,
                                          double timeRatio,
                                          double pitchSemitones = 0.0,
                                          float formantPercent = 100.0f,
                                          float formantEnvelope = 128.0f,
                                          StretchQualityMode quality = StretchQualityMode::HighQualityOffline,
                                          int chunkSize = 512);

// Factory for creating stretch engines by WarpMode (all 6 concrete modes registered: Beats, Tones,
// Texture, RePitch, Complex, ComplexPro; WarpMode::Auto defaults to Complex when no analysis is given).
std::unique_ptr<IStretchEngine> createStretchEngine(WarpMode mode);

// Creates the concrete engine resolved by params.getEffectiveMode() (honoring Auto -> resolvedAutoMode)
// and applies all scalar parameters (pitch, formants, beats, tones grain size, texture grain/fluctuation).
std::unique_ptr<IStretchEngine> createStretchEngineForParams(const WarpParameters& params,
                                                             double sourceTempoBpm = 120.0);

// Applies all mode-specific scalar parameters from WarpParameters to an already-created engine (RT-safe).
void applyWarpParameters(IStretchEngine& engine,
                         const WarpParameters& params,
                         double sourceTempoBpm = 120.0) noexcept;

} // namespace sluga
