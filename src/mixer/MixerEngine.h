#pragma once

#include "dsp/Effects.h"
#include "mixer/MixerRoutingGraph.h"
#include "mixer/MixerTypes.h"
#include "model/DawModel.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

namespace sluga
{

class PluginHost;

// =============================================================================
// Lock-Free Per-Channel & Master Telemetry (Audio Thread -> 60 FPS UI)
// =============================================================================
struct ChannelMeterReading
{
    float peakL = 0.0f;
    float peakR = 0.0f;
    float rmsL = 0.0f;
    float rmsR = 0.0f;
    float compGrDb = 0.0f;
    bool clipL = false;
    bool clipR = false;
};

struct MainMeterReading
{
    float peakL = 0.0f;
    float peakR = 0.0f;
    float rmsL = 0.0f;
    float rmsR = 0.0f;
    float limiterGrDb = 0.0f;
    bool clipL = false;
    bool clipR = false;
    float lufsMomentary = -70.0f;
    float lufsShortTerm = -70.0f;
    float lufsIntegrated = -70.0f;
};

struct AtomicChannelMeter
{
    std::atomic<float> peakL { 0.0f };
    std::atomic<float> peakR { 0.0f };
    std::atomic<float> rmsL { 0.0f };
    std::atomic<float> rmsR { 0.0f };
    std::atomic<float> compGrDb { 0.0f };
    std::atomic<bool> clipL { false };
    std::atomic<bool> clipR { false };

    void updateFromAudio(float pkL, float pkR, float rL, float rR, float grDb, float blockDecay) noexcept
    {
        const float prevL = peakL.load(std::memory_order_relaxed);
        const float prevR = peakR.load(std::memory_order_relaxed);
        peakL.store(std::max(pkL, prevL * blockDecay), std::memory_order_relaxed);
        peakR.store(std::max(pkR, prevR * blockDecay), std::memory_order_relaxed);
        rmsL.store(rL, std::memory_order_relaxed);
        rmsR.store(rR, std::memory_order_relaxed);
        compGrDb.store(grDb, std::memory_order_relaxed);
        if (pkL >= 1.0f)
            clipL.store(true, std::memory_order_relaxed);
        if (pkR >= 1.0f)
            clipR.store(true, std::memory_order_relaxed);
    }

    ChannelMeterReading read() const noexcept
    {
        ChannelMeterReading r;
        r.peakL = peakL.load(std::memory_order_relaxed);
        r.peakR = peakR.load(std::memory_order_relaxed);
        r.rmsL = rmsL.load(std::memory_order_relaxed);
        r.rmsR = rmsR.load(std::memory_order_relaxed);
        r.compGrDb = compGrDb.load(std::memory_order_relaxed);
        r.clipL = clipL.load(std::memory_order_relaxed);
        r.clipR = clipR.load(std::memory_order_relaxed);
        return r;
    }

    void resetClip() noexcept
    {
        clipL.store(false, std::memory_order_relaxed);
        clipR.store(false, std::memory_order_relaxed);
    }

    void resetAll() noexcept
    {
        peakL.store(0.0f, std::memory_order_relaxed);
        peakR.store(0.0f, std::memory_order_relaxed);
        rmsL.store(0.0f, std::memory_order_relaxed);
        rmsR.store(0.0f, std::memory_order_relaxed);
        compGrDb.store(0.0f, std::memory_order_relaxed);
        resetClip();
    }
};

// =============================================================================
// Linear 5-20 ms Click-Free Parameter Smoother (exact unity snapping)
// =============================================================================
class SmoothParam
{
public:
    void prepare(double sampleRate, float rampMs = 10.0f) noexcept
    {
        const double sr = std::max(8000.0, sampleRate);
        rampSamples = std::max(1, static_cast<int>(std::llround(sr * static_cast<double>(std::clamp(rampMs, 5.0f, 20.0f)) * 0.001)));
    }

    void reset(float val) noexcept
    {
        current = val;
        target = val;
        step = 0.0f;
        remaining = 0;
        initialized = true;
    }

    void uninitialize() noexcept
    {
        initialized = false;
        remaining = 0;
        step = 0.0f;
    }

    void setTarget(float newTarget) noexcept
    {
        if (!initialized)
        {
            reset(newTarget);
            return;
        }
        if (std::abs(newTarget - target) <= 1e-7f)
            return;
        target = newTarget;
        if (std::abs(target - current) <= 1e-7f)
        {
            current = target;
            remaining = 0;
            step = 0.0f;
            return;
        }
        remaining = rampSamples;
        step = (target - current) / static_cast<float>(remaining);
    }

    inline float next() noexcept
    {
        if (remaining > 0)
        {
            current += step;
            --remaining;
            if (remaining == 0)
                current = target;
        }
        return current;
    }

    inline void skip(int numSamples) noexcept
    {
        if (remaining <= 0 || numSamples <= 0)
            return;
        if (numSamples >= remaining)
        {
            current = target;
            remaining = 0;
        }
        else
        {
            current += step * static_cast<float>(numSamples);
            remaining -= numSamples;
        }
    }

    inline float getCurrent() const noexcept { return current; }
    inline float getTarget() const noexcept { return target; }
    inline bool isSmoothing() const noexcept { return remaining > 0; }
    inline bool isInitialized() const noexcept { return initialized; }

private:
    float current = 1.0f;
    float target = 1.0f;
    float step = 0.0f;
    int remaining = 0;
    int rampSamples = 480; // 10 ms @ 48 kHz
    bool initialized = false;
};

// =============================================================================
// Preallocated Zero-Copy-At-Zero Stereo PDC Delay Line
// =============================================================================
class PdcDelayLine
{
public:
    static constexpr int kMaxDelaySamples = 16384;

    void prepare();
    void reset() noexcept;
    void process(float* chL, float* chR, int numSamples, int delaySamples) noexcept;

private:
    static constexpr int kRingSize = 32768;
    static constexpr int kRingMask = kRingSize - 1;
    std::vector<float> ringL;
    std::vector<float> ringR;
    int writeIdx = 0;
    int lastDelay = 0;
};

// =============================================================================
// ITU-R BS.1770-4 K-Weighted Loudness Meter (Momentary / Short-Term / Integrated)
// =============================================================================
class KWeightedLufsMeter
{
public:
    void prepare(double sampleRate);
    void reset() noexcept;
    void processBlock(const float* left, const float* right, int numSamples) noexcept;

    float getMomentaryLufs() const noexcept { return momentaryLufs.load(std::memory_order_relaxed); }
    float getShortTermLufs() const noexcept { return shortTermLufs.load(std::memory_order_relaxed); }
    float getIntegratedLufs() const noexcept { return integratedLufs.load(std::memory_order_relaxed); }

private:
    struct Biquad
    {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double z1 = 0.0, z2 = 0.0;

        inline double process(double x) noexcept
        {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
        void reset() noexcept { z1 = 0.0; z2 = 0.0; }
    };

    static constexpr int kShortTermChunks = 30; // 30 x 100 ms = 3.0 s
    static constexpr int kMomentaryChunks = 4;  //  4 x 100 ms = 400 ms
    static constexpr int kIntegratedHistSize = 1024;

    double sampleRate = 48000.0;
    int samplesPerChunk = 4800; // 100 ms
    int chunkSampleCount = 0;
    double chunkEnergyAcc = 0.0;

    Biquad shelfL, shelfR;
    Biquad hpL, hpR;

    std::array<double, kShortTermChunks> ringChunks {};
    int ringPos = 0;
    int filledChunks = 0;

    // Preallocated history of 400 ms block mean-squares for relative -10 LU gated Integrated LUFS
    std::array<double, kIntegratedHistSize> gatedBlocks {};
    int gatedBlockCount = 0;
    int gatedWritePos = 0;

    std::atomic<float> momentaryLufs { -70.0f };
    std::atomic<float> shortTermLufs { -70.0f };
    std::atomic<float> integratedLufs { -70.0f };
};

// =============================================================================
// Lock-Free Multi-Core Parallel Worker Pool for Independent DAG Channels
// =============================================================================
class MixerParallelPool
{
public:
    explicit MixerParallelPool(int maxWorkers = 0);
    ~MixerParallelPool();

    MixerParallelPool(const MixerParallelPool&) = delete;
    MixerParallelPool& operator=(const MixerParallelPool&) = delete;

    using TaskFn = void (*)(void* ctx, int itemIndex);

    void executeLevel(int itemCount, TaskFn fn, void* ctx) noexcept;
    void setEnabled(bool enabled) noexcept { parallelEnabled.store(enabled, std::memory_order_relaxed); }
    bool isEnabled() const noexcept { return parallelEnabled.load(std::memory_order_relaxed); }
    int getWorkerCount() const noexcept { return static_cast<int>(workers.size()); }

private:
    void workerLoop();

    std::vector<std::thread> workers;
    std::atomic<bool> stopFlag { false };
    std::atomic<bool> parallelEnabled { true };

    std::atomic<uint64_t> jobGeneration { 0 };
    std::atomic<int> nextIndex { 0 };
    std::atomic<int> completedCount { 0 };
    int currentItemCount = 0;
    TaskFn currentFn = nullptr;
    void* currentCtx = nullptr;
};

// =============================================================================
// Per-Channel & Main Bus Real-Time Mixer Engine
// =============================================================================
class MixerEngine
{
public:
    static constexpr int kMaxInsertsPerChannel = 16;
    static constexpr int kMaxSendsPerChannel = 16;
    static constexpr int kMaxLatencyInsertsPerChannel = 4;
    static constexpr size_t kMaxMeterChannels = 256;

    struct ChannelDspState
    {
        // Preallocated 64-bit double summing accumulator (upstream buses/sends -> this channel)
        std::vector<double> sumInL;
        std::vector<double> sumInR;

        // Preallocated 32-bit working & output buffers (exclusive to this channel during parallel level!)
        juce::AudioBuffer<float> workBuf;
        juce::AudioBuffer<float> insertDryBuf;
        juce::AudioBuffer<float> chainDryBuf;
        juce::AudioBuffer<float> outputBuf;
        juce::AudioBuffer<float> listenOutBuf;
        std::array<juce::AudioBuffer<float>, kMaxSendsPerChannel> sendOutBufs;

        // Built-in DSP processors for bus/insert processing
        BusMixFxProcessor busMixFx;
        FenderAmpSim fenderAmp;
        ParametricEQ eq;
        StudioCompressor compressor;
        StudioVerb verb;
        StereoDelay delay;
        std::array<LatencyDelayProcessor, kMaxLatencyInsertsPerChannel> latencyInserts;
        std::array<std::shared_ptr<juce::AudioPluginInstance>, kMaxInsertsPerChannel> resolvedVst3;

        // Full-path PDC delay lines
        PdcDelayLine dryChainLatencyLine;
        PdcDelayLine outputPdcLine;
        PdcDelayLine listenPdcLine;
        std::array<PdcDelayLine, kMaxSendsPerChannel> sendPdcLines;

        // 10 ms click-free smoothers
        SmoothParam faderGainSmoother;
        SmoothParam muteSmoother;
        SmoothParam soloSmoother;
        SmoothParam panLSmoother;
        SmoothParam panRSmoother;
        SmoothParam masterInsertWetSmoother;
        std::array<SmoothParam, kMaxInsertsPerChannel> insertWetSmoothers;
        std::array<SmoothParam, kMaxSendsPerChannel> sendGainSmoothers;

        // Track identity to detect track replacement and avoid cross-track smoother leakage
        juce::String boundTrackId;
        bool hasActiveOutput = false;
        bool hasActiveListen = false;
        std::array<bool, kMaxSendsPerChannel> sendHasAudio {};

        void prepare(double sampleRate, int maxBlockSize);
        void resetDsp() noexcept;
        void clearSumming(int numSamples) noexcept;
    };

    struct MainDspState
    {
        std::vector<double> sumInL;
        std::vector<double> sumInR;
        std::vector<double> listenSumInL;
        std::vector<double> listenSumInR;

        juce::AudioBuffer<float> workBuf;
        juce::AudioBuffer<float> insertDryBuf;
        juce::AudioBuffer<float> listenWorkBuf;

        // Dedicated pre- and post-fader built-in insert DSP chains
        FenderAmpSim preAmp, postAmp;
        ParametricEQ preEq, postEq;
        StudioCompressor preComp, postComp;
        StudioVerb preVerb, postVerb;
        StereoDelay preDelay, postDelay;
        std::array<LatencyDelayProcessor, kMaxLatencyInsertsPerChannel> preLatencyInserts;
        std::array<LatencyDelayProcessor, kMaxLatencyInsertsPerChannel> postLatencyInserts;
        std::array<std::shared_ptr<juce::AudioPluginInstance>, kMaxInsertsPerChannel> preResolvedVst3;
        std::array<std::shared_ptr<juce::AudioPluginInstance>, kMaxInsertsPerChannel> postResolvedVst3;
        MasterLimiter masterLimiter;

        SmoothParam mainGainSmoother;
        SmoothParam mainMuteSmoother;
        SmoothParam mainDimSmoother;
        SmoothParam monoCheckSmoother;
        SmoothParam listenGainSmoother;
        std::array<SmoothParam, kMaxInsertsPerChannel> preInsertWetSmoothers;
        std::array<SmoothParam, kMaxInsertsPerChannel> postInsertWetSmoothers;

        AtomicChannelMeter mainMeter;
        AtomicChannelMeter listenMeter;
        KWeightedLufsMeter lufsMeter;

        void prepare(double sampleRate, int maxBlockSize);
        void resetDsp() noexcept;
        void clearSumming(int numSamples) noexcept;
    };

    // Callback provided by AudioEngine to render a track's source audio (clips, live input, synths)
    // into channelWorkBuf (2 channels, numSamples) BEFORE inserts/sends/fader.
    using SourceGeneratorFn = void (*)(void* userCtx,
                                       int trackIndex,
                                       juce::AudioBuffer<float>& channelWorkBuf,
                                       int numSamples);

    // Optional callback provided by AudioEngine to mix metronome into Main before Main fader.
    using MetronomeFn = void (*)(void* userCtx,
                                 juce::AudioBuffer<float>& mainWorkBuf,
                                 int numSamples);

    MixerEngine();
    ~MixerEngine() = default;

    void prepare(double sampleRate, int maxBlockSize);
    void ensureChannelCapacity(size_t numChannels);
    void resetAllDsp() noexcept;

    // Rebuild DAG routing & PDC execution plan off-RT (under projectLock in AudioEngine)
    void rebuildPlan(const Project& project, const PluginHost& pluginHost);
    const MixerExecutionPlan& getPlan() const noexcept { return activePlan; }

    // Run full 64-bit DAG parallel console mix for one block.
    // Returns total latency reported on Main bus (samples).
    int processBlock(const Project& project,
                     double curBeat,
                     double bpm,
                     float* const* outputChannelData,
                     int numOutputChannels,
                     int numSamples,
                     SourceGeneratorFn sourceGenFn,
                     void* sourceGenCtx,
                     MetronomeFn metronomeFn,
                     void* metronomeCtx,
                     juce::AudioBuffer<float>* optionalListenOut = nullptr) noexcept;

    // Lock-free telemetry access (safe at 60 fps from UI thread without taking projectLock!)
    size_t getMeterChannelCount() const noexcept { return activeChannelCount.load(std::memory_order_acquire); }
    ChannelMeterReading readChannelMeter(size_t index) const noexcept;
    MainMeterReading readMainMeter() const noexcept;
    ChannelMeterReading readListenBusMeter() const noexcept;

    void resetChannelClip(size_t index) noexcept;
    void resetMainClip() noexcept;
    void resetAllClips() noexcept;
    void resetLufsMeter() noexcept;

    void setParallelEnabled(bool enabled) noexcept { workerPool.setEnabled(enabled); }
    bool isParallelEnabled() const noexcept { return workerPool.isEnabled(); }
    int getParallelWorkerCount() const noexcept { return workerPool.getWorkerCount(); }

    // Compute insert latency for a single track (used by rebuildPlan & tests)
    static int computeTrackInsertLatencySamples(const Track& track, const PluginHost& pluginHost);

private:
    struct ParallelLevelContext
    {
        MixerEngine* self = nullptr;
        const Project* project = nullptr;
        const std::vector<int>* levelTracks = nullptr;
        double curBeat = 0.0;
        double bpm = 120.0;
        int numSamples = 0;
        SourceGeneratorFn sourceGenFn = nullptr;
        void* sourceGenCtx = nullptr;
    };

    static void runChannelTask(void* ctx, int levelLocalIndex) noexcept;
    void processSingleChannel(int trackIndex,
                              const Project& project,
                              double curBeat,
                              double bpm,
                              int numSamples,
                              SourceGeneratorFn sourceGenFn,
                              void* sourceGenCtx) noexcept;

    void processInsertChain(juce::AudioBuffer<float>& buf,
                            juce::AudioBuffer<float>& dryScratch,
                            const std::vector<DeviceState>& devices,
                            std::array<SmoothParam, kMaxInsertsPerChannel>& wetSmoothers,
                            FenderAmpSim& amp,
                            ParametricEQ& eq,
                            StudioCompressor& comp,
                            StudioVerb& verb,
                            StereoDelay& delay,
                            std::array<LatencyDelayProcessor, kMaxLatencyInsertsPerChannel>& latencyInserts,
                            const std::array<std::shared_ptr<juce::AudioPluginInstance>, kMaxInsertsPerChannel>& resolvedVst3,
                            double bpm,
                            bool skipInstruments) noexcept;

    double sampleRate = 48000.0;
    int maxBlockSize = 512;
    float meterBlockDecay = 0.85f;

    std::vector<std::unique_ptr<ChannelDspState>> channels;
    std::array<AtomicChannelMeter, kMaxMeterChannels> channelMeters;
    std::atomic<size_t> activeChannelCount { 0 };
    MainDspState mainState;
    MixerExecutionPlan activePlan;
    MixerParallelPool workerPool;
};

} // namespace sluga
