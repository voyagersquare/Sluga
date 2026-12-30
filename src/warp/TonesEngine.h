#pragma once

#include "warp/IStretchEngine.h"
#include "warp/RePitchEngine.h"

#include <juce_dsp/juce_dsp.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace sluga
{

// Pitch-synchronous granular timestretch & pitch-shift engine ("Tones" mode) designed for
// vocals, bass, and monophonic solo instruments.
//
// Algorithm:
// - Fast FFT-accelerated YIN pitch tracker (de Cheveigne & Kawahara CMNDF + parabolic sub-sample
//   refinement) running on a decimated ~24 kHz analysis stream (50 Hz - 1200 Hz fundamental range).
// - Pitch-synchronous WSOLA with asymmetric half-Hann COLA windows (exact unity sum even as grain
//   lengths adapt dynamically to detected pitch periods or live Grain Size slider sweeps).
// - Sub-sample parabolic cross-correlation refinement + cubic Hermite grain interpolation keeps
//   tonal pitch drift well below 1 cent (typically < 0.1 cent on 440 Hz sinusoids).
// - Decoupled pitch shifting (-24..+24 semitones) via preallocated Kaiser windowed-sinc resampler
//   (bypassed with zero latency/CPU when pitchSemitones == 0).
// - Bit-exact bypass when timeRatio == 1.0 and pitchSemitones == 0.0.
// - Real-time safe: zero allocations, locks, disk I/O, or exceptions inside process()/flush()/reset()/seek().
class TonesEngine final : public IStretchEngine
{
public:
    TonesEngine();
    ~TonesEngine() override = default;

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

    WarpMode getMode() const noexcept override { return WarpMode::Tones; }
    const char* getEngineName() const noexcept override { return "Sluga YIN Pitch-Sync Tones"; }

    // Tones-specific parameter (12..100 ms, default 30 ms). RT-safe.
    void setGrainSizeMs(float grainSizeMs) noexcept;
    float getGrainSizeMs() const noexcept { return grainSizeMs; }

    // Diagnostic accessors for YIN pitch tracker (useful for UI readouts and unit verification)
    double getLastDetectedPitchHz() const noexcept { return lastDetectedPitchHz; }
    bool isLastFrameVoiced() const noexcept { return lastFrameVoiced; }

private:
    static constexpr int kYinFftOrder = 11; // 2048-pt FFT for linear correlation of W=512, tauMax=512
    static constexpr int kYinFftSize = 1 << kYinFftOrder;
    static constexpr int kYinWindowSize = 512;
    static constexpr int kYinMaxTau = 512;
    static constexpr int kInternalChunk = 512;

    void pushOneInputFrame(const float* const* inputChannels, int idx) noexcept;
    float readRingSampleCubic(int channel, double pos) const noexcept;
    float readRingMonoCubic(double pos) const noexcept;
    bool estimatePitchPeriodYin(int64_t centerSourcePos, double& outPeriodSamples) noexcept;
    double findBestOverlapOffset(double idealPos, int overlapLen, int searchRadius) const noexcept;
    int computeTargetHalfGrainSamples(bool voiced, double periodSamples) const noexcept;
    bool canSynthesizeNextGrain(bool allowEndPad) const noexcept;
    void synthesizeOneGrain(bool allowEndPad) noexcept;
    void pushWsolaSampleToFifo(float s0, float s1) noexcept;
    int popWsolaFifo(float* const* dst, int maxSamples) noexcept;
    int processWsolaStage(const float* const* inputChannels,
                          int numInputSamples,
                          float* const* outputChannels,
                          int numOutputSamples,
                          int* inputSamplesConsumed) noexcept;
    int flushWsolaStage(float* const* outputChannels, int maxOutputSamples) noexcept;
    void updateDerivedRates() noexcept;
    void resetVirtualAnchor() noexcept;

    double sampleRate = 48000.0;
    int maxBlockSize = 512;
    int numChannels = 2;
    StretchQualityMode qualityMode = StretchQualityMode::RealTime;

    // Parameters
    double targetTimeRatio = 1.0;
    double pitchSemitones = 0.0;
    double pitchFactor = 1.0;
    double targetWsolaRatio = 1.0;
    double currentWsolaRatio = 1.0;
    double smoothingCoeff = 1.0;
    float grainSizeMs = 30.0f;

    // Preallocated input ring buffer (power-of-two)
    std::vector<std::vector<float>> ringBuffers;
    std::vector<float> ringMonoBuffer;
    int ringCapacity = 0;
    int ringMask = 0;
    int64_t ringWritePos = 0;

    // Preallocated WSOLA OLA state & output FIFO (power-of-two)
    int minHalfGrainSamples = 288;
    int maxHalfGrainSamples = 2400;
    int maxSearchRadiusSamples = 1440;
    int baseLatencySamples = 1440;
    std::vector<std::vector<float>> olaBuffer; // [ch][maxHalfGrainSamples]
    std::vector<float> prevOverlapTemplate;    // [maxHalfGrainSamples] unwindowed mono reference
    mutable std::vector<float> wsolaSearchLinear; // Preallocated linear slice for SIMD WSOLA NCC
    int prevHalfGrainLen = 720;
    bool firstGrainPending = true;

    std::vector<std::vector<float>> outFifo;
    int outFifoCapacity = 0;
    int outFifoMask = 0;
    int outFifoRead = 0;
    int outFifoWrite = 0;
    int outFifoCount = 0;

    // Preallocated YIN FFT workspace (zero allocs in process())
    std::unique_ptr<juce::dsp::FFT> yinFft;
    int yinDecimation = 2;
    double yinEffectiveSr = 24000.0;
    int yinMinTau = 20;
    int yinMaxTau = 480;
    std::vector<float> yinDecimSignal;    // [kYinWindowSize + kYinMaxTau]
    std::vector<float> yinFftBufA;        // [2 * kYinFftSize]
    std::vector<float> yinFftBufB;        // [2 * kYinFftSize]
    std::vector<float> yinDiff;           // [kYinMaxTau + 1]
    std::vector<float> yinCmndf;          // [kYinMaxTau + 1]
    double lastDetectedPeriodSamples = 0.0;
    double lastDetectedPitchHz = 0.0;
    bool lastFrameVoiced = false;
    int yinGrainCounter = 0;

    // Drift-free anchored virtual analysis cursor
    double virtualAnalysisPos = 0.0;
    double anchorAnalysisPos = 0.0;
    int64_t anchorWsolaOutSamples = 0;
    double anchorWsolaRatio = 1.0;

    // Pitch-shift stage (preallocated windowed-sinc resampler + scratch buffers)
    RePitchEngine pitchResampler;
    std::vector<std::vector<float>> scratchBuffers;
    float* scratchPtrs[2] = { nullptr, nullptr };
    const float* scratchConstPtrs[2] = { nullptr, nullptr };
    int scratchReadPos = 0;
    int scratchCount = 0;

    // Streaming & exact-length offline flush accounting
    bool usedTonesEngine = false;
    bool usedPitchResampler = false;
    bool wsolaFlushing = false;
    bool finalFlushing = false;
    int64_t flushEndInputPos = 0;
    double expectedWsolaOutExact = 0.0;
    int64_t wsolaOutEmitted = 0;
    int64_t targetWsolaOutFrames = 0;
    double expectedFinalOutExact = 0.0;
    int64_t finalOutEmitted = 0;
    int64_t targetFinalOutFrames = 0;
    int64_t logicalSourceCursor = 0;
};

} // namespace sluga
