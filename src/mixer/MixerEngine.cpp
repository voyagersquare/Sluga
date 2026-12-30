#include "mixer/MixerEngine.h"
#include "engine/PluginHost.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sluga
{

namespace
{
inline constexpr double kPi = 3.14159265358979323846;

inline float sanitizeSample(float x) noexcept
{
    return std::isfinite(x) ? x : 0.0f;
}

inline void measureBlockLevels(const float* chL, const float* chR, int numSamples,
                               float& outPeakL, float& outPeakR,
                               float& outRmsL, float& outRmsR) noexcept
{
    float pkL = 0.0f;
    float pkR = 0.0f;
    double sqL = 0.0;
    double sqR = 0.0;
    for (int s = 0; s < numSamples; ++s)
    {
        const float l = chL[s];
        const float r = chR[s];
        pkL = std::max(pkL, std::abs(l));
        pkR = std::max(pkR, std::abs(r));
        sqL += static_cast<double>(l) * static_cast<double>(l);
        sqR += static_cast<double>(r) * static_cast<double>(r);
    }
    const double invN = numSamples > 0 ? (1.0 / static_cast<double>(numSamples)) : 0.0;
    outPeakL = pkL;
    outPeakR = pkR;
    outRmsL = static_cast<float>(std::sqrt(sqL * invN));
    outRmsR = static_cast<float>(std::sqrt(sqR * invN));
}

inline float powerToLufs(double meanSquareSum) noexcept
{
    if (!std::isfinite(meanSquareSum) || meanSquareSum <= 1.0e-10)
        return -70.0f;
    const double lufs = -0.691 + 10.0 * std::log10(meanSquareSum);
    return static_cast<float>(std::clamp(lufs, -70.0, 12.0));
}

} // namespace

// =============================================================================
// PdcDelayLine
// =============================================================================
void PdcDelayLine::prepare()
{
    ringL.assign(static_cast<size_t>(kRingSize), 0.0f);
    ringR.assign(static_cast<size_t>(kRingSize), 0.0f);
    writeIdx = 0;
    lastDelay = 0;
}

void PdcDelayLine::reset() noexcept
{
    std::fill(ringL.begin(), ringL.end(), 0.0f);
    std::fill(ringR.begin(), ringR.end(), 0.0f);
    writeIdx = 0;
    lastDelay = 0;
}

void PdcDelayLine::process(float* chL, float* chR, int numSamples, int delaySamples) noexcept
{
    const int d = std::clamp(delaySamples, 0, kMaxDelaySamples);
    if (d <= 0)
    {
        if (lastDelay > 0 && !ringL.empty())
        {
            std::fill(ringL.begin(), ringL.end(), 0.0f);
            std::fill(ringR.begin(), ringR.end(), 0.0f);
            writeIdx = 0;
            lastDelay = 0;
        }
        return; // Zero-copy bit-identical pass-through!
    }

    if (ringL.empty() || numSamples <= 0)
        return;

    lastDelay = d;
    float* rL = ringL.data();
    float* rR = ringR.data();
    for (int s = 0; s < numSamples; ++s)
    {
        const int rIdx = (writeIdx - d) & kRingMask;
        const float inL = chL[s];
        const float inR = chR[s];
        rL[writeIdx] = inL;
        rR[writeIdx] = inR;
        chL[s] = rL[rIdx];
        chR[s] = rR[rIdx];
        writeIdx = (writeIdx + 1) & kRingMask;
    }
}

// =============================================================================
// KWeightedLufsMeter (ITU-R BS.1770-4)
// =============================================================================
void KWeightedLufsMeter::prepare(double sr)
{
    sampleRate = std::max(8000.0, sr);
    samplesPerChunk = std::max(64, static_cast<int>(std::llround(sampleRate * 0.1))); // 100 ms chunks

    // Stage 1: Head-related high-shelf pre-filter (+4 dB @ 1681.97 Hz)
    {
        constexpr double f0 = 1681.9744509555319;
        constexpr double G = 3.99984385397;
        constexpr double Q = 0.7071752369554193;
        const double K = std::tan(kPi * std::min(f0, sampleRate * 0.45) / sampleRate);
        const double Vh = std::pow(10.0, G / 20.0);
        const double Vb = std::pow(Vh, 0.499666774155);
        const double a0 = 1.0 + K / Q + K * K;

        shelfL.b0 = (Vh + Vb * K / Q + K * K) / a0;
        shelfL.b1 = 2.0 * (K * K - Vh) / a0;
        shelfL.b2 = (Vh - Vb * K / Q + K * K) / a0;
        shelfL.a1 = 2.0 * (K * K - 1.0) / a0;
        shelfL.a2 = (1.0 - K / Q + K * K) / a0;
        shelfR = shelfL;
    }

    // Stage 2: RLB 2nd-order Butterworth high-pass (38.135 Hz)
    {
        constexpr double f0 = 38.13547087613982;
        constexpr double Q = 0.5003270373253953;
        const double K = std::tan(kPi * f0 / sampleRate);
        const double a0 = 1.0 + K / Q + K * K;

        hpL.b0 = 1.0 / a0;
        hpL.b1 = -2.0 / a0;
        hpL.b2 = 1.0 / a0;
        hpL.a1 = 2.0 * (K * K - 1.0) / a0;
        hpL.a2 = (1.0 - K / Q + K * K) / a0;
        hpR = hpL;
    }

    reset();
}

void KWeightedLufsMeter::reset() noexcept
{
    shelfL.reset();
    shelfR.reset();
    hpL.reset();
    hpR.reset();
    ringChunks.fill(0.0);
    gatedBlocks.fill(0.0);
    ringPos = 0;
    filledChunks = 0;
    chunkSampleCount = 0;
    chunkEnergyAcc = 0.0;
    gatedBlockCount = 0;
    gatedWritePos = 0;
    momentaryLufs.store(-70.0f, std::memory_order_relaxed);
    shortTermLufs.store(-70.0f, std::memory_order_relaxed);
    integratedLufs.store(-70.0f, std::memory_order_relaxed);
}

void KWeightedLufsMeter::processBlock(const float* left, const float* right, int numSamples) noexcept
{
    if (left == nullptr || right == nullptr || numSamples <= 0)
        return;

    // Absolute gate power threshold for -70 LKFS: 10^((-70 + 0.691) / 10)
    static constexpr double kAbsGatePower = 1.17246e-7;

    for (int s = 0; s < numSamples; ++s)
    {
        const double yL = hpL.process(shelfL.process(static_cast<double>(left[s])));
        const double yR = hpR.process(shelfR.process(static_cast<double>(right[s])));
        chunkEnergyAcc += yL * yL + yR * yR;
        ++chunkSampleCount;

        if (chunkSampleCount >= samplesPerChunk)
        {
            const double chunkPower = chunkEnergyAcc / static_cast<double>(chunkSampleCount);
            chunkEnergyAcc = 0.0;
            chunkSampleCount = 0;

            ringChunks[static_cast<size_t>(ringPos)] = chunkPower;
            ringPos = (ringPos + 1) % kShortTermChunks;
            if (filledChunks < kShortTermChunks)
                ++filledChunks;

            // Momentary (400 ms = 4 chunks)
            const int mCount = std::min(filledChunks, kMomentaryChunks);
            double mSum = 0.0;
            for (int k = 0; k < mCount; ++k)
            {
                const int idx = (ringPos - 1 - k + kShortTermChunks) % kShortTermChunks;
                mSum += ringChunks[static_cast<size_t>(idx)];
            }
            const double mPower = (mCount > 0) ? (mSum / static_cast<double>(mCount)) : 0.0;
            momentaryLufs.store(powerToLufs(mPower), std::memory_order_relaxed);

            // Short-term (3.0 s = 30 chunks)
            double sSum = 0.0;
            for (int k = 0; k < filledChunks; ++k)
            {
                const int idx = (ringPos - 1 - k + kShortTermChunks) % kShortTermChunks;
                sSum += ringChunks[static_cast<size_t>(idx)];
            }
            const double sPower = (filledChunks > 0) ? (sSum / static_cast<double>(filledChunks)) : 0.0;
            shortTermLufs.store(powerToLufs(sPower), std::memory_order_relaxed);

            // BS.1770-4 two-stage gated Integrated LUFS over 400 ms overlapping blocks
            if (filledChunks >= kMomentaryChunks && mPower > kAbsGatePower)
            {
                gatedBlocks[static_cast<size_t>(gatedWritePos)] = mPower;
                gatedWritePos = (gatedWritePos + 1) % kIntegratedHistSize;
                if (gatedBlockCount < kIntegratedHistSize)
                    ++gatedBlockCount;

                double absSum = 0.0;
                for (int i = 0; i < gatedBlockCount; ++i)
                    absSum += gatedBlocks[static_cast<size_t>(i)];
                const double ungatedAvg = absSum / static_cast<double>(gatedBlockCount);
                const double relGate = ungatedAvg * 0.1; // -10 LU relative threshold

                double relSum = 0.0;
                int relCount = 0;
                for (int i = 0; i < gatedBlockCount; ++i)
                {
                    if (gatedBlocks[static_cast<size_t>(i)] >= relGate)
                    {
                        relSum += gatedBlocks[static_cast<size_t>(i)];
                        ++relCount;
                    }
                }
                if (relCount > 0)
                    integratedLufs.store(powerToLufs(relSum / static_cast<double>(relCount)), std::memory_order_relaxed);
            }
        }
    }
}

// =============================================================================
// MixerParallelPool (ABA-free ring-buffered lock-free multi-core pool)
// =============================================================================
namespace
{
constexpr size_t kJobRingSize = 64;
constexpr size_t kJobRingMask = kJobRingSize - 1;

struct ParallelJobSlot
{
    std::atomic<int> nextIndex { 0 };
    std::atomic<int> completedCount { 0 };
    int itemCount = 0;
    MixerParallelPool::TaskFn fn = nullptr;
    void* ctx = nullptr;
};
} // namespace

// Keep job ring internal to a single clean helper allocated once per pool
struct MixerParallelPoolRing
{
    std::array<ParallelJobSlot, kJobRingSize> slots;
};

static std::array<ParallelJobSlot, kJobRingSize>& getSlotArray(void*& ptr)
{
    return *static_cast<std::array<ParallelJobSlot, kJobRingSize>*>(ptr);
}

MixerParallelPool::MixerParallelPool(int maxWorkers)
{
    currentCtx = new std::array<ParallelJobSlot, kJobRingSize>();
    int hw = static_cast<int>(std::thread::hardware_concurrency());
    if (hw <= 1)
        hw = 2;
    const int desired = (maxWorkers > 0)
        ? std::clamp(maxWorkers, 0, 7)
        : std::clamp(hw - 1, 0, 7);

    workers.reserve(static_cast<size_t>(desired));
    for (int i = 0; i < desired; ++i)
        workers.emplace_back([this]() { workerLoop(); });
}

MixerParallelPool::~MixerParallelPool()
{
    stopFlag.store(true, std::memory_order_release);
    jobGeneration.fetch_add(1, std::memory_order_acq_rel);
    jobGeneration.notify_all();
    for (auto& t : workers)
    {
        if (t.joinable())
            t.join();
    }
    delete static_cast<std::array<ParallelJobSlot, kJobRingSize>*>(currentCtx);
    currentCtx = nullptr;
}

void MixerParallelPool::workerLoop()
{
    auto& slots = getSlotArray(currentCtx);
    uint64_t seenGen = 0;

    while (true)
    {
        jobGeneration.wait(seenGen, std::memory_order_acquire);
        if (stopFlag.load(std::memory_order_acquire))
            break;

        const uint64_t latestGen = jobGeneration.load(std::memory_order_acquire);
        if (latestGen == seenGen)
            continue;
        seenGen = latestGen;

        auto& slot = slots[static_cast<size_t>(seenGen & kJobRingMask)];
        const int count = slot.itemCount;
        auto* fn = slot.fn;
        void* ctx = slot.ctx;
        if (fn == nullptr || count <= 0)
            continue;

        while (true)
        {
            const int idx = slot.nextIndex.fetch_add(1, std::memory_order_acq_rel);
            if (idx >= count)
                break;
            fn(ctx, idx);
            slot.completedCount.fetch_add(1, std::memory_order_release);
        }
    }
}

void MixerParallelPool::executeLevel(int itemCount, TaskFn fn, void* ctx) noexcept
{
    if (fn == nullptr || itemCount <= 0)
        return;

    // Fast path: 1 channel or single-thread mode -> inline with zero thread wakeups
    if (itemCount == 1 || workers.empty() || !parallelEnabled.load(std::memory_order_relaxed))
    {
        for (int i = 0; i < itemCount; ++i)
            fn(ctx, i);
        return;
    }

    auto& slots = getSlotArray(currentCtx);
    const uint64_t nextGen = jobGeneration.load(std::memory_order_relaxed) + 1;
    auto& slot = slots[static_cast<size_t>(nextGen & kJobRingMask)];
    slot.itemCount = itemCount;
    slot.fn = fn;
    slot.ctx = ctx;
    slot.nextIndex.store(0, std::memory_order_relaxed);
    slot.completedCount.store(0, std::memory_order_relaxed);

    // Publish generation & wake workers
    jobGeneration.store(nextGen, std::memory_order_release);
    jobGeneration.notify_all();

    // Audio thread participates in draining the exact same work queue
    while (true)
    {
        const int idx = slot.nextIndex.fetch_add(1, std::memory_order_acq_rel);
        if (idx >= itemCount)
            break;
        fn(ctx, idx);
        slot.completedCount.fetch_add(1, std::memory_order_release);
    }

    // Wait for any in-flight worker items in this topological level to complete
    while (slot.completedCount.load(std::memory_order_acquire) < itemCount)
        std::this_thread::yield();
}

// =============================================================================
// ChannelDspState
// =============================================================================
void MixerEngine::ChannelDspState::prepare(double sr, int blockSize)
{
    const int safeBlock = std::max(64, blockSize);
    sumInL.assign(static_cast<size_t>(safeBlock), 0.0);
    sumInR.assign(static_cast<size_t>(safeBlock), 0.0);

    workBuf.setSize(2, safeBlock);
    insertDryBuf.setSize(2, safeBlock);
    chainDryBuf.setSize(2, safeBlock);
    outputBuf.setSize(2, safeBlock);
    listenOutBuf.setSize(2, safeBlock);
    for (auto& sb : sendOutBufs)
        sb.setSize(2, safeBlock);

    busMixFx.prepare(sr, safeBlock);
    fenderAmp.prepare(sr, safeBlock);
    eq.prepare(sr, safeBlock);
    compressor.prepare(sr, safeBlock);
    verb.prepare(sr, safeBlock);
    delay.prepare(sr, safeBlock);
    for (auto& ld : latencyInserts)
        ld.prepare(sr, safeBlock);

    dryChainLatencyLine.prepare();
    outputPdcLine.prepare();
    listenPdcLine.prepare();
    for (auto& sp : sendPdcLines)
        sp.prepare();

    faderGainSmoother.prepare(sr, 10.0f);
    muteSmoother.prepare(sr, 10.0f);
    soloSmoother.prepare(sr, 10.0f);
    panLSmoother.prepare(sr, 10.0f);
    panRSmoother.prepare(sr, 10.0f);
    masterInsertWetSmoother.prepare(sr, 10.0f);
    for (auto& s : insertWetSmoothers)
        s.prepare(sr, 10.0f);
    for (auto& s : sendGainSmoothers)
        s.prepare(sr, 10.0f);

    resetDsp();
}

void MixerEngine::ChannelDspState::resetDsp() noexcept
{
    busMixFx.reset();
    fenderAmp.reset();
    eq.reset();
    compressor.reset();
    verb.reset();
    delay.reset();
    for (auto& ld : latencyInserts)
        ld.reset();

    dryChainLatencyLine.reset();
    outputPdcLine.reset();
    listenPdcLine.reset();
    for (auto& sp : sendPdcLines)
        sp.reset();

    faderGainSmoother.uninitialize();
    muteSmoother.uninitialize();
    soloSmoother.uninitialize();
    panLSmoother.uninitialize();
    panRSmoother.uninitialize();
    masterInsertWetSmoother.uninitialize();
    for (auto& s : insertWetSmoothers)
        s.uninitialize();
    for (auto& s : sendGainSmoothers)
        s.uninitialize();
    hasActiveOutput = false;
    hasActiveListen = false;
    sendHasAudio.fill(false);
}

void MixerEngine::ChannelDspState::clearSumming(int numSamples) noexcept
{
    const size_t n = std::min(static_cast<size_t>(std::max(0, numSamples)), sumInL.size());
    if (n > 0)
    {
        std::fill_n(sumInL.data(), n, 0.0);
        std::fill_n(sumInR.data(), n, 0.0);
    }
}

// =============================================================================
// MainDspState
// =============================================================================
void MixerEngine::MainDspState::prepare(double sr, int blockSize)
{
    const int safeBlock = std::max(64, blockSize);
    sumInL.assign(static_cast<size_t>(safeBlock), 0.0);
    sumInR.assign(static_cast<size_t>(safeBlock), 0.0);
    listenSumInL.assign(static_cast<size_t>(safeBlock), 0.0);
    listenSumInR.assign(static_cast<size_t>(safeBlock), 0.0);

    workBuf.setSize(2, safeBlock);
    insertDryBuf.setSize(2, safeBlock);
    listenWorkBuf.setSize(2, safeBlock);

    preAmp.prepare(sr, safeBlock);  postAmp.prepare(sr, safeBlock);
    preEq.prepare(sr, safeBlock);   postEq.prepare(sr, safeBlock);
    preComp.prepare(sr, safeBlock); postComp.prepare(sr, safeBlock);
    preVerb.prepare(sr, safeBlock); postVerb.prepare(sr, safeBlock);
    preDelay.prepare(sr, safeBlock); postDelay.prepare(sr, safeBlock);
    for (auto& ld : preLatencyInserts)  ld.prepare(sr, safeBlock);
    for (auto& ld : postLatencyInserts) ld.prepare(sr, safeBlock);
    masterLimiter.prepare(sr, safeBlock);

    mainGainSmoother.prepare(sr, 10.0f);
    mainMuteSmoother.prepare(sr, 10.0f);
    mainDimSmoother.prepare(sr, 10.0f);
    monoCheckSmoother.prepare(sr, 10.0f);
    listenGainSmoother.prepare(sr, 10.0f);
    for (auto& s : preInsertWetSmoothers)  s.prepare(sr, 10.0f);
    for (auto& s : postInsertWetSmoothers) s.prepare(sr, 10.0f);

    lufsMeter.prepare(sr);
    resetDsp();
}

void MixerEngine::MainDspState::resetDsp() noexcept
{
    preAmp.reset();  postAmp.reset();
    preEq.reset();   postEq.reset();
    preComp.reset(); postComp.reset();
    preVerb.reset(); postVerb.reset();
    preDelay.reset(); postDelay.reset();
    for (auto& ld : preLatencyInserts)  ld.reset();
    for (auto& ld : postLatencyInserts) ld.reset();
    masterLimiter.reset();

    mainGainSmoother.uninitialize();
    mainMuteSmoother.uninitialize();
    mainDimSmoother.uninitialize();
    monoCheckSmoother.uninitialize();
    listenGainSmoother.uninitialize();
    for (auto& s : preInsertWetSmoothers)  s.uninitialize();
    for (auto& s : postInsertWetSmoothers) s.uninitialize();

    mainMeter.resetAll();
    listenMeter.resetAll();
    lufsMeter.reset();
}

void MixerEngine::MainDspState::clearSumming(int numSamples) noexcept
{
    const size_t n = std::min(static_cast<size_t>(std::max(0, numSamples)), sumInL.size());
    if (n > 0)
    {
        std::fill_n(sumInL.data(), n, 0.0);
        std::fill_n(sumInR.data(), n, 0.0);
        std::fill_n(listenSumInL.data(), n, 0.0);
        std::fill_n(listenSumInR.data(), n, 0.0);
    }
}

// =============================================================================
// MixerEngine
// =============================================================================
MixerEngine::MixerEngine()
{
    prepare(48000.0, 512);
}

void MixerEngine::prepare(double sr, int blockSize)
{
    sampleRate = std::max(8000.0, sr);
    maxBlockSize = std::max(64, blockSize);
    // ~35 ms peak release in audio thread so 60 fps UI (16.6 ms) never misses fast transients
    meterBlockDecay = std::exp(-static_cast<float>(maxBlockSize) / static_cast<float>(sampleRate * 0.035));

    mainState.prepare(sampleRate, maxBlockSize);
    for (auto& ch : channels)
        ch->prepare(sampleRate, maxBlockSize);
    for (auto& m : channelMeters)
        m.resetAll();
}

void MixerEngine::ensureChannelCapacity(size_t numChannels)
{
    while (channels.size() < numChannels)
    {
        auto ch = std::make_unique<ChannelDspState>();
        ch->prepare(sampleRate, maxBlockSize);
        channels.push_back(std::move(ch));
    }
    activeChannelCount.store(std::min(numChannels, kMaxMeterChannels), std::memory_order_release);
}

void MixerEngine::resetAllDsp() noexcept
{
    mainState.resetDsp();
    for (auto& ch : channels)
        ch->resetDsp();
    for (auto& m : channelMeters)
        m.resetAll();
}

int MixerEngine::computeTrackInsertLatencySamples(const Track& track, const PluginHost& pluginHost)
{
    if (track.type == TrackType::Vca)
        return 0;

    int totalLat = 0;
    for (const auto& dev : track.devices)
    {
        if (dev.type == DeviceType::LatencyDelay)
        {
            const int lat = std::clamp(static_cast<int>(std::llround(dev.getParam("latencySamples", 256.0f))),
                                       0, LatencyDelayProcessor::kMaxLatencySamples);
            totalLat += lat;
        }
        else if (dev.type == DeviceType::Vst3Plugin && dev.id.isNotEmpty())
        {
            totalLat += pluginHost.getInstanceLatencySamples(dev.id);
        }
    }
    return totalLat;
}

void MixerEngine::rebuildPlan(const Project& project, const PluginHost& pluginHost)
{
    ensureChannelCapacity(project.tracks.size());

    std::vector<int> latencies(project.tracks.size(), 0);
    for (size_t i = 0; i < project.tracks.size(); ++i)
    {
        const auto& tr = project.tracks[i];
        latencies[i] = computeTrackInsertLatencySamples(tr, pluginHost);

        auto& ch = *channels[i];
        if (ch.boundTrackId != tr.id)
        {
            ch.boundTrackId = tr.id;
            ch.resetDsp();
            if (i < kMaxMeterChannels)
                channelMeters[i].resetAll();
        }

        // Pre-resolve existing VST3 plugin instances off-RT so processBlock takes ZERO locks!
        for (int k = 0; k < kMaxInsertsPerChannel; ++k)
            ch.resolvedVst3[static_cast<size_t>(k)].reset();
        const int numDev = std::min(static_cast<int>(tr.devices.size()), kMaxInsertsPerChannel);
        for (int k = 0; k < numDev; ++k)
        {
            if (tr.devices[static_cast<size_t>(k)].type == DeviceType::Vst3Plugin)
                ch.resolvedVst3[static_cast<size_t>(k)] = pluginHost.findExistingInstance(tr.devices[static_cast<size_t>(k)].id);
        }
    }

    // Pre-resolve Main pre- and post-fader VST3 plugins off-RT
    for (int k = 0; k < kMaxInsertsPerChannel; ++k)
    {
        mainState.preResolvedVst3[static_cast<size_t>(k)].reset();
        mainState.postResolvedVst3[static_cast<size_t>(k)].reset();
    }
    for (int k = 0; k < std::min(static_cast<int>(project.mainChannel.preFaderInserts.size()), kMaxInsertsPerChannel); ++k)
    {
        const auto& dev = project.mainChannel.preFaderInserts[static_cast<size_t>(k)];
        if (dev.type == DeviceType::Vst3Plugin)
            mainState.preResolvedVst3[static_cast<size_t>(k)] = pluginHost.findExistingInstance(dev.id);
    }
    for (int k = 0; k < std::min(static_cast<int>(project.mainChannel.postFaderInserts.size()), kMaxInsertsPerChannel); ++k)
    {
        const auto& dev = project.mainChannel.postFaderInserts[static_cast<size_t>(k)];
        if (dev.type == DeviceType::Vst3Plugin)
            mainState.postResolvedVst3[static_cast<size_t>(k)] = pluginHost.findExistingInstance(dev.id);
    }

    activePlan = MixerRoutingGraph::buildPlan(project, latencies);
}

// =============================================================================
// Click-Free Smoothed Insert Chain Execution
// =============================================================================
void MixerEngine::processInsertChain(
    juce::AudioBuffer<float>& buf,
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
    bool skipInstruments) noexcept
{
    const int numSamples = buf.getNumSamples();
    const int numDev = std::min(static_cast<int>(devices.size()), kMaxInsertsPerChannel);
    int latSlot = 0;

    for (int k = 0; k < numDev; ++k)
    {
        const auto& dev = devices[static_cast<size_t>(k)];
        if (skipInstruments && (dev.type == DeviceType::PolySynth || dev.type == DeviceType::DrumRack))
            continue;

        // LatencyDelay is a transparent fixed-sample PDC utility; always keeps exact latency alignment
        if (dev.type == DeviceType::LatencyDelay)
        {
            if (latSlot < kMaxLatencyInsertsPerChannel)
            {
                const int lat = std::clamp(static_cast<int>(std::llround(dev.getParam("latencySamples", 256.0f))),
                                           0, LatencyDelayProcessor::kMaxLatencySamples);
                latencyInserts[static_cast<size_t>(latSlot++)].process(buf, lat);
            }
            continue;
        }

        auto& wetSm = wetSmoothers[static_cast<size_t>(k)];
        wetSm.setTarget(dev.bypassed ? 0.0f : 1.0f);

        // Fully bypassed and ramp finished -> exact zero-copy pass-through
        if (dev.bypassed && !wetSm.isSmoothing() && wetSm.getCurrent() <= 0.0f)
        {
            if (dev.type == DeviceType::StudioCompressor)
                comp.reset();
            continue;
        }

        const bool needCrossfade = wetSm.isSmoothing() || (wetSm.getCurrent() < 1.0f && wetSm.getCurrent() > 0.0f);
        if (needCrossfade)
        {
            dryScratch.copyFrom(0, 0, buf, 0, 0, numSamples);
            dryScratch.copyFrom(1, 0, buf, 1, 0, numSamples);
        }

        // Run effect with ignoreBypass=true while wet > 0 so smooth ramp-down crossfades live wet to dry with zero allocations!
        switch (dev.type)
        {
            case DeviceType::FenderAmp:
                amp.process(buf, dev, true);
                break;
            case DeviceType::ParametricEQ:
                eq.process(buf, dev, true);
                break;
            case DeviceType::StudioCompressor:
                comp.process(buf, dev, true);
                break;
            case DeviceType::StudioVerb:
                verb.process(buf, dev, true);
                break;
            case DeviceType::StereoDelay:
                delay.process(buf, dev, bpm, true);
                break;
            case DeviceType::Vst3Plugin:
            {
                if (const auto& inst = resolvedVst3[static_cast<size_t>(k)])
                {
                    juce::MidiBuffer emptyMidi;
                    inst->processBlock(buf, emptyMidi);
                }
                break;
            }
            case DeviceType::PolySynth:
            case DeviceType::DrumRack:
            case DeviceType::LatencyDelay:
                break;
        }

        if (needCrossfade)
        {
            float* wL = buf.getWritePointer(0);
            float* wR = buf.getWritePointer(1);
            const float* dL = dryScratch.getReadPointer(0);
            const float* dR = dryScratch.getReadPointer(1);
            for (int s = 0; s < numSamples; ++s)
            {
                const float w = wetSm.next();
                const float invW = 1.0f - w;
                wL[s] = dL[s] * invW + wL[s] * w;
                wR[s] = dR[s] * invW + wR[s] * w;
            }
        }
    }
}

// =============================================================================
// Single-Channel Full Signal Flow (Runs in Parallel Across CPU Cores!)
// Flow: input -> phaseInvert -> BusMixFX/Mono -> Inserts -> [PreMeter] ->
//       Pre-Fader Sends (+PDC) -> Fader + Mute + Solo + Pan -> [PostMeter] ->
//       Post-Fader Sends (+PDC, affected by Mute!) -> Output (+PDC) -> Listen (+PDC)
// =============================================================================
void MixerEngine::runChannelTask(void* ctx, int levelLocalIndex) noexcept
{
    auto* c = static_cast<ParallelLevelContext*>(ctx);
    const int trackIdx = (*c->levelTracks)[static_cast<size_t>(levelLocalIndex)];
    c->self->processSingleChannel(trackIdx, *c->project, c->curBeat, c->bpm, c->numSamples,
                                  c->sourceGenFn, c->sourceGenCtx);
}

void MixerEngine::processSingleChannel(int trackIndex,
                                       const Project& project,
                                       double curBeat,
                                       double bpm,
                                       int numSamples,
                                       SourceGeneratorFn sourceGenFn,
                                       void* sourceGenCtx) noexcept
{
    if (trackIndex < 0
        || trackIndex >= static_cast<int>(project.tracks.size())
        || trackIndex >= static_cast<int>(channels.size())
        || trackIndex >= static_cast<int>(activePlan.channels.size()))
    {
        return;
    }

    const auto& track = project.tracks[static_cast<size_t>(trackIndex)];
    const auto& chPlan = activePlan.channels[static_cast<size_t>(trackIndex)];
    auto& st = *channels[static_cast<size_t>(trackIndex)];

    st.hasActiveOutput = false;
    st.hasActiveListen = false;
    st.sendHasAudio.fill(false);

    // VCA channel produces no audio; keep meter clean at zero
    if (track.type == TrackType::Vca || chPlan.outputTrackIndex == -2)
    {
        if (static_cast<size_t>(trackIndex) < kMaxMeterChannels)
            channelMeters[static_cast<size_t>(trackIndex)].updateFromAudio(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, meterBlockDecay);
        return;
    }

    juce::AudioBuffer<float> workSlice(st.workBuf.getArrayOfWritePointers(), 2, numSamples);
    workSlice.clear();

    // 1. Input stage: narrow 64-bit double summing accumulator (upstream buses/sends) to 32-bit float
    float* wL = workSlice.getWritePointer(0);
    float* wR = workSlice.getWritePointer(1);
    const double* accL = st.sumInL.data();
    const double* accR = st.sumInR.data();
    for (int s = 0; s < numSamples; ++s)
    {
        wL[s] = static_cast<float>(accL[s]);
        wR[s] = static_cast<float>(accR[s]);
    }

    // Add track's own source audio (clips, live input / Aux input, synths/drum rack)
    if (sourceGenFn != nullptr)
        sourceGenFn(sourceGenCtx, trackIndex, workSlice, numSamples);

    // Phase Invert (polarity flip)
    if (track.phaseInvert)
    {
        for (int s = 0; s < numSamples; ++s)
        {
            wL[s] = -wL[s];
            wR[s] = -wR[s];
        }
    }

    // Bus Mix FX & Mono/Stereo switch (Bus channels)
    if (track.type == TrackType::Bus)
    {
        if (track.busMixFx != BusMixFxType::None)
            st.busMixFx.process(workSlice, track.busMixFx, track.busMixFxDrive);
        if (track.busMonoMode)
        {
            for (int s = 0; s < numSamples; ++s)
            {
                const float mono = 0.5f * (wL[s] + wR[s]);
                wL[s] = mono;
                wR[s] = mono;
            }
        }
    }

    // 2. Inserts chain with 10 ms smoothed master bypass & per-insert bypass
    st.masterInsertWetSmoother.setTarget(track.insertsBypassed ? 0.0f : 1.0f);
    const bool masterNeedXfade = st.masterInsertWetSmoother.isSmoothing()
        || (st.masterInsertWetSmoother.getCurrent() > 0.0f && st.masterInsertWetSmoother.getCurrent() < 1.0f);
    const bool masterFullyBypassed = track.insertsBypassed
        && !st.masterInsertWetSmoother.isSmoothing()
        && st.masterInsertWetSmoother.getCurrent() <= 0.0f;

    if (masterNeedXfade || masterFullyBypassed)
    {
        st.chainDryBuf.copyFrom(0, 0, workSlice, 0, 0, numSamples);
        st.chainDryBuf.copyFrom(1, 0, workSlice, 1, 0, numSamples);
        // Keep dry chain phase-aligned with channel's PDC latency so toggling bypass never clicks or shifts PDC!
        if (chPlan.ownLatencySamples > 0)
            st.dryChainLatencyLine.process(st.chainDryBuf.getWritePointer(0),
                                           st.chainDryBuf.getWritePointer(1),
                                           numSamples, chPlan.ownLatencySamples);
    }
    else if (chPlan.ownLatencySamples > 0)
    {
        // Keep dry latency line primed in background so instant toggle to bypass has zero gap
        st.chainDryBuf.copyFrom(0, 0, workSlice, 0, 0, numSamples);
        st.chainDryBuf.copyFrom(1, 0, workSlice, 1, 0, numSamples);
        st.dryChainLatencyLine.process(st.chainDryBuf.getWritePointer(0),
                                       st.chainDryBuf.getWritePointer(1),
                                       numSamples, chPlan.ownLatencySamples);
    }

    if (!masterFullyBypassed)
    {
        processInsertChain(workSlice, st.insertDryBuf, track.devices, st.insertWetSmoothers,
                           st.fenderAmp, st.eq, st.compressor, st.verb, st.delay,
                           st.latencyInserts, st.resolvedVst3, bpm, true);

        if (masterNeedXfade)
        {
            const float* dL = st.chainDryBuf.getReadPointer(0);
            const float* dR = st.chainDryBuf.getReadPointer(1);
            for (int s = 0; s < numSamples; ++s)
            {
                const float w = st.masterInsertWetSmoother.next();
                const float invW = 1.0f - w;
                wL[s] = dL[s] * invW + wL[s] * w;
                wR[s] = dR[s] * invW + wR[s] * w;
            }
        }
    }
    else
    {
        workSlice.copyFrom(0, 0, st.chainDryBuf, 0, 0, numSamples);
        workSlice.copyFrom(1, 0, st.chainDryBuf, 1, 0, numSamples);
    }

    // Pre-Fader Meter Tap (if selected in MixerSettings)
    if (project.mixerSettings.meterTapMode == MeterTapMode::PreFader
        && static_cast<size_t>(trackIndex) < kMaxMeterChannels)
    {
        float pkL = 0.0f, pkR = 0.0f, rL = 0.0f, rR = 0.0f;
        measureBlockLevels(wL, wR, numSamples, pkL, pkR, rL, rR);
        channelMeters[static_cast<size_t>(trackIndex)].updateFromAudio(
            pkL, pkR, rL, rR, st.compressor.getGainReductionDb(), meterBlockDecay);
    }

    // 3. Pre-Fader Sends (unaffected by channel fader or channel mute!)
    const int numSends = std::min(static_cast<int>(chPlan.sends.size()), kMaxSendsPerChannel);
    for (int k = 0; k < numSends; ++k)
    {
        const auto& snd = chPlan.sends[static_cast<size_t>(k)];
        if (!snd.preFader)
            continue;

        auto& sSm = st.sendGainSmoothers[static_cast<size_t>(k)];
        const float targetSendGain = snd.bypassed ? 0.0f : mixer_math::faderDbToLinear(snd.levelDb);
        sSm.setTarget(targetSendGain);

        if (targetSendGain <= 0.0f && !sSm.isSmoothing() && sSm.getCurrent() <= 0.0f)
            continue;

        float* sL = st.sendOutBufs[static_cast<size_t>(k)].getWritePointer(0);
        float* sR = st.sendOutBufs[static_cast<size_t>(k)].getWritePointer(1);
        if (sSm.isSmoothing())
        {
            for (int s = 0; s < numSamples; ++s)
            {
                const float g = sSm.next();
                sL[s] = wL[s] * g;
                sR[s] = wR[s] * g;
            }
        }
        else
        {
            const float g = sSm.getCurrent();
            for (int s = 0; s < numSamples; ++s)
            {
                sL[s] = wL[s] * g;
                sR[s] = wR[s] * g;
            }
        }

        st.sendPdcLines[static_cast<size_t>(k)].process(sL, sR, numSamples, snd.pdcDelaySamples);
        st.sendHasAudio[static_cast<size_t>(k)] = true;
    }

    // 4. Fader (+ VCA offset + Trim + Volume Automation) + Mute + Solo-Dim + Pan (all 10 ms smoothed!)
    float autoDb = 0.0f;
    if (track.volumeAutomation.enabled
        && track.automationMode != AutomationMode::Off)
    {
        const float norm = track.volumeAutomation.evaluateAt(curBeat, 0.78f);
        autoDb = (norm <= 0.01f) ? kFaderMinDb : (-48.0f + norm * 54.0f);
    }

    const float combinedDb = (track.volumeDb <= -120.0f || chPlan.vcaOffsetDb <= -120.0f || autoDb <= -120.0f)
        ? kFaderMinDb
        : (track.volumeDb + track.trimDb + chPlan.vcaOffsetDb + autoDb);
    const float targetFaderLin = mixer_math::faderDbToLinear(combinedDb);
    const float targetMuteLin = (track.muted || chPlan.vcaMuted) ? 0.0f : 1.0f;
    const float targetSoloLin = chPlan.soloScaleLinear;

    float targetPanL = 1.0f, targetPanR = 1.0f;
    mixer_math::computePanGains(track.pan, project.mixerSettings.panLaw, targetPanL, targetPanR);

    st.faderGainSmoother.setTarget(targetFaderLin);
    st.muteSmoother.setTarget(targetMuteLin);
    st.soloSmoother.setTarget(targetSoloLin);
    st.panLSmoother.setTarget(targetPanL);
    st.panRSmoother.setTarget(targetPanR);

    float* oL = st.outputBuf.getWritePointer(0);
    float* oR = st.outputBuf.getWritePointer(1);
    float* lL = st.listenOutBuf.getWritePointer(0);
    float* lR = st.listenOutBuf.getWritePointer(1);

    const bool anySmoothing = st.faderGainSmoother.isSmoothing()
        || st.muteSmoother.isSmoothing()
        || st.soloSmoother.isSmoothing()
        || st.panLSmoother.isSmoothing()
        || st.panRSmoother.isSmoothing();

    // Note: keep post-fader+mute+pan signal in workSlice (for post-fader sends targeting soloed FX!),
    // while outputBuf includes soloScaleLinear for Main/Bus routing!
    if (anySmoothing)
    {
        for (int s = 0; s < numSamples; ++s)
        {
            const float faderG = st.faderGainSmoother.next();
            const float muteG = st.muteSmoother.next();
            const float soloG = st.soloSmoother.next();
            const float pL = st.panLSmoother.next();
            const float pR = st.panRSmoother.next();

            const float postNoSoloL = wL[s] * faderG * muteG * pL;
            const float postNoSoloR = wR[s] * faderG * muteG * pR;
            wL[s] = postNoSoloL;
            wR[s] = postNoSoloR;
            oL[s] = postNoSoloL * soloG;
            oR[s] = postNoSoloR * soloG;
            if (chPlan.routeToListenBus)
            {
                lL[s] = postNoSoloL;
                lR[s] = postNoSoloR;
            }
        }
    }
    else
    {
        const float faderG = st.faderGainSmoother.getCurrent();
        const float muteG = st.muteSmoother.getCurrent();
        const float soloG = st.soloSmoother.getCurrent();
        const float pL = st.panLSmoother.getCurrent();
        const float pR = st.panRSmoother.getCurrent();

        const bool exactUnity = (std::abs(faderG - 1.0f) <= 1e-7f)
            && (std::abs(muteG - 1.0f) <= 1e-7f)
            && (std::abs(pL - 1.0f) <= 1e-7f)
            && (std::abs(pR - 1.0f) <= 1e-7f);

        if (exactUnity && std::abs(soloG - 1.0f) <= 1e-7f)
        {
            // Bit-identical unity pass-through!
            std::memcpy(oL, wL, static_cast<size_t>(numSamples) * sizeof(float));
            std::memcpy(oR, wR, static_cast<size_t>(numSamples) * sizeof(float));
            if (chPlan.routeToListenBus)
            {
                std::memcpy(lL, wL, static_cast<size_t>(numSamples) * sizeof(float));
                std::memcpy(lR, wR, static_cast<size_t>(numSamples) * sizeof(float));
            }
        }
        else
        {
            const float gNoSoloL = faderG * muteG * pL;
            const float gNoSoloR = faderG * muteG * pR;
            const float gOutL = gNoSoloL * soloG;
            const float gOutR = gNoSoloR * soloG;
            for (int s = 0; s < numSamples; ++s)
            {
                const float inL = wL[s];
                const float inR = wR[s];
                wL[s] = inL * gNoSoloL;
                wR[s] = inR * gNoSoloR;
                oL[s] = inL * gOutL;
                oR[s] = inR * gOutR;
                if (chPlan.routeToListenBus)
                {
                    lL[s] = wL[s];
                    lR[s] = wR[s];
                }
            }
        }
    }

    // Post-Fader Meter Tap (reflects fader + mute + solo + pan)
    if (project.mixerSettings.meterTapMode == MeterTapMode::PostFader
        && static_cast<size_t>(trackIndex) < kMaxMeterChannels)
    {
        float pkL = 0.0f, pkR = 0.0f, rL = 0.0f, rR = 0.0f;
        measureBlockLevels(oL, oR, numSamples, pkL, pkR, rL, rR);
        channelMeters[static_cast<size_t>(trackIndex)].updateFromAudio(
            pkL, pkR, rL, rR, st.compressor.getGainReductionDb(), meterBlockDecay);
    }

    // 5. Post-Fader Sends (affected by fader, pan, AND mute!)
    for (int k = 0; k < numSends; ++k)
    {
        const auto& snd = chPlan.sends[static_cast<size_t>(k)];
        if (snd.preFader)
            continue;

        auto& sSm = st.sendGainSmoothers[static_cast<size_t>(k)];
        const float targetSendGain = snd.bypassed ? 0.0f : mixer_math::faderDbToLinear(snd.levelDb);
        sSm.setTarget(targetSendGain);

        if (targetSendGain <= 0.0f && !sSm.isSmoothing() && sSm.getCurrent() <= 0.0f)
            continue;

        // If the send targets a directly soloed FX channel, feed post-fader-with-mute (ignoring track soloMute)
        // so soloing an FX channel plays the clean wet return! Otherwise use oL/oR (with soloScale).
        const float* srcL = snd.feedsSoloedTarget ? wL : oL;
        const float* srcR = snd.feedsSoloedTarget ? wR : oR;
        float* sL = st.sendOutBufs[static_cast<size_t>(k)].getWritePointer(0);
        float* sR = st.sendOutBufs[static_cast<size_t>(k)].getWritePointer(1);

        if (sSm.isSmoothing())
        {
            for (int s = 0; s < numSamples; ++s)
            {
                const float g = sSm.next();
                sL[s] = srcL[s] * g;
                sR[s] = srcR[s] * g;
            }
        }
        else
        {
            const float g = sSm.getCurrent();
            for (int s = 0; s < numSamples; ++s)
            {
                sL[s] = srcL[s] * g;
                sR[s] = srcR[s] * g;
            }
        }

        st.sendPdcLines[static_cast<size_t>(k)].process(sL, sR, numSamples, snd.pdcDelaySamples);
        st.sendHasAudio[static_cast<size_t>(k)] = true;
    }

    // 6. Output PDC alignment
    st.outputPdcLine.process(oL, oR, numSamples, chPlan.outputPdcDelaySamples);
    st.hasActiveOutput = true;

    // 7. Listen Bus PDC alignment (if Solo through Listen Bus is active for this channel)
    if (chPlan.routeToListenBus)
    {
        st.listenPdcLine.process(lL, lR, numSamples, chPlan.listenPdcDelaySamples);
        st.hasActiveListen = true;
    }
}

// =============================================================================
// Full DAG Multi-Core 64-Bit Summing Block Execution
// =============================================================================
int MixerEngine::processBlock(const Project& project,
                              double curBeat,
                              double bpm,
                              float* const* outputChannelData,
                              int numOutputChannels,
                              int numSamples,
                              SourceGeneratorFn sourceGenFn,
                              void* sourceGenCtx,
                              MetronomeFn metronomeFn,
                              void* metronomeCtx,
                              juce::AudioBuffer<float>* optionalListenOut) noexcept
{
    if (numSamples <= 0)
        return activePlan.mainArrivalLatencySamples;

    const int safeSamples = std::min(numSamples, maxBlockSize);
    const size_t numTracks = std::min(project.tracks.size(), std::min(channels.size(), activePlan.channels.size()));

    // Clear 64-bit summing buffers for all channels, Main, and Listen Bus
    for (size_t i = 0; i < numTracks; ++i)
        channels[i]->clearSumming(safeSamples);
    mainState.clearSumming(safeSamples);

    // Execute topological levels in DAG order:
    //   - Within each level, all channels are mutually independent and processed in parallel across cores.
    //   - At the end of each level, outputs & sends are summed deterministically in 64-bit double precision.
    for (const auto& level : activePlan.parallelLevels)
    {
        if (level.empty())
            continue;

        ParallelLevelContext ctx;
        ctx.self = this;
        ctx.project = &project;
        ctx.levelTracks = &level;
        ctx.curBeat = curBeat;
        ctx.bpm = bpm;
        ctx.numSamples = safeSamples;
        ctx.sourceGenFn = sourceGenFn;
        ctx.sourceGenCtx = sourceGenCtx;

        workerPool.executeLevel(static_cast<int>(level.size()), &MixerEngine::runChannelTask, &ctx);

        // Deterministic ordered 64-bit double accumulation into destination buses & Main
        auto accumulateTo = [&](int targetTrackIdx, const float* srcL, const float* srcR) noexcept {
            double* dstL = nullptr;
            double* dstR = nullptr;
            if (targetTrackIdx == -1)
            {
                dstL = mainState.sumInL.data();
                dstR = mainState.sumInR.data();
            }
            else if (targetTrackIdx >= 0 && static_cast<size_t>(targetTrackIdx) < numTracks)
            {
                dstL = channels[static_cast<size_t>(targetTrackIdx)]->sumInL.data();
                dstR = channels[static_cast<size_t>(targetTrackIdx)]->sumInR.data();
            }
            else
            {
                return;
            }
            for (int s = 0; s < safeSamples; ++s)
            {
                dstL[s] += static_cast<double>(srcL[s]);
                dstR[s] += static_cast<double>(srcR[s]);
            }
        };

        for (int trackIdx : level)
        {
            if (trackIdx < 0 || static_cast<size_t>(trackIdx) >= numTracks)
                continue;
            const auto& chPlan = activePlan.channels[static_cast<size_t>(trackIdx)];
            const auto& st = *channels[static_cast<size_t>(trackIdx)];

            if (st.hasActiveOutput && chPlan.outputTrackIndex != -2)
                accumulateTo(chPlan.outputTrackIndex, st.outputBuf.getReadPointer(0), st.outputBuf.getReadPointer(1));

            const int numSends = std::min(static_cast<int>(chPlan.sends.size()), kMaxSendsPerChannel);
            for (int k = 0; k < numSends; ++k)
            {
                if (st.sendHasAudio[static_cast<size_t>(k)])
                {
                    const auto& sb = st.sendOutBufs[static_cast<size_t>(k)];
                    accumulateTo(chPlan.sends[static_cast<size_t>(k)].targetTrackIndex,
                                 sb.getReadPointer(0), sb.getReadPointer(1));
                }
            }

            if (st.hasActiveListen)
            {
                const float* lL = st.listenOutBuf.getReadPointer(0);
                const float* lR = st.listenOutBuf.getReadPointer(1);
                double* dL = mainState.listenSumInL.data();
                double* dR = mainState.listenSumInR.data();
                for (int s = 0; s < safeSamples; ++s)
                {
                    dL[s] += static_cast<double>(lL[s]);
                    dR[s] += static_cast<double>(lR[s]);
                }
            }
        }
    }

    // -------------------------------------------------------------------------
    // Main Channel Processing:
    //   64-bit -> 32-bit -> Metronome -> Pre-Fader Inserts -> Main Fader/Mute/Dim ->
    //   Mono Check -> Post-Fader Inserts -> Master Limiter -> Peak/RMS/Clip + LUFS
    // -------------------------------------------------------------------------
    juce::AudioBuffer<float> mainSlice(mainState.workBuf.getArrayOfWritePointers(), 2, safeSamples);
    float* mL = mainSlice.getWritePointer(0);
    float* mR = mainSlice.getWritePointer(1);
    for (int s = 0; s < safeSamples; ++s)
    {
        mL[s] = static_cast<float>(mainState.sumInL[static_cast<size_t>(s)]);
        mR[s] = static_cast<float>(mainState.sumInR[static_cast<size_t>(s)]);
    }

    if (metronomeFn != nullptr)
        metronomeFn(metronomeCtx, mainSlice, safeSamples);

    // Main Pre-Fader Inserts
    if (!project.mainChannel.preFaderInserts.empty())
    {
        processInsertChain(mainSlice, mainState.insertDryBuf, project.mainChannel.preFaderInserts,
                           mainState.preInsertWetSmoothers, mainState.preAmp, mainState.preEq,
                           mainState.preComp, mainState.preVerb, mainState.preDelay,
                           mainState.preLatencyInserts, mainState.preResolvedVst3, bpm, false);
    }

    // Main Fader + Main Mute + Listen-Bus Dim + Mono Check (all 10 ms smoothed!)
    const float targetMainGain = mixer_math::faderDbToLinear(project.masterVolumeDb);
    const float targetMainMute = project.mainChannel.muted ? 0.0f : 1.0f;
    const bool listenSoloActive = project.listenBus.enabled && project.listenBus.soloThroughListenBus && activePlan.anySoloActive;
    const float targetMainDim = (listenSoloActive && project.listenBus.dimActive)
        ? mixer_math::faderDbToLinear(project.mixerSettings.dimSoloLevelDb)
        : 1.0f;
    const float targetMono = project.mainChannel.monoCheck ? 1.0f : 0.0f;

    mainState.mainGainSmoother.setTarget(targetMainGain);
    mainState.mainMuteSmoother.setTarget(targetMainMute);
    mainState.mainDimSmoother.setTarget(targetMainDim);
    mainState.monoCheckSmoother.setTarget(targetMono);

    const bool mainSmooth = mainState.mainGainSmoother.isSmoothing()
        || mainState.mainMuteSmoother.isSmoothing()
        || mainState.mainDimSmoother.isSmoothing()
        || mainState.monoCheckSmoother.isSmoothing();

    if (mainSmooth)
    {
        for (int s = 0; s < safeSamples; ++s)
        {
            const float g = mainState.mainGainSmoother.next()
                          * mainState.mainMuteSmoother.next()
                          * mainState.mainDimSmoother.next();
            const float mono = mainState.monoCheckSmoother.next();
            const float l = mL[s] * g;
            const float r = mR[s] * g;
            if (mono > 0.0f)
            {
                const float mid = 0.5f * (l + r);
                mL[s] = l * (1.0f - mono) + mid * mono;
                mR[s] = r * (1.0f - mono) + mid * mono;
            }
            else
            {
                mL[s] = l;
                mR[s] = r;
            }
        }
    }
    else
    {
        const float g = mainState.mainGainSmoother.getCurrent()
                      * mainState.mainMuteSmoother.getCurrent()
                      * mainState.mainDimSmoother.getCurrent();
        const float mono = mainState.monoCheckSmoother.getCurrent();
        if (std::abs(g - 1.0f) > 1e-7f || mono > 0.0f)
        {
            for (int s = 0; s < safeSamples; ++s)
            {
                const float l = mL[s] * g;
                const float r = mR[s] * g;
                if (mono >= 0.9999f)
                {
                    const float mid = 0.5f * (l + r);
                    mL[s] = mid;
                    mR[s] = mid;
                }
                else
                {
                    mL[s] = l;
                    mR[s] = r;
                }
            }
        }
    }

    // Main Post-Fader Inserts
    if (!project.mainChannel.postFaderInserts.empty())
    {
        processInsertChain(mainSlice, mainState.insertDryBuf, project.mainChannel.postFaderInserts,
                           mainState.postInsertWetSmoothers, mainState.postAmp, mainState.postEq,
                           mainState.postComp, mainState.postVerb, mainState.postDelay,
                           mainState.postLatencyInserts, mainState.postResolvedVst3, bpm, false);
    }

    // Master Brickwall Limiter
    mainState.masterLimiter.process(mainSlice, project.masterLimiterEnabled);

    // Measure Main Peak / RMS / Overload Clip + ITU-R BS.1770-4 K-Weighted LUFS
    {
        float pkL = 0.0f, pkR = 0.0f, rL = 0.0f, rR = 0.0f;
        for (int s = 0; s < safeSamples; ++s)
        {
            mL[s] = sanitizeSample(mL[s]);
            mR[s] = sanitizeSample(mR[s]);
        }
        measureBlockLevels(mL, mR, safeSamples, pkL, pkR, rL, rR);
        mainState.mainMeter.updateFromAudio(pkL, pkR, rL, rR,
                                            mainState.masterLimiter.getGainReductionDb(),
                                            meterBlockDecay);
        mainState.lufsMeter.processBlock(mL, mR, safeSamples);
    }

    // -------------------------------------------------------------------------
    // Listen Bus Processing (Separate Output for Solo Listening)
    // -------------------------------------------------------------------------
    juce::AudioBuffer<float> listenSlice(mainState.listenWorkBuf.getArrayOfWritePointers(), 2, safeSamples);
    float* lsL = listenSlice.getWritePointer(0);
    float* lsR = listenSlice.getWritePointer(1);
    if (project.listenBus.enabled)
    {
        mainState.listenGainSmoother.setTarget(mixer_math::faderDbToLinear(project.listenBus.volumeDb));
        for (int s = 0; s < safeSamples; ++s)
        {
            const float g = mainState.listenGainSmoother.next();
            lsL[s] = sanitizeSample(static_cast<float>(mainState.listenSumInL[static_cast<size_t>(s)]) * g);
            lsR[s] = sanitizeSample(static_cast<float>(mainState.listenSumInR[static_cast<size_t>(s)]) * g);
        }
        float lPkL = 0.0f, lPkR = 0.0f, lRL = 0.0f, lRR = 0.0f;
        measureBlockLevels(lsL, lsR, safeSamples, lPkL, lPkR, lRL, lRR);
        mainState.listenMeter.updateFromAudio(lPkL, lPkR, lRL, lRR, 0.0f, meterBlockDecay);
    }
    else
    {
        listenSlice.clear();
        mainState.listenMeter.updateFromAudio(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, meterBlockDecay);
    }

    if (optionalListenOut != nullptr && optionalListenOut->getNumChannels() >= 2 && optionalListenOut->getNumSamples() >= safeSamples)
    {
        optionalListenOut->copyFrom(0, 0, lsL, safeSamples);
        optionalListenOut->copyFrom(1, 0, lsR, safeSamples);
    }

    // Copy to hardware output buffers
    if (outputChannelData != nullptr && numOutputChannels > 0)
    {
        // On >= 4-channel audio interfaces: Out 1-2 = Main, Out 3-4 = Listen Bus.
        // On 2-channel interfaces when Solo through Listen Bus is active: monitor Listen Bus on Out 1-2
        // (unless caller explicitly provided optionalListenOut to inspect Listen Bus separately).
        const bool routeListenToStereoOut = listenSoloActive && numOutputChannels < 4 && optionalListenOut == nullptr;
        const float* outSrcL = routeListenToStereoOut ? lsL : mL;
        const float* outSrcR = routeListenToStereoOut ? lsR : mR;

        if (outputChannelData[0] != nullptr)
            std::memcpy(outputChannelData[0], outSrcL, static_cast<size_t>(safeSamples) * sizeof(float));
        if (numOutputChannels > 1 && outputChannelData[1] != nullptr)
            std::memcpy(outputChannelData[1], outSrcR, static_cast<size_t>(safeSamples) * sizeof(float));

        if (numOutputChannels >= 4 && project.listenBus.enabled)
        {
            if (outputChannelData[2] != nullptr)
                std::memcpy(outputChannelData[2], lsL, static_cast<size_t>(safeSamples) * sizeof(float));
            if (outputChannelData[3] != nullptr)
                std::memcpy(outputChannelData[3], lsR, static_cast<size_t>(safeSamples) * sizeof(float));
        }
    }

    return activePlan.mainArrivalLatencySamples;
}

// =============================================================================
// Lock-Free Meter Telemetry & Clip Reset
// =============================================================================
ChannelMeterReading MixerEngine::readChannelMeter(size_t index) const noexcept
{
    if (index >= kMaxMeterChannels)
        return {};
    return channelMeters[index].read();
}

MainMeterReading MixerEngine::readMainMeter() const noexcept
{
    const auto base = mainState.mainMeter.read();
    MainMeterReading r;
    r.peakL = base.peakL;
    r.peakR = base.peakR;
    r.rmsL = base.rmsL;
    r.rmsR = base.rmsR;
    r.limiterGrDb = base.compGrDb;
    r.clipL = base.clipL;
    r.clipR = base.clipR;
    r.lufsMomentary = mainState.lufsMeter.getMomentaryLufs();
    r.lufsShortTerm = mainState.lufsMeter.getShortTermLufs();
    r.lufsIntegrated = mainState.lufsMeter.getIntegratedLufs();
    return r;
}

ChannelMeterReading MixerEngine::readListenBusMeter() const noexcept
{
    return mainState.listenMeter.read();
}

void MixerEngine::resetChannelClip(size_t index) noexcept
{
    if (index < kMaxMeterChannels)
        channelMeters[index].resetClip();
}

void MixerEngine::resetMainClip() noexcept
{
    mainState.mainMeter.resetClip();
}

void MixerEngine::resetAllClips() noexcept
{
    mainState.mainMeter.resetClip();
    mainState.listenMeter.resetClip();
    for (auto& m : channelMeters)
        m.resetClip();
}

void MixerEngine::resetLufsMeter() noexcept
{
    mainState.lufsMeter.reset();
}

} // namespace sluga
