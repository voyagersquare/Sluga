#include "warp/BeatsEngine.h"

#include <algorithm>
#include <cmath>

namespace sluga
{

namespace
{
inline constexpr double kHalfPi = 1.57079632679489661923;

int nextPowerOfTwo(int v) noexcept
{
    int p = 1;
    while (p < v && p < (1 << 24))
        p <<= 1;
    return p;
}

double preserveDivisionBeats(BeatsPreserve mode) noexcept
{
    switch (mode)
    {
        case BeatsPreserve::Quarter:      return 1.0;
        case BeatsPreserve::Eighth:       return 0.5;
        case BeatsPreserve::Sixteenth:    return 0.25;
        case BeatsPreserve::ThirtySecond: return 0.125;
        case BeatsPreserve::Transients:
        default:                          return 0.0;
    }
}
} // namespace

BeatsEngine::BeatsEngine()
{
    onlineTransients.assign(static_cast<size_t>(kMaxOnlineTransients), 0);
    prepare(48000.0, 512, 2, StretchQualityMode::RealTime);
}

void BeatsEngine::prepare(double sr, int maxBlock, int channels, StretchQualityMode quality)
{
    sampleRate = std::clamp(std::isfinite(sr) ? sr : 48000.0, 8000.0, 384000.0);
    maxBlockSize = std::clamp(maxBlock, 16, 65536);
    numChannels = std::clamp(channels, 1, 2);
    qualityMode = quality;

    onlineLookaheadSamples = std::max(128, static_cast<int>(std::round(sampleRate * 0.012))); // 12 ms
    sliceCrossfadeSamples = std::max(32, static_cast<int>(std::round(sampleRate * 0.003)));   // 3 ms
    tailCrossfadeSamples = std::max(64, static_cast<int>(std::round(sampleRate * 0.008)));    // 8 ms
    minOnlineGapSamples = std::max<int64_t>(64, static_cast<int64_t>(std::round(sampleRate * 0.030)));

    fastAlpha = static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, sampleRate * 0.0012)));
    slowAlpha = static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, sampleRate * 0.035)));

    if (qualityMode == StretchQualityMode::HighQualityOffline)
    {
        smoothingCoeff = 1.0;
    }
    else
    {
        const double tau = std::max(1.0, sampleRate * 0.002);
        smoothingCoeff = 1.0 - std::exp(-1.0 / tau);
    }

    // Ring buffer holds ~2.5 seconds of audio so full drum slices can be looped/ping-ponged smoothly
    const int minCap = std::max(maxBlockSize * 8, static_cast<int>(std::ceil(sampleRate * 2.5))) + onlineLookaheadSamples * 4;
    ringCapacity = nextPowerOfTwo(minCap);
    ringMask = ringCapacity - 1;

    ringBuffers.assign(static_cast<size_t>(numChannels), std::vector<float>(static_cast<size_t>(ringCapacity), 0.0f));
    if (onlineTransients.size() != static_cast<size_t>(kMaxOnlineTransients))
        onlineTransients.assign(static_cast<size_t>(kMaxOnlineTransients), 0);

    reset();
}

void BeatsEngine::reset() noexcept
{
    for (auto& buf : ringBuffers)
        std::fill(buf.begin(), buf.end(), 0.0f);

    onlineTransientCount = 0;
    onlineTransientWriteIdx = 0;
    hpPrevIn = 0.0f;
    hpPrevOut = 0.0f;
    fastEnv = 0.0f;
    slowEnv = 1e-5f;
    lastOnlineOnsetPos = -minOnlineGapSamples;

    ringWritePos = 0;
    virtualIndex = 0;
    virtualFrac = 0.0;
    currentSpeed = targetSpeed;

    primaryVoice = {};
    fadeOutVoice = {};
    xfadeRemaining = 0;
    xfadeTotal = 1;
    xfadePreserveIncomingAttack = false;
    lastTriggeredSliceStart = -1;
    currentExpectedNextBoundary = -1;

    flushing = false;
    flushEndInputPos = 0;
    logicalSourceCursor = 0;
    resetVirtualAnchor();
}

void BeatsEngine::seek(int64_t sourceSample) noexcept
{
    reset();
    logicalSourceCursor = std::max<int64_t>(0, sourceSample);
}

void BeatsEngine::setTimeRatio(double timeRatio) noexcept
{
    const double safeRatio = std::isfinite(timeRatio)
        ? std::clamp(timeRatio, kMinStretchTimeRatio, kMaxStretchTimeRatio)
        : 1.0;

    targetTimeRatio = safeRatio;
    targetSpeed = 1.0 / safeRatio;

    if (qualityMode == StretchQualityMode::HighQualityOffline || ringWritePos == 0)
    {
        currentSpeed = targetSpeed;
        resetVirtualAnchor();
    }
}

void BeatsEngine::setPitchSemitones(double semitones) noexcept
{
    pitchSemitones = std::isfinite(semitones)
        ? std::clamp(semitones, kMinPitchSemitones, kMaxPitchSemitones)
        : 0.0;
    pitchReadRate = std::pow(2.0, pitchSemitones / 12.0);
}

void BeatsEngine::setFormant(float, float) noexcept
{
    // Beats mode preserves transient waveforms in the time domain; formant parameter is not applicable.
}

void BeatsEngine::setBeatsParameters(BeatsPreserve preserve, BeatsLoopMode loop, float env0to100) noexcept
{
    preserveMode = preserve;
    loopMode = loop;
    envelopePercent = std::isfinite(env0to100) ? std::clamp(env0to100, 0.0f, 100.0f) : 100.0f;
}

void BeatsEngine::setSourceTempoBpm(double bpm) noexcept
{
    sourceTempoBpm = (std::isfinite(bpm) && bpm > 0.0)
        ? std::clamp(bpm, kMinProjectBpm, kMaxProjectBpm)
        : 120.0;
}

void BeatsEngine::setTransientMarkers(const std::vector<int64_t>& transientSamples)
{
    externalTransients = transientSamples;
    std::sort(externalTransients.begin(), externalTransients.end());
    externalTransients.erase(std::unique(externalTransients.begin(), externalTransients.end()), externalTransients.end());
    useExternalTransients = !externalTransients.empty();
}

void BeatsEngine::clearTransientMarkers()
{
    externalTransients.clear();
    useExternalTransients = false;
}

int BeatsEngine::getLatency() const noexcept
{
    return onlineLookaheadSamples;
}

int BeatsEngine::getRequiredInputSamples(int desiredOutputSamples) const noexcept
{
    if (desiredOutputSamples <= 0)
        return 0;
    return static_cast<int>(std::ceil(static_cast<double>(desiredOutputSamples) * std::max(targetSpeed, 1.0))) + 4;
}

bool BeatsEngine::isBypassActive() const noexcept
{
    return std::abs(targetTimeRatio - 1.0) < 1e-9
        && std::abs(currentSpeed - 1.0) < 1e-9
        && std::abs(pitchSemitones) < 1e-9
        && envelopePercent >= 99.95f
        && virtualFrac < 1e-12;
}

void BeatsEngine::resetVirtualAnchor() noexcept
{
    anchorVirtualIndex = virtualIndex;
    anchorVirtualFrac = virtualFrac;
    anchorOutSamples = 0;
    anchorSpeed = currentSpeed;
}

void BeatsEngine::advanceVirtualCursor() noexcept
{
    if (std::abs(currentSpeed - targetSpeed) > 1e-12)
    {
        currentSpeed += smoothingCoeff * (targetSpeed - currentSpeed);
        if (std::abs(currentSpeed - targetSpeed) <= 1e-12)
            currentSpeed = targetSpeed;

        const double nextFrac = virtualFrac + currentSpeed;
        const int64_t whole = static_cast<int64_t>(std::floor(nextFrac));
        virtualIndex += whole;
        virtualFrac = nextFrac - static_cast<double>(whole);
        resetVirtualAnchor();
    }
    else
    {
        if (std::abs(anchorSpeed - currentSpeed) > 1e-15)
            resetVirtualAnchor();

        ++anchorOutSamples;
        const double totalDelta = anchorVirtualFrac + static_cast<double>(anchorOutSamples) * anchorSpeed;
        const int64_t whole = static_cast<int64_t>(std::floor(totalDelta));
        virtualIndex = anchorVirtualIndex + whole;
        virtualFrac = totalDelta - static_cast<double>(whole);
    }
}

void BeatsEngine::runOnlineTransientDetector(float monoSample, int64_t samplePos) noexcept
{
    // Mild first-order high-pass emphasis + fast/slow envelope onset detection
    const float hp = monoSample - 0.85f * hpPrevIn + 0.80f * hpPrevOut;
    hpPrevIn = monoSample;
    hpPrevOut = hp;

    const float mag = 0.5f * std::abs(monoSample) + 0.5f * std::abs(hp);
    fastEnv += fastAlpha * (mag - fastEnv);
    slowEnv += slowAlpha * (mag - slowEnv);

    const float ratio = fastEnv / std::max(slowEnv, 0.002f);
    if (fastEnv > 0.03f && ratio > 2.6f && (samplePos - lastOnlineOnsetPos) >= minOnlineGapSamples)
    {
        // Backtrack slightly (~1 ms) to catch the clean attack edge
        const int64_t onsetPos = std::max<int64_t>(0, samplePos - static_cast<int64_t>(sampleRate * 0.0008));
        lastOnlineOnsetPos = samplePos;
        onlineTransients[static_cast<size_t>(onlineTransientWriteIdx)] = onsetPos;
        onlineTransientWriteIdx = (onlineTransientWriteIdx + 1) % kMaxOnlineTransients;
        if (onlineTransientCount < kMaxOnlineTransients)
            ++onlineTransientCount;
    }
}

void BeatsEngine::pushOneInputFrame(const float* const* inputChannels, int idx) noexcept
{
    const size_t slot = static_cast<size_t>(ringWritePos & ringMask);
    float mono = 0.0f;
    for (int ch = 0; ch < numChannels; ++ch)
    {
        const float* src = (inputChannels != nullptr) ? inputChannels[ch] : nullptr;
        const float v = (src != nullptr) ? src[idx] : 0.0f;
        ringBuffers[static_cast<size_t>(ch)][slot] = v;
        mono += v;
    }
    mono /= static_cast<float>(numChannels);
    if (preserveMode == BeatsPreserve::Transients && !useExternalTransients)
        runOnlineTransientDetector(mono, ringWritePos);
    ++ringWritePos;
}

int64_t BeatsEngine::findNextBoundaryAfter(int64_t pos, int64_t maxKnownSample) const noexcept
{
    if (preserveMode != BeatsPreserve::Transients)
    {
        const double divBeats = preserveDivisionBeats(preserveMode);
        const double sliceLen = std::max(64.0, (60.0 / sourceTempoBpm) * divBeats * sampleRate);
        const int64_t nextGridIndex = static_cast<int64_t>(std::floor(static_cast<double>(pos) / sliceLen)) + 1;
        return std::max<int64_t>(pos + 16, static_cast<int64_t>(std::llround(static_cast<double>(nextGridIndex) * sliceLen)));
    }

    if (useExternalTransients)
    {
        auto it = std::upper_bound(externalTransients.begin(), externalTransients.end(), pos);
        if (it != externalTransients.end())
            return *it;
        return flushing ? flushEndInputPos : -1;
    }

    // Scan online circular list for smallest transient > pos
    int64_t best = -1;
    const int count = onlineTransientCount;
    for (int i = 0; i < count; ++i)
    {
        const int64_t ts = onlineTransients[static_cast<size_t>(i)];
        if (ts > pos && (best < 0 || ts < best))
            best = ts;
    }
    if (best > pos)
        return best;

    return flushing ? flushEndInputPos : (maxKnownSample > pos ? -1 : -1);
}

void BeatsEngine::updateCurrentSliceEnd(int64_t maxKnownSample) noexcept
{
    if (!primaryVoice.active)
        return;

    const int64_t nextB = findNextBoundaryAfter(static_cast<int64_t>(primaryVoice.sliceStart), maxKnownSample);
    if (nextB > static_cast<int64_t>(primaryVoice.sliceStart) + 16)
    {
        currentExpectedNextBoundary = nextB;
        primaryVoice.sliceEnd = static_cast<double>(nextB);
        const double sliceLen = primaryVoice.sliceEnd - primaryVoice.sliceStart;
        const double attackProtect = std::min(sliceLen * 0.35, sampleRate * 0.025);
        primaryVoice.tailLoopStart = primaryVoice.sliceStart + attackProtect;
        primaryVoice.tailLoopEnd = primaryVoice.sliceEnd;
    }
}

void BeatsEngine::triggerSliceAt(int64_t sliceStartSample, int64_t maxKnownSample, bool isFirstSlice) noexcept
{
    // Outgoing slice already faded cleanly to 0 during the pre-onset window leading up to sliceStartSample,
    // so stop fadeOutVoice to keep the incoming transient attack 100% pure and unmasked.
    fadeOutVoice.active = false;
    xfadeRemaining = 0;
    xfadePreserveIncomingAttack = false;

    primaryVoice = {};
    primaryVoice.active = true;
    primaryVoice.sliceStart = static_cast<double>(sliceStartSample);
    primaryVoice.readPos = static_cast<double>(sliceStartSample);
    primaryVoice.direction = 1;
    primaryVoice.samplesPlayed = 0;
    primaryVoice.inTailPhase = false;
    primaryVoice.gatedOff = false;

    // Tiny de-click fade-in (~0.25 ms) on slice starts other than sample 0 only if waveform starts off-zero
    if (!isFirstSlice)
    {
        const float firstVal = std::abs(readInterpolatedSample(0, primaryVoice.readPos));
        if (firstVal > 0.02f)
        {
            primaryVoice.fadeInTotal = std::max(6, static_cast<int>(std::round(sampleRate * 0.00025)));
            primaryVoice.fadeInRemaining = primaryVoice.fadeInTotal;
        }
    }

    lastTriggeredSliceStart = sliceStartSample;
    currentExpectedNextBoundary = -1;
    updateCurrentSliceEnd(maxKnownSample);
}

float BeatsEngine::readInterpolatedSample(int channel, double pos) const noexcept
{
    if (pos < 0.0 || !std::isfinite(pos) || ringWritePos <= 0 || ringCapacity <= 0
        || channel < 0 || channel >= static_cast<int>(ringBuffers.size()))
        return 0.0f;

    const int64_t i1 = static_cast<int64_t>(std::floor(pos));
    if (i1 < 0 || i1 >= ringWritePos)
        return 0.0f;

    const float frac = static_cast<float>(pos - static_cast<double>(i1));
    const auto& ring = ringBuffers[static_cast<size_t>(channel)];

    if (frac < 1e-6f)
        return ring[static_cast<size_t>(i1 & ringMask)];

    // 4-point cubic Hermite (Catmull-Rom) interpolation for clean pitch transposition & fractional reads
    const int64_t i0 = std::max<int64_t>(0, i1 - 1);
    const int64_t i2 = std::min<int64_t>(ringWritePos - 1, i1 + 1);
    const int64_t i3 = std::min<int64_t>(ringWritePos - 1, i1 + 2);

    const float y0 = ring[static_cast<size_t>(i0 & ringMask)];
    const float y1 = ring[static_cast<size_t>(i1 & ringMask)];
    const float y2 = ring[static_cast<size_t>(i2 & ringMask)];
    const float y3 = ring[static_cast<size_t>(i3 & ringMask)];

    const float c0 = y1;
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * frac + c2) * frac + c1) * frac + c0;
}

float BeatsEngine::computeEnvelopeGain(const SliceVoice& voice) const noexcept
{
    if (envelopePercent >= 99.95f)
        return 1.0f;

    const double envNorm = std::clamp(static_cast<double>(envelopePercent) / 100.0, 0.0, 1.0);
    const double sliceSrcLen = (voice.sliceEnd > voice.sliceStart + 16.0)
        ? (voice.sliceEnd - voice.sliceStart)
        : (sampleRate * 0.25);
    const double sliceOutLen = std::max(32.0, sliceSrcLen * targetTimeRatio);

    // Keep initial transient punch intact (~5 ms or 15% of slice), then apply smooth cosine decay
    const double holdSamples = std::min(sliceOutLen * 0.15, sampleRate * 0.005);
    const double played = static_cast<double>(voice.samplesPlayed);
    if (played <= holdSamples)
        return 1.0f;

    const double minDecay = sampleRate * 0.015;
    const double maxDecay = std::max(minDecay + 64.0, sliceOutLen * 1.05);
    const double decayLen = minDecay + std::pow(envNorm, 1.5) * (maxDecay - minDecay);
    const double t = (played - holdSamples) / decayLen;
    if (t >= 1.0)
        return 0.0f;
    return static_cast<float>(0.5 * (1.0 + std::cos(2.0 * kHalfPi * t)));
}

void BeatsEngine::renderOneOutputSample(float* const* outputChannels, int outIndex, int64_t maxKnownSample) noexcept
{
    // 1. Exact bit-identical bypass at 1.0x speed, 0 pitch shift, full envelope
    if (isBypassActive())
    {
        const size_t slot = static_cast<size_t>(virtualIndex & ringMask);
        for (int ch = 0; ch < numChannels; ++ch)
        {
            if (outputChannels != nullptr && outputChannels[ch] != nullptr)
                outputChannels[ch][outIndex] = (virtualIndex >= 0 && virtualIndex < ringWritePos)
                    ? ringBuffers[static_cast<size_t>(ch)][slot]
                    : 0.0f;
        }
        return;
    }

    // 2. Initialize first slice or check if virtualSrcPos crossed the next slice boundary
    if (!primaryVoice.active)
    {
        triggerSliceAt(virtualIndex, maxKnownSample, true);
    }
    else
    {
        updateCurrentSliceEnd(maxKnownSample);
        if (currentExpectedNextBoundary > lastTriggeredSliceStart && virtualIndex >= currentExpectedNextBoundary)
            triggerSliceAt(currentExpectedNextBoundary, maxKnownSample, false);
    }

    // 3. Handle tail looping / gating when primaryVoice reaches sliceEnd (or buffer horizon)
    if (primaryVoice.active && !primaryVoice.gatedOff)
    {
        double effectiveEnd = (primaryVoice.sliceEnd > primaryVoice.sliceStart + 16.0)
            ? primaryVoice.sliceEnd
            : static_cast<double>(std::max<int64_t>(0, maxKnownSample - 4));

        // Never read past available ring buffer samples
        const double maxReadable = static_cast<double>(std::max<int64_t>(0, ringWritePos - 2));
        if (effectiveEnd > maxReadable)
            effectiveEnd = maxReadable;

        const double sliceLen = std::max(0.0, effectiveEnd - primaryVoice.sliceStart);
        const double attackProtect = std::min(sliceLen * 0.35, sampleRate * 0.025);
        const double loopStart = primaryVoice.sliceStart + attackProtect;
        const double loopEnd = effectiveEnd;
        const double tailLen = std::max(0.0, loopEnd - loopStart);
        const int maxXfade = std::max(16, tailCrossfadeSamples);
        const int loopXfade = std::clamp(static_cast<int>(std::floor(tailLen * 0.35)), 16, maxXfade);

        const bool hitForwardEnd = (primaryVoice.direction > 0)
                                && (primaryVoice.sliceEnd > primaryVoice.sliceStart + 16.0 || primaryVoice.readPos >= maxReadable - 2.0)
                                && (primaryVoice.readPos >= loopEnd - static_cast<double>(loopXfade) * 0.5);
        const bool hitBackwardStart = (primaryVoice.direction < 0)
                                   && (primaryVoice.readPos <= loopStart + static_cast<double>(loopXfade) * 0.5);

        if (hitForwardEnd)
        {
            primaryVoice.inTailPhase = true;
            if (loopMode == BeatsLoopMode::Off || tailLen < 48.0)
            {
                if (primaryVoice.gateFadeRemaining <= 0)
                {
                    primaryVoice.gateFadeTotal = std::max(16, sliceCrossfadeSamples);
                    primaryVoice.gateFadeRemaining = primaryVoice.gateFadeTotal;
                }
            }
            else if (loopMode == BeatsLoopMode::Forward)
            {
                fadeOutVoice = primaryVoice;
                xfadeTotal = loopXfade;
                xfadeRemaining = xfadeTotal;
                xfadePreserveIncomingAttack = false;
                primaryVoice.readPos = loopStart;
                primaryVoice.direction = 1;
            }
            else // BackAndForth
            {
                fadeOutVoice = primaryVoice;
                xfadeTotal = loopXfade;
                xfadeRemaining = xfadeTotal;
                xfadePreserveIncomingAttack = false;
                primaryVoice.direction = -1;
                primaryVoice.readPos = std::max(loopStart, loopEnd - 1.0);
            }
        }
        else if (hitBackwardStart)
        {
            if (tailLen < 48.0)
            {
                primaryVoice.gatedOff = true;
            }
            else
            {
                fadeOutVoice = primaryVoice;
                xfadeTotal = loopXfade;
                xfadeRemaining = xfadeTotal;
                xfadePreserveIncomingAttack = false;
                primaryVoice.direction = 1;
                primaryVoice.readPos = loopStart;
            }
        }
    }

    // 4. Synthesize primaryVoice (+ equal-power crossfade with fadeOutVoice if active)
    float outSamples[2] = { 0.0f, 0.0f };

    float primaryGain = 1.0f;
    float fadeOutGain = 0.0f;
    if (xfadeRemaining > 0)
    {
        const double progress = 1.0 - static_cast<double>(xfadeRemaining) / static_cast<double>(std::max(1, xfadeTotal));
        primaryGain = xfadePreserveIncomingAttack ? 1.0f : static_cast<float>(std::sin(kHalfPi * progress));
        fadeOutGain = static_cast<float>(std::cos(kHalfPi * progress));
        --xfadeRemaining;
        if (xfadeRemaining == 0)
            fadeOutVoice.active = false;
    }

    // Pre-onset anti-bleed fade: smoothly ramp outgoing tail to 0 right before the upcoming slice boundary
    // so the next transient attack fires at 0.0 ms latency with zero bleeding tail and zero click!
    float preOnsetFade = 1.0f;
    if (currentExpectedNextBoundary > lastTriggeredSliceStart)
    {
        const double distToNextSrc = static_cast<double>(currentExpectedNextBoundary)
                                   - (static_cast<double>(virtualIndex) + virtualFrac);
        const double distToNextOut = distToNextSrc / std::max(0.25, currentSpeed);
        const double preFadeOutSamples = static_cast<double>(sliceCrossfadeSamples);
        if (distToNextOut >= 0.0 && distToNextOut < preFadeOutSamples)
            preOnsetFade = static_cast<float>(std::sin(kHalfPi * (distToNextOut / preFadeOutSamples)));
    }

    if (primaryVoice.active && !primaryVoice.gatedOff)
    {
        float gain = primaryGain * preOnsetFade * computeEnvelopeGain(primaryVoice);

        if (primaryVoice.fadeInRemaining > 0)
        {
            const float fi = 1.0f - static_cast<float>(primaryVoice.fadeInRemaining) / static_cast<float>(std::max(1, primaryVoice.fadeInTotal));
            gain *= fi;
            --primaryVoice.fadeInRemaining;
        }
        if (primaryVoice.gateFadeRemaining > 0)
        {
            const double p = static_cast<double>(primaryVoice.gateFadeRemaining) / static_cast<double>(std::max(1, primaryVoice.gateFadeTotal));
            gain *= static_cast<float>(std::sin(kHalfPi * p));
            --primaryVoice.gateFadeRemaining;
            if (primaryVoice.gateFadeRemaining == 0)
                primaryVoice.gatedOff = true;
        }

        for (int ch = 0; ch < numChannels; ++ch)
            outSamples[ch] += readInterpolatedSample(ch, primaryVoice.readPos) * gain;

        primaryVoice.readPos += static_cast<double>(primaryVoice.direction) * pitchReadRate;
        ++primaryVoice.samplesPlayed;
    }

    if (fadeOutVoice.active && fadeOutGain > 1e-6f)
    {
        const float gain = fadeOutGain * preOnsetFade * computeEnvelopeGain(fadeOutVoice);
        for (int ch = 0; ch < numChannels; ++ch)
            outSamples[ch] += readInterpolatedSample(ch, fadeOutVoice.readPos) * gain;

        fadeOutVoice.readPos += static_cast<double>(fadeOutVoice.direction) * pitchReadRate;
        ++fadeOutVoice.samplesPlayed;
    }

    for (int ch = 0; ch < numChannels; ++ch)
    {
        if (outputChannels != nullptr && outputChannels[ch] != nullptr)
            outputChannels[ch][outIndex] = std::isfinite(outSamples[ch]) ? outSamples[ch] : 0.0f;
    }
}

int BeatsEngine::process(const float* const* inputChannels,
                         int numInputSamples,
                         float* const* outputChannels,
                         int numOutputSamples,
                         int* inputSamplesConsumed) noexcept
{
    if (inputSamplesConsumed != nullptr)
        *inputSamplesConsumed = 0;

    if (ringCapacity <= 0 || numOutputSamples < 0 || numInputSamples < 0)
        return 0;

    flushing = false;
    int pushed = 0;
    int produced = 0;

    while (true)
    {
        // 1. Push input frames into circular buffer without overwriting active slice history
        if (pushed < numInputSamples && inputChannels != nullptr)
        {
            int64_t earliestNeeded = virtualIndex;
            if (primaryVoice.active)
                earliestNeeded = std::min(earliestNeeded, static_cast<int64_t>(primaryVoice.sliceStart));
            if (fadeOutVoice.active)
                earliestNeeded = std::min(earliestNeeded, static_cast<int64_t>(fadeOutVoice.sliceStart));
            // Never allow an abnormally huge slice (> 60% of ring) to stall buffer ingestion
            const int64_t maxHistoryKeep = static_cast<int64_t>(ringCapacity) * 3 / 5;
            earliestNeeded = std::max<int64_t>(0, std::max(earliestNeeded - 16, ringWritePos - maxHistoryKeep));

            const int64_t used = ringWritePos - earliestNeeded;
            const int64_t freeSpace = std::max<int64_t>(0, static_cast<int64_t>(ringCapacity) - used - 8);
            const int toPush = static_cast<int>(std::min<int64_t>(static_cast<int64_t>(numInputSamples - pushed), freeSpace));

            for (int i = 0; i < toPush; ++i)
                pushOneInputFrame(inputChannels, pushed + i);
            pushed += toPush;
        }

        if (produced >= numOutputSamples)
            break;

        // 2. Check lookahead readiness for both virtual timeline AND forward slice body
        const int64_t lookahead = static_cast<int64_t>(onlineLookaheadSamples);
        const int64_t ringUsedTotal = ringWritePos - std::max<int64_t>(0, virtualIndex);
        const bool ringPressureHigh = (ringUsedTotal >= static_cast<int64_t>(ringCapacity) * 2 / 3);

        auto canEmitSample = [&]() noexcept -> bool {
            if (virtualIndex + lookahead >= ringWritePos)
                return false;
            if (!isBypassActive() && primaryVoice.active && !primaryVoice.inTailPhase && !primaryVoice.gatedOff && !ringPressureHigh)
            {
                const int64_t voicePos = static_cast<int64_t>(std::ceil(primaryVoice.readPos));
                const bool hasKnownEnd = (primaryVoice.sliceEnd > primaryVoice.sliceStart + 16.0);
                if ((!hasKnownEnd || static_cast<double>(voicePos) < primaryVoice.sliceEnd) && (voicePos + lookahead >= ringWritePos))
                    return false;
            }
            return true;
        };

        if (!canEmitSample())
            break;

        const int producedBefore = produced;
        while (produced < numOutputSamples && canEmitSample())
        {
            renderOneOutputSample(outputChannels, produced, ringWritePos);
            ++produced;
            advanceVirtualCursor();
        }

        if (produced == producedBefore && pushed >= numInputSamples)
            break;
    }

    if (inputSamplesConsumed != nullptr)
        *inputSamplesConsumed = pushed;
    logicalSourceCursor += pushed;
    return produced;
}

int BeatsEngine::flush(float* const* outputChannels, int maxOutputSamples) noexcept
{
    if (ringCapacity <= 0 || maxOutputSamples <= 0)
        return 0;

    if (!flushing)
    {
        flushing = true;
        flushEndInputPos = ringWritePos;
        updateCurrentSliceEnd(flushEndInputPos);
    }

    const double stopThreshold = static_cast<double>(flushEndInputPos) - 0.5 * currentSpeed + 1e-9;
    int produced = 0;

    while (produced < maxOutputSamples)
    {
        const double curVirtual = static_cast<double>(virtualIndex) + virtualFrac;
        if (curVirtual >= stopThreshold)
            break;

        renderOneOutputSample(outputChannels, produced, flushEndInputPos);
        ++produced;
        advanceVirtualCursor();
    }

    return produced;
}

} // namespace sluga
