#include "warp/ClipWarpPlayer.h"
#include "warp/BeatsEngine.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sluga
{

namespace
{
constexpr double kHalfPi = 1.57079632679489661923;
constexpr double kTwoPi  = 6.28318530717958647692;

inline double wrapPositive(double value, double period) noexcept
{
    if (period <= 1e-9)
        return 0.0;
    double r = std::fmod(value, period);
    if (r < 0.0)
        r += period;
    if (period - r <= 1e-9 * std::max(1.0, period))
        r = 0.0;
    return r;
}
} // namespace

ClipWarpPlayer::ClipWarpPlayer()
{
    prepare(48000.0, 512, StretchQualityMode::RealTime);
}

void ClipWarpPlayer::prepare(double sr, int maxBlock, StretchQualityMode quality)
{
    outputSampleRate = std::clamp(std::isfinite(sr) ? sr : 48000.0, 8000.0, 384000.0);
    maxBlockSize = std::clamp(maxBlock, 16, 65536);
    qualityMode = quality;

    const int scratchLen = std::max(kScratchSamples, maxBlockSize * 4);
    engineOutL.assign(static_cast<size_t>(scratchLen), 0.0f);
    engineOutR.assign(static_cast<size_t>(scratchLen), 0.0f);
    cacheOutL.assign(static_cast<size_t>(scratchLen), 0.0f);
    cacheOutR.assign(static_cast<size_t>(scratchLen), 0.0f);
    primeDiscardL.assign(static_cast<size_t>(kScratchSamples), 0.0f);
    primeDiscardR.assign(static_cast<size_t>(kScratchSamples), 0.0f);

    cacheCrossfadeTotal = std::max(64, static_cast<int>(std::llround(outputSampleRate * 0.010)));

    // Re-prepare any already-allocated engines in slots
    for (auto& slot : slots)
    {
        if (slot.engine)
        {
            slot.engine->prepare(outputSampleRate, maxBlockSize, 2, qualityMode);
            slot.engineQuality = qualityMode;
            slot.engineSampleRate = outputSampleRate;
        }
    }

    resetPlaybackState();
}

void ClipWarpPlayer::publishConfig(const ClipWarpConfig& config)
{
    const int active = activeSlotIndex.load(std::memory_order_acquire);
    const int pending = pendingSlotIndex.load(std::memory_order_acquire);
    int writeIdx = 0;
    for (int i = 0; i < kNumSlots; ++i)
    {
        if (i != active && i != pending)
        {
            writeIdx = i;
            break;
        }
    }

    auto& slot = slots[static_cast<size_t>(writeIdx)];
    slot.config = config;
    slot.valid = (config.sourceBuffer != nullptr
                  && config.sourceBuffer->getNumChannels() > 0
                  && config.sourceBuffer->getNumSamples() > 0);

    const WarpMode desiredMode = config.params.getEffectiveMode();
    if (slot.valid && config.warpEnabled && config.tempoMode == TrackTempoMode::Timestretch)
    {
        const bool needsRebuild = !slot.engine
            || slot.engineMode != desiredMode
            || slot.engineQuality != qualityMode
            || std::abs(slot.engineSampleRate - outputSampleRate) > 1.0;

        if (needsRebuild)
        {
            slot.engine = createStretchEngine(desiredMode);
            slot.engineMode = desiredMode;
            slot.engineQuality = qualityMode;
            slot.engineSampleRate = outputSampleRate;
            if (slot.engine)
                slot.engine->prepare(outputSampleRate, maxBlockSize, 2, qualityMode);
        }

        if (slot.engine)
        {
            applyWarpParameters(*slot.engine, config.params, config.sourceBpm);
            if (slot.engine->getMode() == WarpMode::Beats)
            {
                auto& beats = static_cast<BeatsEngine&>(*slot.engine);
                if (!config.transientSamples.empty())
                    beats.setTransientMarkers(config.transientSamples);
                else
                    beats.clearTransientMarkers();
            }
        }
    }

    pendingSlotIndex.store(writeIdx, std::memory_order_release);
}

void ClipWarpPlayer::updateParametersLockFree(const WarpParameters& params,
                                              double sourceBpm,
                                              uint64_t updatedConfigHash) noexcept
{
    const int active = activeParamIndex.load(std::memory_order_acquire);
    const int pending = pendingParamIndex.load(std::memory_order_acquire);
    int writeIdx = 0;
    for (int i = 0; i < kNumSlots; ++i)
    {
        if (i != active && i != pending)
        {
            writeIdx = i;
            break;
        }
    }

    auto& slot = paramSlots[static_cast<size_t>(writeIdx)];
    slot.params = params;
    slot.sourceBpm = sourceBpm;
    slot.configHash = updatedConfigHash;
    pendingParamIndex.store(writeIdx, std::memory_order_release);
}

void ClipWarpPlayer::publishHqCacheBuffer(std::shared_ptr<const juce::AudioBuffer<float>> hqBuffer,
                                          double hqSampleRate,
                                          uint64_t matchingConfigHash)
{
    const int active = activeCacheIndex.load(std::memory_order_acquire);
    const int pending = pendingCacheIndex.load(std::memory_order_acquire);
    int writeIdx = 0;
    for (int i = 0; i < kNumSlots; ++i)
    {
        if (i != active && i != pending)
        {
            writeIdx = i;
            break;
        }
    }

    auto& slot = cacheSlots[static_cast<size_t>(writeIdx)];
    slot.buffer = std::move(hqBuffer);
    slot.sampleRate = hqSampleRate > 0.0 ? hqSampleRate : outputSampleRate;
    slot.configHash = matchingConfigHash;
    slot.valid = (slot.buffer != nullptr
                  && slot.buffer->getNumChannels() > 0
                  && slot.buffer->getNumSamples() > 0);
    pendingCacheIndex.store(writeIdx, std::memory_order_release);
}

void ClipWarpPlayer::clearHqCacheBuffer()
{
    publishHqCacheBuffer(nullptr, outputSampleRate, 0);
}

void ClipWarpPlayer::resetPlaybackState() noexcept
{
    streamingActive = false;
    lastRenderedBeat = -1.0;
    sourceFeedCursor = 0;
    smoothedTimeRatio = 1.0;
    lastOutL = 0.0f;
    lastOutR = 0.0f;
    microFadeArmed = false;
    microStepL = 0.0f;
    microStepR = 0.0f;
    microFadeRemaining = 0;
    cacheCrossfadeRemaining = 0;
    wasUsingHqCache = false;
    usingHqCacheAtomic.store(false, std::memory_order_relaxed);

    const int active = activeSlotIndex.load(std::memory_order_acquire);
    if (slots[static_cast<size_t>(active)].engine)
        slots[static_cast<size_t>(active)].engine->reset();
}

int ClipWarpPlayer::getReportedEngineLatencySamples() const noexcept
{
    return reportedLatencyAtomic.load(std::memory_order_relaxed);
}

uint64_t ClipWarpPlayer::getActiveConfigHash() const noexcept
{
    const int active = activeSlotIndex.load(std::memory_order_acquire);
    return slots[static_cast<size_t>(active)].config.configHash;
}

float ClipWarpPlayer::dbToLinearGain(float db) noexcept
{
    if (!std::isfinite(db) || db <= -59.5f)
        return 0.0f;
    return std::pow(10.0f, std::clamp(db, -60.0f, 24.0f) / 20.0f);
}

float ClipWarpPlayer::computeClipFadeGain(const ClipWarpConfig& cfg, double effLocalBeat) const noexcept
{
    float fade = 1.0f;
    if (cfg.fadeInBeats > 1e-4 && effLocalBeat < cfg.fadeInBeats)
        fade *= static_cast<float>(std::clamp(effLocalBeat / cfg.fadeInBeats, 0.0, 1.0));
    if (cfg.fadeOutBeats > 1e-4 && (cfg.lengthBeats - effLocalBeat) < cfg.fadeOutBeats)
        fade *= static_cast<float>(std::clamp((cfg.lengthBeats - effLocalBeat) / cfg.fadeOutBeats, 0.0, 1.0));
    return fade;
}

void ClipWarpPlayer::readSourceInterpolated(const juce::AudioBuffer<float>& src,
                                            double pos,
                                            float& outL,
                                            float& outR) const noexcept
{
    const int srcLen = src.getNumSamples();
    const int srcCh = src.getNumChannels();
    if (srcLen <= 0 || srcCh <= 0 || !std::isfinite(pos) || pos < 0.0 || pos >= static_cast<double>(srcLen))
    {
        outL = 0.0f;
        outR = 0.0f;
        return;
    }

    const double nearest = std::round(pos);
    if (std::abs(pos - nearest) < 1.0e-6)
    {
        const int idx = static_cast<int>(nearest);
        if (idx >= 0 && idx < srcLen)
        {
            outL = src.getSample(0, idx);
            outR = (srcCh > 1) ? src.getSample(1, idx) : outL;
            return;
        }
    }

    const int i1 = static_cast<int>(std::floor(pos));
    const float t = static_cast<float>(pos - static_cast<double>(i1));
    auto sampleAt = [&](int ch, int idx) noexcept -> float
    {
        if (idx < 0 || idx >= srcLen)
            return 0.0f;
        return src.getSample(ch, idx);
    };

    auto evalCubic = [&](int ch) noexcept -> float
    {
        const float y0 = sampleAt(ch, i1 - 1);
        const float y1 = sampleAt(ch, i1);
        const float y2 = sampleAt(ch, i1 + 1);
        const float y3 = sampleAt(ch, i1 + 2);
        const float c0 = y1;
        const float c1 = 0.5f * (y2 - y0);
        const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
        const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * t + c2) * t + c1) * t + c0;
    };

    outL = evalCubic(0);
    outR = (srcCh > 1) ? evalCubic(1) : outL;
}

void ClipWarpPlayer::consumePendingUpdates() noexcept
{
    const int nextSlot = pendingSlotIndex.exchange(-1, std::memory_order_acq_rel);
    if (nextSlot >= 0 && nextSlot < kNumSlots)
    {
        const int prevSlot = activeSlotIndex.load(std::memory_order_relaxed);
        const bool modeOrBufferChanged =
            slots[static_cast<size_t>(prevSlot)].engineMode != slots[static_cast<size_t>(nextSlot)].engineMode
            || slots[static_cast<size_t>(prevSlot)].config.sourceBuffer.get()
                   != slots[static_cast<size_t>(nextSlot)].config.sourceBuffer.get()
            || slots[static_cast<size_t>(prevSlot)].config.tempoMode
                   != slots[static_cast<size_t>(nextSlot)].config.tempoMode
            || slots[static_cast<size_t>(prevSlot)].config.warpEnabled
                   != slots[static_cast<size_t>(nextSlot)].config.warpEnabled;

        activeSlotIndex.store(nextSlot, std::memory_order_release);
        if (modeOrBufferChanged)
        {
            streamingActive = false;
            if (std::abs(lastOutL) > 1e-4f || std::abs(lastOutR) > 1e-4f)
            {
                microFadeArmed = true;
                microFadeRemaining = kMicroFadeSamples;
            }
        }
    }

    const int nextParam = pendingParamIndex.exchange(-1, std::memory_order_acq_rel);
    if (nextParam >= 0 && nextParam < kNumSlots)
    {
        activeParamIndex.store(nextParam, std::memory_order_release);
        auto& activeSlot = slots[static_cast<size_t>(activeSlotIndex.load(std::memory_order_relaxed))];
        const auto& pm = paramSlots[static_cast<size_t>(nextParam)];
        activeSlot.config.params = pm.params;
        activeSlot.config.sourceBpm = pm.sourceBpm;
        if (pm.configHash != 0)
            activeSlot.config.configHash = pm.configHash;
        if (activeSlot.engine)
            applyWarpParameters(*activeSlot.engine, pm.params, pm.sourceBpm);
    }

    const int nextCache = pendingCacheIndex.exchange(-1, std::memory_order_acq_rel);
    if (nextCache >= 0 && nextCache < kNumSlots)
        activeCacheIndex.store(nextCache, std::memory_order_release);
}

void ClipWarpPlayer::primeStretchEngineAt(SnapshotSlot& slot, int64_t targetSourceSample, double initialRatio) noexcept
{
    if (!slot.engine || !slot.config.sourceBuffer)
        return;

    const auto& src = *slot.config.sourceBuffer;
    const int64_t srcLen = static_cast<int64_t>(src.getNumSamples());
    const int srcCh = src.getNumChannels();
    if (srcLen <= 0 || srcCh <= 0)
        return;

    const double safeRatio = std::isfinite(initialRatio)
        ? std::clamp(initialRatio, kMinStretchTimeRatio, kMaxStretchTimeRatio)
        : 1.0;

    sourceFeedCursor = std::clamp<int64_t>(targetSourceSample, 0, srcLen);
    smoothedTimeRatio = safeRatio;

    slot.engine->seek(sourceFeedCursor);
    slot.engine->setTimeRatio(safeRatio);

    if (slot.engine->isBypassActive())
        return;

    // Pre-roll lookahead samples off the already-in-memory source buffer so output sample 0 aligns
    // to targetSourceSample with < 1 ms grid error (zero startup silence offset on timeline clips).
    const int latency = slot.engine->getLatency();
    if (latency <= 0 || slot.engine->getMode() == WarpMode::Complex || slot.engine->getMode() == WarpMode::ComplexPro)
    {
        // Note: SpectralEngine (R3) already handles its own start-pad/start-delay alignment internally.
        return;
    }

    int64_t toPrime = std::min<int64_t>(latency, std::max<int64_t>(0, srcLen - sourceFeedCursor));
    float* discardPtrs[2] = { primeDiscardL.data(), primeDiscardR.data() };
    int guard = 0;
    while (toPrime > 0 && sourceFeedCursor < srcLen && guard < 16)
    {
        ++guard;
        const int chunk = static_cast<int>(std::min<int64_t>({ toPrime, static_cast<int64_t>(kScratchSamples / 2), srcLen - sourceFeedCursor }));
        if (chunk <= 0)
            break;
        const float* inPtrs[2] = {
            src.getReadPointer(0) + sourceFeedCursor,
            src.getReadPointer(srcCh > 1 ? 1 : 0) + sourceFeedCursor
        };
        int consumed = 0;
        const int got = slot.engine->process(inPtrs, chunk, discardPtrs, 0, &consumed);
        (void)got;
        if (consumed <= 0)
            break;
        sourceFeedCursor = std::min(srcLen, sourceFeedCursor + consumed);
        toPrime -= consumed;
    }
}

bool ClipWarpPlayer::renderUnstretchedTimeline(const ClipWarpConfig& cfg,
                                               float* dstL,
                                               float* dstR,
                                               int numSamples,
                                               double blockStartBeat,
                                               const TempoMap& tempoMap,
                                               bool dontFollowMode) noexcept
{
    if (!cfg.sourceBuffer || cfg.muted || dstL == nullptr || dstR == nullptr || numSamples <= 0)
        return false;

    const auto& src = *cfg.sourceBuffer;
    const int srcLen = src.getNumSamples();
    if (srcLen <= 0 || src.getNumChannels() <= 0 || cfg.sourceSampleRate <= 0.0)
        return false;

    reportedLatencyAtomic.store(0, std::memory_order_relaxed);
    usingHqCacheAtomic.store(false, std::memory_order_relaxed);

    const double blockStartSec = tempoMap.beatToSeconds(blockStartBeat);
    const double clipStartSec = dontFollowMode
        ? cfg.startTimeSeconds
        : tempoMap.beatToSeconds(cfg.startBeat);

    const double clipDurationSec = static_cast<double>(srcLen) / cfg.sourceSampleRate;
    const double loopDurSec = (cfg.looping && cfg.loopLengthBeats > 0.05)
        ? std::min(clipDurationSec, cfg.loopLengthBeats * 60.0 / std::clamp(cfg.sourceBpm, kMinProjectBpm, kMaxProjectBpm))
        : clipDurationSec;
    const double clipTotalSec = cfg.looping
        ? (cfg.lengthBeats * 60.0 / std::clamp(cfg.sourceBpm, kMinProjectBpm, kMaxProjectBpm))
        : clipDurationSec;

    const double blockEndSec = blockStartSec + static_cast<double>(numSamples) / outputSampleRate;
    if (blockEndSec <= clipStartSec || blockStartSec >= clipStartSec + clipTotalSec)
        return false;

    const float clipGain = dbToLinearGain(cfg.gainDb);
    const double invOutSr = 1.0 / outputSampleRate;
    bool wroteAny = false;

    for (int s = 0; s < numSamples; ++s)
    {
        const double tSec = blockStartSec + static_cast<double>(s) * invOutSr;
        const double localSec = tSec - clipStartSec;
        if (localSec < 0.0 || localSec >= clipTotalSec)
            continue;

        const double effSec = (cfg.looping && loopDurSec > 1e-4)
            ? wrapPositive(localSec, loopDurSec)
            : localSec;
        const double srcPos = effSec * cfg.sourceSampleRate;
        if (srcPos < 0.0 || srcPos >= static_cast<double>(srcLen))
            continue;

        float sL = 0.0f;
        float sR = 0.0f;
        readSourceInterpolated(src, srcPos, sL, sR);

        const double effBeatApprox = effSec * (cfg.sourceBpm / 60.0);
        const float g = clipGain * computeClipFadeGain(cfg, effBeatApprox);
        const float outL = std::isfinite(sL) ? (sL * g) : 0.0f;
        const float outR = std::isfinite(sR) ? (sR * g) : 0.0f;
        dstL[s] += outL;
        dstR[s] += outR;
        lastOutL = outL;
        lastOutR = outR;
        wroteAny = true;
    }

    return wroteAny;
}

bool ClipWarpPlayer::renderTimestretched(SnapshotSlot& slot,
                                         float* dstL,
                                         float* dstR,
                                         int numSamples,
                                         double blockStartBeat,
                                         const TempoMap& tempoMap,
                                         bool transportWrappedLoop,
                                         int splitDepth) noexcept
{
    const auto& cfg = slot.config;
    if (!cfg.sourceBuffer || !slot.engine || cfg.muted || dstL == nullptr || dstR == nullptr || numSamples <= 0)
        return false;

    const auto& src = *cfg.sourceBuffer;
    const int64_t srcLen = static_cast<int64_t>(src.getNumSamples());
    const int srcCh = src.getNumChannels();
    if (srcLen <= 0 || srcCh <= 0)
        return false;

    // Chunk arbitrary hardware buffer sizes safely into <= scratchCap slices so we never overflow or truncate!
    const int scratchCap = static_cast<int>(engineOutL.size());
    if (scratchCap <= 0)
        return false;
    if (numSamples > scratchCap && splitDepth < 8)
    {
        bool anyWritten = false;
        int offset = 0;
        const double startSec = tempoMap.beatToSeconds(blockStartBeat);
        while (offset < numSamples)
        {
            const int chunk = std::min(scratchCap, numSamples - offset);
            const double chunkBeat = (offset == 0)
                ? blockStartBeat
                : tempoMap.secondsToBeat(startSec + static_cast<double>(offset) / outputSampleRate);
            const bool wrote = renderTimestretched(slot,
                                                   dstL + offset,
                                                   dstR + offset,
                                                   chunk,
                                                   chunkBeat,
                                                   tempoMap,
                                                   (offset == 0) ? transportWrappedLoop : false,
                                                   splitDepth + 1);
            anyWritten = anyWritten || wrote;
            offset += chunk;
        }
        return anyWritten;
    }

    const double blockStartSec = tempoMap.beatToSeconds(blockStartBeat);
    const double blockEndSec = blockStartSec + static_cast<double>(numSamples) / outputSampleRate;
    const double blockEndBeat = tempoMap.secondsToBeat(blockEndSec);
    const double blockBeats = std::max(0.0, blockEndBeat - blockStartBeat);

    const double clipEndBeat = cfg.startBeat + cfg.lengthBeats;
    if (blockEndBeat <= cfg.startBeat || blockStartBeat >= clipEndBeat)
    {
        streamingActive = false;
        return false;
    }

    // Check if an HQ StretchCache buffer is ready for the exact current configHash
    const auto& cacheSlot = cacheSlots[static_cast<size_t>(activeCacheIndex.load(std::memory_order_acquire))];
    const bool hqReady = cacheSlot.valid && cacheSlot.buffer != nullptr
                      && cfg.configHash != 0 && cacheSlot.configHash == cfg.configHash;

    if (hqReady != wasUsingHqCache)
    {
        if (hqReady)
        {
            // RT -> HQ: smooth 10 ms equal-power crossfade if RT stream is already audible;
            // if starting cold with a warm HQ cache, start directly from HQ with zero RT overhead.
            cacheCrossfadeRemaining = streamingActive ? cacheCrossfadeTotal : 0;
        }
        else
        {
            // HQ -> RT (e.g. live slider edit invalidated cache): re-prime RT engine at current position
            // and apply transient-preserving de-click step cancellation from previous HQ output sample.
            cacheCrossfadeRemaining = 0;
            if (streamingActive)
            {
                streamingActive = false;
                if (std::abs(lastOutL) > 1e-4f || std::abs(lastOutR) > 1e-4f)
                {
                    microFadeArmed = true;
                    microFadeRemaining = kMicroFadeSamples;
                }
            }
        }
        wasUsingHqCache = hqReady;
    }
    usingHqCacheAtomic.store(hqReady, std::memory_order_relaxed);

    const int engineLatency = slot.engine->isBypassActive() ? 0 : slot.engine->getLatency();
    const int reportedLatency = (hqReady && cacheCrossfadeRemaining == 0) ? 0 : engineLatency;
    reportedLatencyAtomic.store(reportedLatency, std::memory_order_relaxed);

    // Determine active sample range inside [0 .. numSamples) overlapping [clip.startBeat, clipEndBeat)
    int startSample = 0;
    int endSample = numSamples;
    if (blockStartBeat < cfg.startBeat)
    {
        const double clipStartSec = tempoMap.beatToSeconds(cfg.startBeat);
        startSample = std::clamp(static_cast<int>(std::floor((clipStartSec - blockStartSec) * outputSampleRate)), 0, numSamples);
    }
    if (blockEndBeat > clipEndBeat)
    {
        const double clipEndSec = tempoMap.beatToSeconds(clipEndBeat);
        endSample = std::clamp(static_cast<int>(std::ceil((clipEndSec - blockStartSec) * outputSampleRate)), startSample, numSamples);
    }
    const int activeSamples = endSample - startSample;
    if (activeSamples <= 0)
        return false;

    const double activeStartSec = blockStartSec + static_cast<double>(startSample) / outputSampleRate;
    const double activeStartBeat = (startSample == 0) ? blockStartBeat : tempoMap.secondsToBeat(activeStartSec);
    const double activeEndSec = activeStartSec + static_cast<double>(activeSamples) / outputSampleRate;
    const double activeEndBeat = tempoMap.secondsToBeat(activeEndSec);

    const double rawLocalBeat = std::max(0.0, activeStartBeat - cfg.startBeat);
    const double loopLen = (cfg.looping && cfg.loopLengthBeats > 0.05) ? cfg.loopLengthBeats : cfg.lengthBeats;

    // Bounded sample-accurate sub-block splitting when a looping clip crosses a loop boundary mid-block.
    // Guarded by splitDepth < 6 and strict progress invariants so stack overflow is strictly impossible.
    bool snappedToLoopBoundary = false;
    if (cfg.looping && loopLen > 0.05 && splitDepth < 6)
    {
        const int64_t startLoopIdx = static_cast<int64_t>(std::floor((rawLocalBeat + 1e-9) / loopLen));
        const double nextLoopBeat = cfg.startBeat + static_cast<double>(startLoopIdx + 1) * loopLen;
        if (nextLoopBeat < activeEndBeat - 1e-9)
        {
            const double wrapSec = tempoMap.beatToSeconds(nextLoopBeat);
            const int splitOff = static_cast<int>(std::floor((wrapSec - activeStartSec) * outputSampleRate));
            if (splitOff > 0 && splitOff < activeSamples)
            {
                const int firstCount = startSample + splitOff;
                const int secondCount = activeSamples - splitOff;
                if (firstCount > 0 && firstCount < numSamples && secondCount > 0 && firstCount + secondCount <= numSamples)
                {
                    const bool p1 = renderTimestretched(slot, dstL, dstR, firstCount, blockStartBeat, tempoMap, transportWrappedLoop, splitDepth + 1);
                    const bool p2 = renderTimestretched(slot,
                                                        dstL + firstCount,
                                                        dstR + firstCount,
                                                        secondCount,
                                                        nextLoopBeat,
                                                        tempoMap,
                                                        true,
                                                        splitDepth + 1);
                    return p1 || p2;
                }
            }
            if (splitOff <= 0)
                snappedToLoopBoundary = true;
        }
    }

    const double activeMidSec = activeStartSec + 0.5 * static_cast<double>(activeSamples) / outputSampleRate;
    const double activeMidBeat = tempoMap.secondsToBeat(activeMidSec);
    const double effLocalBeat = snappedToLoopBoundary
        ? 0.0
        : (cfg.looping ? wrapPositive(rawLocalBeat, loopLen) : rawLocalBeat);

    // Detect clip loop boundary crossing, transport loop wrap, or playhead jump
    const double targetSrcDouble = cfg.warpMap.beatToSource(effLocalBeat);
    const int64_t targetSrcSample = std::clamp<int64_t>(
        std::isfinite(targetSrcDouble) ? static_cast<int64_t>(std::llround(targetSrcDouble)) : 0,
        0,
        srcLen);
    const double localProjBpm = tempoMap.bpmAtBeat(activeMidBeat);
    const double rawRatio = cfg.warpMap.localSampleRatioAtSource(targetSrcDouble, localProjBpm, outputSampleRate);
    const double baseTimeRatio = std::isfinite(rawRatio)
        ? std::clamp(rawRatio, kMinStretchTimeRatio, kMaxStretchTimeRatio)
        : 1.0;

    const bool playheadJumped = !streamingActive
        || transportWrappedLoop
        || snappedToLoopBoundary
        || (lastRenderedBeat >= 0.0 && std::abs(activeStartBeat - lastRenderedBeat) > std::max(0.05, blockBeats * 2.5));

    const bool wrappedInsideClip = cfg.looping && streamingActive
        && (effLocalBeat < wrapPositive(std::max(0.0, lastRenderedBeat - cfg.startBeat), loopLen) - 1e-4);

    // Render live RT engine unless we're fully settled on HQ cache (not crossfading)
    const bool needRtEngine = !hqReady || cacheCrossfadeRemaining > 0;
    const int renderCount = std::min(activeSamples, scratchCap);

    if (needRtEngine)
    {
        if (playheadJumped || wrappedInsideClip)
        {
            if (streamingActive && (std::abs(lastOutL) > 1e-4f || std::abs(lastOutR) > 1e-4f))
            {
                microFadeArmed = true;
                microFadeRemaining = kMicroFadeSamples;
            }
            primeStretchEngineAt(slot, targetSrcSample, baseTimeRatio);
            streamingActive = true;
        }
        else
        {
            // Gentle closed-loop drift correction against WarpMap across tempo ramps & segment boundaries
            const bool isSpectral = (slot.engineMode == WarpMode::Complex || slot.engineMode == WarpMode::ComplexPro);
            const double leadSamples = isSpectral
                ? (static_cast<double>(engineLatency) / std::max(0.25, baseTimeRatio))
                : static_cast<double>(engineLatency);
            const double expectedFeed = targetSrcDouble + leadSamples;
            const double feedErrSamples = expectedFeed - static_cast<double>(sourceFeedCursor);
            double correctedRatio = baseTimeRatio;
            if (std::isfinite(feedErrSamples) && std::abs(feedErrSamples) > 8.0 && std::abs(feedErrSamples) < outputSampleRate * 0.50)
            {
                // If feedCursor is behind target, speed up slightly (lower timeRatio); if ahead, slow slightly
                const double corr = std::clamp(1.0 - (feedErrSamples / (outputSampleRate * 0.25)), 0.96, 1.04);
                correctedRatio = std::clamp(baseTimeRatio * corr, kMinStretchTimeRatio, kMaxStretchTimeRatio);
            }
            else if (!std::isfinite(feedErrSamples) || std::abs(feedErrSamples) >= outputSampleRate * 0.50)
            {
                // Large divergence (e.g. abrupt WarpMap drag while playing): smooth seek resync
                if (std::abs(lastOutL) > 1e-4f || std::abs(lastOutR) > 1e-4f)
                {
                    microFadeArmed = true;
                    microFadeRemaining = kMicroFadeSamples;
                }
                primeStretchEngineAt(slot, targetSrcSample, baseTimeRatio);
            }

            if (qualityMode == StretchQualityMode::RealTime)
                smoothedTimeRatio += 0.25 * (correctedRatio - smoothedTimeRatio);
            else
                smoothedTimeRatio = correctedRatio;

            if (!std::isfinite(smoothedTimeRatio))
                smoothedTimeRatio = 1.0;

            slot.engine->setTimeRatio(std::clamp(smoothedTimeRatio, kMinStretchTimeRatio, kMaxStretchTimeRatio));
        }

        // Feed source audio into IStretchEngine until renderCount output frames are produced
        int produced = 0;
        int guard = 0;
        const int maxInputStep = std::max(64, maxBlockSize * 4);
        while (produced < renderCount && guard < 32)
        {
            ++guard;
            const int remainingOut = renderCount - produced;
            const int64_t remainingSrc = std::max<int64_t>(0, srcLen - sourceFeedCursor);
            float* outPtrs[2] = { engineOutL.data() + produced, engineOutR.data() + produced };

            if (remainingSrc > 0)
            {
                const int wantIn = std::max(16, slot.engine->getRequiredInputSamples(remainingOut));
                const int inChunk = static_cast<int>(std::min<int64_t>({
                    static_cast<int64_t>(wantIn),
                    remainingSrc,
                    static_cast<int64_t>(maxInputStep)
                }));
                const float* inPtrs[2] = {
                    src.getReadPointer(0) + sourceFeedCursor,
                    src.getReadPointer(srcCh > 1 ? 1 : 0) + sourceFeedCursor
                };
                int consumed = 0;
                const int got = slot.engine->process(inPtrs, inChunk, outPtrs, remainingOut, &consumed);
                sourceFeedCursor = std::clamp<int64_t>(sourceFeedCursor + std::max(0, consumed), 0, srcLen);
                produced = std::clamp(produced + std::max(0, got), 0, renderCount);

                if (consumed <= 0 && got <= 0)
                    break;
            }
            else
            {
                // Finite clip tail or last 1-2 samples before exact sub-block loop split: drain cleanly via flush()
                const int flushed = slot.engine->flush(outPtrs, remainingOut);
                produced = std::clamp(produced + std::max(0, flushed), 0, renderCount);
                if (flushed <= 0)
                {
                    if (produced < renderCount)
                    {
                        std::memset(engineOutL.data() + produced, 0, static_cast<size_t>(renderCount - produced) * sizeof(float));
                        std::memset(engineOutR.data() + produced, 0, static_cast<size_t>(renderCount - produced) * sizeof(float));
                    }
                    produced = renderCount;
                    break;
                }
            }
        }
        if (produced < renderCount)
        {
            std::memset(engineOutL.data() + produced, 0, static_cast<size_t>(renderCount - produced) * sizeof(float));
            std::memset(engineOutR.data() + produced, 0, static_cast<size_t>(renderCount - produced) * sizeof(float));
        }
    }

    // If HQ cache buffer is active, render sample-accurate frames from it
    if (hqReady && cacheSlot.buffer)
    {
        const auto& hqBuf = *cacheSlot.buffer;
        const double clipStartSec = tempoMap.beatToSeconds(cfg.startBeat);
        const double hqLoopSec = (cfg.looping && loopLen > 0.05)
            ? std::max(1e-4, tempoMap.beatToSeconds(cfg.startBeat + loopLen) - clipStartSec)
            : (static_cast<double>(hqBuf.getNumSamples()) / std::max(8000.0, cacheSlot.sampleRate));

        for (int i = 0; i < renderCount; ++i)
        {
            const double tSec = activeStartSec + static_cast<double>(i) / outputSampleRate;
            const double localSec = tSec - clipStartSec;
            const double effSec = cfg.looping ? wrapPositive(localSec, hqLoopSec) : localSec;
            const double hqPos = effSec * cacheSlot.sampleRate;
            readSourceInterpolated(hqBuf, hqPos, cacheOutL[static_cast<size_t>(i)], cacheOutR[static_cast<size_t>(i)]);
        }
    }

    // Mix into destination with clip gain, clip fades, micro-crossfade & RT->HQ equal-power crossfade
    const float clipGain = dbToLinearGain(cfg.gainDb);
    const double beatsPerSampleApprox = localProjBpm / (60.0 * outputSampleRate);

    for (int i = 0; i < renderCount; ++i)
    {
        float sL = 0.0f;
        float sR = 0.0f;

        if (hqReady)
        {
            if (cacheCrossfadeRemaining > 0)
            {
                const double t = 1.0 - static_cast<double>(cacheCrossfadeRemaining) / static_cast<double>(cacheCrossfadeTotal);
                const float gRt = static_cast<float>(std::cos(t * kHalfPi));
                const float gHq = static_cast<float>(std::sin(t * kHalfPi));
                sL = engineOutL[static_cast<size_t>(i)] * gRt + cacheOutL[static_cast<size_t>(i)] * gHq;
                sR = engineOutR[static_cast<size_t>(i)] * gRt + cacheOutR[static_cast<size_t>(i)] * gHq;
                --cacheCrossfadeRemaining;
            }
            else
            {
                sL = cacheOutL[static_cast<size_t>(i)];
                sR = cacheOutR[static_cast<size_t>(i)];
            }
        }
        else
        {
            sL = engineOutL[static_cast<size_t>(i)];
            sR = engineOutR[static_cast<size_t>(i)];
        }

        if (!std::isfinite(sL)) sL = 0.0f;
        if (!std::isfinite(sR)) sR = 0.0f;

        const double bLocal = rawLocalBeat + static_cast<double>(i) * beatsPerSampleApprox;
        const double effB = cfg.looping ? wrapPositive(bLocal, loopLen) : bLocal;
        const float g = clipGain * computeClipFadeGain(cfg, effB);
        float outL = sL * g;
        float outR = sR * g;

        if (microFadeRemaining > 0)
        {
            if (microFadeArmed)
            {
                microStepL = lastOutL - outL;
                microStepR = lastOutR - outR;
                microFadeArmed = false;
            }
            const double t = 1.0 - static_cast<double>(microFadeRemaining) / static_cast<double>(kMicroFadeSamples);
            const float env = static_cast<float>(0.5 * (1.0 + std::cos(t * 3.14159265358979323846)));
            outL += microStepL * env;
            outR += microStepR * env;
            --microFadeRemaining;
        }

        dstL[startSample + i] += outL;
        dstR[startSample + i] += outR;
        lastOutL = outL;
        lastOutR = outR;
    }

    streamingActive = true;
    lastRenderedBeat = tempoMap.secondsToBeat(activeStartSec + static_cast<double>(renderCount) / outputSampleRate);
    return true;
}

bool ClipWarpPlayer::renderBlock(float* dstL,
                                 float* dstR,
                                 int numSamples,
                                 double blockStartBeat,
                                 const TempoMap& tempoMap,
                                 bool transportWrappedLoop) noexcept
{
    if (dstL == nullptr || dstR == nullptr || numSamples <= 0)
        return false;

    consumePendingUpdates();

    auto& slot = slots[static_cast<size_t>(activeSlotIndex.load(std::memory_order_acquire))];
    if (!slot.valid || slot.config.muted || !slot.config.sourceBuffer)
        return false;

    const auto& cfg = slot.config;
    if (cfg.tempoMode == TrackTempoMode::DontFollow)
        return renderUnstretchedTimeline(cfg, dstL, dstR, numSamples, blockStartBeat, tempoMap, true);

    if (cfg.tempoMode == TrackTempoMode::Follow || !cfg.warpEnabled)
        return renderUnstretchedTimeline(cfg, dstL, dstR, numSamples, blockStartBeat, tempoMap, false);

    return renderTimestretched(slot, dstL, dstR, numSamples, blockStartBeat, tempoMap, transportWrappedLoop);
}

bool ClipWarpPlayer::renderScrubBlock(float* dstL,
                                      float* dstR,
                                      int numSamples,
                                      double scrubBeat,
                                      int scrubAgeSamples,
                                      int scrubDurationSamples) noexcept
{
    if (dstL == nullptr || dstR == nullptr || numSamples <= 0 || scrubDurationSamples <= 0)
        return false;

    consumePendingUpdates();

    const auto& slot = slots[static_cast<size_t>(activeSlotIndex.load(std::memory_order_acquire))];
    if (!slot.valid || slot.config.muted || !slot.config.sourceBuffer)
        return false;

    const auto& cfg = slot.config;
    const double localBeat = scrubBeat - cfg.startBeat;
    if (localBeat < 0.0 || localBeat >= cfg.lengthBeats)
        return false;

    const double effBeat = (cfg.looping && cfg.loopLengthBeats > 0.05)
        ? wrapPositive(localBeat, cfg.loopLengthBeats)
        : localBeat;
    const double baseSrcSample = cfg.warpEnabled
        ? cfg.warpMap.beatToSource(effBeat)
        : (effBeat * (60.0 / std::clamp(cfg.sourceBpm, kMinProjectBpm, kMaxProjectBpm)) * cfg.sourceSampleRate);

    const float clipGain = dbToLinearGain(cfg.gainDb) * 0.75f;
    const double rateRatio = cfg.sourceSampleRate / outputSampleRate;
    bool wroteAny = false;

    for (int i = 0; i < numSamples; ++i)
    {
        const int age = scrubAgeSamples + i;
        if (age < 0 || age >= scrubDurationSamples)
            continue;

        const float env = static_cast<float>(0.5 * (1.0 - std::cos(kTwoPi * static_cast<double>(age)
                                                                   / static_cast<double>(scrubDurationSamples))));
        const double srcPos = baseSrcSample + static_cast<double>(age) * rateRatio;
        float sL = 0.0f;
        float sR = 0.0f;
        readSourceInterpolated(*cfg.sourceBuffer, srcPos, sL, sR);
        dstL[i] += sL * env * clipGain;
        dstR[i] += sR * env * clipGain;
        wroteAny = true;
    }

    return wroteAny;
}

} // namespace sluga
