#include "warp/TextureEngine.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sluga
{

namespace
{
constexpr double kPi = 3.1415926535897932384626433832795;

int nextPowerOfTwo(int v) noexcept
{
    int p = 1;
    while (p < v && p < (1 << 24))
        p <<= 1;
    return p;
}

double besselI0(double x) noexcept
{
    double sum = 1.0;
    double term = 1.0;
    const double halfX = 0.5 * x;
    const double halfXSq = halfX * halfX;
    for (int k = 1; k <= 24; ++k)
    {
        term *= halfXSq / static_cast<double>(k * k);
        sum += term;
        if (term < 1e-15 * sum)
            break;
    }
    return sum;
}
} // namespace

TextureEngine::TextureEngine()
{
    prepare(48000.0, 512, 2, StretchQualityMode::RealTime);
}

void TextureEngine::buildTables()
{
    hannTable.resize(static_cast<size_t>(kHannTableSize + 1));
    for (int i = 0; i <= kHannTableSize; ++i)
    {
        const double u = static_cast<double>(i) / static_cast<double>(kHannTableSize);
        hannTable[static_cast<size_t>(i)] = static_cast<float>(0.5 * (1.0 - std::cos(2.0 * kPi * u)));
    }

    maxSincX = static_cast<double>(baseAaHalfTaps + 2);
    const int sincLen = static_cast<int>(std::ceil(maxSincX * kSincOversample)) + 2;
    sincTable.resize(static_cast<size_t>(sincLen));
    sincTable[0] = 1.0f;
    for (int i = 1; i < sincLen; ++i)
    {
        const double x = static_cast<double>(i) / static_cast<double>(kSincOversample);
        const double px = kPi * x;
        sincTable[static_cast<size_t>(i)] = static_cast<float>(std::sin(px) / px);
    }

    kaiserTable.resize(static_cast<size_t>(kKaiserTableSize + 1));
    const double invI0 = 1.0 / besselI0(kaiserBeta);
    for (int i = 0; i <= kKaiserTableSize; ++i)
    {
        const double r = static_cast<double>(i) / static_cast<double>(kKaiserTableSize);
        const double arg = std::max(0.0, 1.0 - r * r);
        kaiserTable[static_cast<size_t>(i)] = static_cast<float>(besselI0(kaiserBeta * std::sqrt(arg)) * invI0);
    }
}

void TextureEngine::prepare(double sr, int maxBlock, int channels, StretchQualityMode quality)
{
    sampleRate = std::clamp(std::isfinite(sr) ? sr : 48000.0, 8000.0, 384000.0);
    maxBlockSize = std::clamp(maxBlock, 16, 65536);
    numChannels = std::clamp(channels, 1, 2);
    qualityMode = quality;

    if (qualityMode == StretchQualityMode::HighQualityOffline)
    {
        baseAaHalfTaps = 16;
        maxAaHalfTaps = 72;
        kaiserBeta = 10.0;
        smoothingCoeff = 1.0;
    }
    else
    {
        baseAaHalfTaps = 8;
        maxAaHalfTaps = 36;
        kaiserBeta = 8.5;
        const double smoothTimeSec = 0.012;
        smoothingCoeff = 1.0 - std::exp(-1.0 / std::max(1.0, sampleRate * smoothTimeSec));
    }

    buildTables();

    // Ring buffer holds ~1.25s of audio + maxBlockSize margin so 260 ms grains + pitch shifts stay in bounds
    const int minRing = static_cast<int>(std::ceil(sampleRate * 1.25)) + maxBlockSize * 8 + maxAaHalfTaps * 4 + 4096;
    ringCapacity = nextPowerOfTwo(minRing);
    ringMask = ringCapacity - 1;
    ringBuffers.assign(static_cast<size_t>(numChannels), std::vector<float>(static_cast<size_t>(ringCapacity), 0.0f));
    ringMonoBuffer.assign(static_cast<size_t>(ringCapacity), 0.0f);

    reset();
}

void TextureEngine::resetVirtualAnchor() noexcept
{
    anchorSourcePos = virtualSourcePos;
    anchorOutSamples = 0;
    anchorSpeed = currentSpeed;
}

void TextureEngine::reset() noexcept
{
    for (auto& buf : ringBuffers)
        std::fill(buf.begin(), buf.end(), 0.0f);
    std::fill(ringMonoBuffer.begin(), ringMonoBuffer.end(), 0.0f);

    for (auto& v : voices)
        v = GrainVoice {};

    ringWritePos = 0;
    samplesUntilNextSpawn = 0;
    firstOutputPending = true;
    rngState = 0x9E3779B97F4A7C15ULL;

    currentSpeed = targetSpeed;
    virtualSourcePos = 0.0;
    resetVirtualAnchor();

    usedGranularEngine = false;
    flushing = false;
    flushEndInputPos = 0;
    expectedOutExact = 0.0;
    totalOutEmitted = 0;
    targetFinalOutFrames = 0;
    logicalSourceCursor = 0;
}

void TextureEngine::seek(int64_t sourceSample) noexcept
{
    reset();
    logicalSourceCursor = std::max<int64_t>(0, sourceSample);
    // Deterministic position-keyed PRNG seed for repeatable seek & loop playback
    rngState = 0x9E3779B97F4A7C15ULL ^ (static_cast<uint64_t>(logicalSourceCursor) * 0xBF58476D1CE4E5B9ULL);
}

void TextureEngine::setTimeRatio(double timeRatio) noexcept
{
    targetTimeRatio = std::isfinite(timeRatio)
        ? std::clamp(timeRatio, kMinStretchTimeRatio, kMaxStretchTimeRatio)
        : 1.0;
    targetSpeed = 1.0 / targetTimeRatio;
    if (qualityMode == StretchQualityMode::HighQualityOffline || !usedGranularEngine)
    {
        currentSpeed = targetSpeed;
        resetVirtualAnchor();
    }
}

void TextureEngine::setPitchSemitones(double semitones) noexcept
{
    pitchSemitones = std::isfinite(semitones)
        ? std::clamp(semitones, kMinPitchSemitones, kMaxPitchSemitones)
        : 0.0;
    pitchReadRate = std::pow(2.0, pitchSemitones / 12.0);
}

void TextureEngine::setFormant(float /*preservePercent*/, float /*envelopeOrShift*/) noexcept
{
    // Texture mode uses pure granular cloud synthesis without formant envelope remapping.
}

void TextureEngine::setTextureParameters(float grainMs, float fluctuationPct) noexcept
{
    grainSizeMs = std::isfinite(grainMs) ? std::clamp(grainMs, 15.0f, 260.0f) : 60.0f;
    fluctuationPercent = std::isfinite(fluctuationPct) ? std::clamp(fluctuationPct, 0.0f, 100.0f) : 25.0f;
}

int TextureEngine::computeNominalGrainSamples() const noexcept
{
    const int raw = static_cast<int>(std::llround(sampleRate * static_cast<double>(grainSizeMs) * 0.001));
    return std::clamp(raw, 64, std::max(64, ringCapacity / 4));
}

int TextureEngine::computeLookaheadSamples() const noexcept
{
    const int grainLen = computeNominalGrainSamples();
    const double span = static_cast<double>(grainLen) * 0.65 * std::max(1.0, pitchReadRate);
    return std::clamp(static_cast<int>(std::ceil(span)) + maxAaHalfTaps + 16,
                      64,
                      std::max(64, ringCapacity / 3));
}

int TextureEngine::getLatency() const noexcept
{
    return computeLookaheadSamples();
}

int TextureEngine::getRequiredInputSamples(int desiredOutputSamples) const noexcept
{
    if (desiredOutputSamples <= 0)
        return 0;
    if (isBypassActive() && !usedGranularEngine)
        return desiredOutputSamples;
    return static_cast<int>(std::ceil(static_cast<double>(desiredOutputSamples) / targetTimeRatio))
         + computeLookaheadSamples();
}

bool TextureEngine::isBypassActive() const noexcept
{
    return std::abs(targetTimeRatio - 1.0) < 1e-9 && std::abs(pitchSemitones) < 1e-9;
}

float TextureEngine::lookupHann(double normalizedPhase) const noexcept
{
    const double clamped = std::clamp(normalizedPhase, 0.0, 1.0);
    const double pos = clamped * static_cast<double>(kHannTableSize);
    const int i0 = static_cast<int>(pos);
    const int i1 = std::min(i0 + 1, kHannTableSize);
    const float f = static_cast<float>(pos - static_cast<double>(i0));
    return hannTable[static_cast<size_t>(i0)] + f * (hannTable[static_cast<size_t>(i1)] - hannTable[static_cast<size_t>(i0)]);
}

float TextureEngine::lookupSinc(double x) const noexcept
{
    const double ax = std::abs(x);
    if (ax >= maxSincX)
        return 0.0f;
    const double pos = ax * static_cast<double>(kSincOversample);
    const int i0 = static_cast<int>(pos);
    const int maxIdx = static_cast<int>(sincTable.size()) - 2;
    if (i0 >= maxIdx)
        return 0.0f;
    const float f = static_cast<float>(pos - static_cast<double>(i0));
    return sincTable[static_cast<size_t>(i0)] + f * (sincTable[static_cast<size_t>(i0 + 1)] - sincTable[static_cast<size_t>(i0)]);
}

float TextureEngine::lookupKaiser(double normalizedAbsPos) const noexcept
{
    if (normalizedAbsPos >= 1.0)
        return 0.0f;
    const double pos = normalizedAbsPos * static_cast<double>(kKaiserTableSize);
    const int i0 = static_cast<int>(pos);
    const int i1 = std::min(i0 + 1, kKaiserTableSize);
    const float f = static_cast<float>(pos - static_cast<double>(i0));
    return kaiserTable[static_cast<size_t>(i0)] + f * (kaiserTable[static_cast<size_t>(i1)] - kaiserTable[static_cast<size_t>(i0)]);
}

double TextureEngine::nextRandomBipolar() noexcept
{
    // Deterministic SplitMix64 generator (zero locks, zero heap, bit-reproducible)
    rngState += 0x9E3779B97F4A7C15ULL;
    uint64_t z = rngState;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    z = z ^ (z >> 31);
    // Map upper 53 bits to [-1.0, +1.0]
    const double u01 = static_cast<double>(z >> 11) * (1.0 / 9007199254740992.0);
    return 2.0 * u01 - 1.0;
}

void TextureEngine::pushOneInputFrame(const float* const* inputChannels, int idx) noexcept
{
    const int slot = static_cast<int>(ringWritePos & ringMask);
    float mono = 0.0f;
    for (int ch = 0; ch < numChannels; ++ch)
    {
        const float s = (inputChannels != nullptr && inputChannels[ch] != nullptr)
            ? inputChannels[ch][idx]
            : 0.0f;
        ringBuffers[static_cast<size_t>(ch)][static_cast<size_t>(slot)] = s;
        mono += s;
    }
    ringMonoBuffer[static_cast<size_t>(slot)] = mono * (numChannels == 2 ? 0.5f : 1.0f);
    ++ringWritePos;
}

void TextureEngine::readRingSample(double pos, double rate, float& outL, float& outR) const noexcept
{
    if (!std::isfinite(pos) || pos < 0.0 || ringWritePos <= 0 || ringCapacity <= 0)
    {
        outL = 0.0f;
        outR = 0.0f;
        return;
    }

    const int64_t oldest = std::max<int64_t>(0, ringWritePos - ringCapacity);
    const int64_t validEnd = flushing ? flushEndInputPos : ringWritePos;

    auto fetch = [&](int ch, int64_t idx) noexcept -> float
    {
        if (idx < oldest || idx >= validEnd)
            return 0.0f;
        return ringBuffers[static_cast<size_t>(ch)][static_cast<size_t>(idx & ringMask)];
    };

    const int64_t i1 = static_cast<int64_t>(std::floor(pos));
    const double frac = pos - static_cast<double>(i1);

    if (rate <= 1.001)
    {
        // 4-point Catmull-Rom cubic Hermite interpolation (fast & phase-clean for pitch <= 0 st)
        const float t = static_cast<float>(frac);
        auto evalCh = [&](int ch) noexcept -> float
        {
            const float y0 = fetch(ch, i1 - 1);
            const float y1 = fetch(ch, i1);
            const float y2 = fetch(ch, i1 + 1);
            const float y3 = fetch(ch, i1 + 2);
            const float c0 = y1;
            const float c1 = 0.5f * (y2 - y0);
            const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
            const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
            return ((c3 * t + c2) * t + c1) * t + c0;
        };

        outL = evalCh(0);
        outR = (numChannels > 1) ? evalCh(1) : outL;
        return;
    }

    // Dynamic anti-aliasing Kaiser-windowed sinc interpolation for upward pitch shifts (> 0 st)
    const double cutoff = std::clamp(0.92 / rate, 0.12, 1.0);
    const int halfWidth = std::clamp(static_cast<int>(std::ceil(static_cast<double>(baseAaHalfTaps) / cutoff)),
                                     baseAaHalfTaps,
                                     maxAaHalfTaps);
    const double invHalfWidth = 1.0 / static_cast<double>(halfWidth);

    double sumL = 0.0;
    double sumR = 0.0;
    double weightSum = 0.0;

    for (int k = -halfWidth + 1; k <= halfWidth; ++k)
    {
        const double dist = static_cast<double>(k) - frac;
        const double normPos = std::abs(dist) * invHalfWidth;
        if (normPos >= 1.0)
            continue;

        const double w = static_cast<double>(lookupSinc(dist * cutoff))
                       * static_cast<double>(lookupKaiser(normPos))
                       * cutoff;
        weightSum += w;
        const int64_t idx = i1 + k;
        sumL += w * static_cast<double>(fetch(0, idx));
        if (numChannels > 1)
            sumR += w * static_cast<double>(fetch(1, idx));
    }

    const double invW = (std::abs(weightSum) > 1e-9) ? (1.0 / weightSum) : 1.0;
    outL = static_cast<float>(sumL * invW);
    outR = (numChannels > 1) ? static_cast<float>(sumR * invW) : outL;
}

double TextureEngine::findPhaseAlignedStartPos(double nominalStartPos, int grainLen, bool allowEndPad) const noexcept
{
    // Find the currently most prominent active voice so the newly spawned grain aligns in phase
    // with the active cloud (prevents periodic comb-filter pitch shift at low Fluctuation).
    int refIdx = -1;
    float bestWeight = -1.0f;
    for (int i = 0; i < kMaxVoices; ++i)
    {
        if (!voices[i].active)
            continue;
        const double phase = static_cast<double>(voices[i].age) / static_cast<double>(voices[i].length);
        const float w = lookupHann(phase);
        if (w > bestWeight)
        {
            bestWeight = w;
            refIdx = i;
        }
    }
    if (refIdx < 0)
        return nominalStartPos;

    const int64_t oldest = std::max<int64_t>(0, ringWritePos - ringCapacity + maxAaHalfTaps + 8);
    const int64_t validEnd = allowEndPad ? flushEndInputPos : ringWritePos;
    const int corrLen = std::clamp(static_cast<int>(std::llround(sampleRate * 0.008)), 64, std::max(64, grainLen / 2));
    const int searchRadius = std::clamp(static_cast<int>(std::llround(sampleRate * 0.008)), 32, std::max(32, grainLen / 4));

    const double refPosExact = voices[refIdx].readPos;
    const int64_t refBase = static_cast<int64_t>(std::floor(refPosExact));
    const double refFrac = refPosExact - static_cast<double>(refBase);
    if (refBase < oldest || refBase + corrLen + 2 >= validEnd)
        return nominalStartPos;

    const int64_t candCenter = static_cast<int64_t>(std::llround(nominalStartPos));
    const int minLag = static_cast<int>(std::max<int64_t>(-searchRadius, oldest - candCenter));
    const int maxLag = static_cast<int>(std::min<int64_t>(searchRadius, validEnd - corrLen - 2 - candCenter));
    if (minLag >= maxLag)
        return nominalStartPos;

    const bool hq = (qualityMode == StretchQualityMode::HighQualityOffline);
    const int sampleStep = hq ? 2 : 4;

    // Reference energy check
    double refE = 0.0;
    for (int i = 0; i < corrLen; i += sampleStep)
    {
        const double r = static_cast<double>(ringMonoBuffer[static_cast<size_t>((refBase + i) & ringMask)]);
        refE += r * r;
    }
    if (refE < 1e-10)
        return nominalStartPos;

    auto evalNcc = [&](int lag, int step) noexcept -> double
    {
        double dot = 0.0;
        double cE = 0.0;
        double rE = 0.0;
        const int64_t cStart = candCenter + lag;
        for (int i = 0; i < corrLen; i += step)
        {
            const double r = static_cast<double>(ringMonoBuffer[static_cast<size_t>((refBase + i) & ringMask)]);
            const double c = static_cast<double>(ringMonoBuffer[static_cast<size_t>((cStart + i) & ringMask)]);
            dot += r * c;
            rE += r * r;
            cE += c * c;
        }
        return dot / (std::sqrt(rE * cE) + 1e-10);
    };

    const int coarseLagStep = hq ? 1 : 2;
    int bestCoarseLag = std::clamp(0, minLag, maxLag);
    double bestCoarse = -1.0e9;
    for (int lag = minLag; lag <= maxLag; lag += coarseLagStep)
    {
        const double score = evalNcc(lag, sampleStep);
        if (score > bestCoarse)
        {
            bestCoarse = score;
            bestCoarseLag = lag;
        }
    }

    // Fine stride-1 refinement + parabolic sub-sample interpolation
    const int fineMin = std::max(minLag, bestCoarseLag - 3);
    const int fineMax = std::min(maxLag, bestCoarseLag + 3);
    int bestLag = bestCoarseLag;
    double bestScore = -1.0e9;
    for (int lag = fineMin; lag <= fineMax; ++lag)
    {
        const double score = evalNcc(lag, 1);
        if (score > bestScore)
        {
            bestScore = score;
            bestLag = lag;
        }
    }

    double subShift = 0.0;
    if (bestLag > minLag && bestLag < maxLag)
    {
        const double cMinus = evalNcc(bestLag - 1, 1);
        const double cZero = bestScore;
        const double cPlus = evalNcc(bestLag + 1, 1);
        const double denom = 2.0 * (cMinus - 2.0 * cZero + cPlus);
        if (denom < -1e-9)
            subShift = std::clamp((cMinus - cPlus) / denom, -0.5, 0.5);
    }

    // Preserve refVoice's exact fractional sample offset for sub-cent carrier phase continuity
    return static_cast<double>(candCenter + bestLag) + subShift + refFrac;
}

void TextureEngine::spawnGrain(int initialAge, bool allowJitter, bool allowEndPad) noexcept
{
    // Pick an inactive voice slot, or steal the voice closest to completion
    int slot = -1;
    int oldestRemaining = 1 << 30;
    for (int i = 0; i < kMaxVoices; ++i)
    {
        if (!voices[i].active)
        {
            slot = i;
            break;
        }
        const int rem = voices[i].length - voices[i].age;
        if (rem < oldestRemaining)
        {
            oldestRemaining = rem;
            slot = i;
        }
    }
    if (slot < 0)
        return;

    const int nominalLen = computeNominalGrainSamples();
    const double fluct = static_cast<double>(fluctuationPercent) * 0.01;

    int grainLen = nominalLen;
    double posJitter = 0.0;
    if (allowJitter && fluct > 1e-4)
    {
        const double lenScale = 1.0 + nextRandomBipolar() * fluct * 0.15;
        grainLen = std::clamp(static_cast<int>(std::llround(static_cast<double>(nominalLen) * lenScale)),
                              48,
                              std::max(48, ringCapacity / 4));
        posJitter = nextRandomBipolar() * fluct * 0.45 * static_cast<double>(nominalLen);
    }

    double baseStartPos = virtualSourcePos + posJitter;
    if (allowJitter && fluct < 0.5)
    {
        const double alignedPos = findPhaseAlignedStartPos(baseStartPos, grainLen, allowEndPad);
        // Full phase lock at Fluctuation = 0 %, smoothly releasing into free granular scatter as Fluctuation rises
        const double alignBlend = 1.0 - std::clamp(fluct * 2.0, 0.0, 1.0);
        baseStartPos = baseStartPos + alignBlend * (alignedPos - baseStartPos);
    }

    const double oldestAllowed = static_cast<double>(std::max<int64_t>(0, ringWritePos - ringCapacity + maxAaHalfTaps + 8));
    const double maxReadBase = allowEndPad
        ? static_cast<double>(std::max<int64_t>(0, flushEndInputPos))
        : static_cast<double>(std::max<int64_t>(0, ringWritePos - maxAaHalfTaps - 8));
    const double startPos = std::clamp(baseStartPos, oldestAllowed, std::max(oldestAllowed, maxReadBase));

    GrainVoice& v = voices[slot];
    v.active = true;
    v.readPos = startPos;
    v.pitchRate = pitchReadRate;
    v.length = std::max(16, grainLen);
    v.age = std::clamp(initialAge, 0, v.length - 1);
}

void TextureEngine::advanceVirtualCursor() noexcept
{
    if (std::abs(currentSpeed - targetSpeed) > 1e-12)
    {
        if (qualityMode == StretchQualityMode::HighQualityOffline || smoothingCoeff >= 0.999)
        {
            currentSpeed = targetSpeed;
        }
        else
        {
            currentSpeed += smoothingCoeff * (targetSpeed - currentSpeed);
            if (std::abs(currentSpeed - targetSpeed) < 1e-9)
                currentSpeed = targetSpeed;
        }
        virtualSourcePos += currentSpeed;
        resetVirtualAnchor();
    }
    else
    {
        ++anchorOutSamples;
        virtualSourcePos = anchorSourcePos + static_cast<double>(anchorOutSamples) * anchorSpeed;
    }
}

void TextureEngine::renderOneOutputSample(float* const* outputChannels, int outIdx, bool allowEndPad) noexcept
{
    if (firstOutputPending)
    {
        // Pre-seed two staggered voices at source 0.0 so output starts smoothly at t = 0 without fade-in dip
        const int nomLen = computeNominalGrainSamples();
        spawnGrain(nomLen / 2, false, allowEndPad);
        spawnGrain(0, false, allowEndPad);
        samplesUntilNextSpawn = std::max(12, nomLen / 4);
        firstOutputPending = false;
    }
    else if (samplesUntilNextSpawn <= 0)
    {
        spawnGrain(0, true, allowEndPad);
        const int nominalHop = std::max(12, computeNominalGrainSamples() / 4);
        const double fluct = static_cast<double>(fluctuationPercent) * 0.01;
        const double hopScale = (fluct > 1e-4) ? (1.0 + nextRandomBipolar() * fluct * 0.35) : 1.0;
        samplesUntilNextSpawn = std::max(8, static_cast<int>(std::llround(static_cast<double>(nominalHop) * hopScale)));
    }

    double sumL = 0.0;
    double sumR = 0.0;
    double sumW = 0.0;
    double sumW2 = 0.0;

    for (int i = 0; i < kMaxVoices; ++i)
    {
        GrainVoice& v = voices[i];
        if (!v.active)
            continue;

        const double phase = static_cast<double>(v.age) / static_cast<double>(v.length);
        const double w = static_cast<double>(lookupHann(phase));

        float sL = 0.0f;
        float sR = 0.0f;
        readRingSample(v.readPos, v.pitchRate, sL, sR);

        sumL += w * static_cast<double>(sL);
        sumR += w * static_cast<double>(sR);
        sumW += w;
        sumW2 += w * w;

        v.readPos += v.pitchRate;
        ++v.age;
        if (v.age >= v.length)
            v.active = false;
    }

    --samplesUntilNextSpawn;

    // Smooth blend from amplitude normalization (Fluctuation = 0 %, exact COLA) to constant-power
    // normalization (Fluctuation = 100 %, constant RMS across uncorrelated granular clouds).
    float finalL = 0.0f;
    float finalR = 0.0f;
    if (sumW > 1e-6)
    {
        const double fluct = static_cast<double>(fluctuationPercent) * 0.01;
        const double normAmp = sumW;
        const double normPow = std::sqrt(sumW2);
        const double denom = (1.0 - fluct) * normAmp + fluct * normPow;
        const double invDenom = 1.0 / std::max(1e-6, denom);
        finalL = static_cast<float>(sumL * invDenom);
        finalR = static_cast<float>(sumR * invDenom);
    }

    if (outputChannels != nullptr)
    {
        if (outputChannels[0] != nullptr)
            outputChannels[0][outIdx] = finalL;
        if (numChannels > 1 && outputChannels[1] != nullptr)
            outputChannels[1][outIdx] = finalR;
    }

    advanceVirtualCursor();
}

int TextureEngine::process(const float* const* inputChannels,
                           int numInputSamples,
                           float* const* outputChannels,
                           int numOutputSamples,
                           int* inputSamplesConsumed) noexcept
{
    if (inputSamplesConsumed != nullptr)
        *inputSamplesConsumed = 0;
    if (numInputSamples < 0 || numOutputSamples < 0)
        return 0;

    // Exact bit-identical bypass at unity speed and 0 pitch shift
    if (isBypassActive() && !usedGranularEngine)
    {
        const int n = std::min(numInputSamples, numOutputSamples);
        for (int ch = 0; ch < numChannels; ++ch)
        {
            if (outputChannels != nullptr && outputChannels[ch] != nullptr)
            {
                if (inputChannels != nullptr && inputChannels[ch] != nullptr)
                    std::memcpy(outputChannels[ch], inputChannels[ch], static_cast<size_t>(n) * sizeof(float));
                else
                    std::memset(outputChannels[ch], 0, static_cast<size_t>(n) * sizeof(float));
            }
        }
        if (inputSamplesConsumed != nullptr)
            *inputSamplesConsumed = n;
        expectedOutExact += static_cast<double>(n);
        totalOutEmitted += n;
        logicalSourceCursor += n;
        return n;
    }

    usedGranularEngine = true;
    flushing = false;

    int consumed = 0;
    int produced = 0;
    const int lookahead = computeLookaheadSamples();

    while (consumed < numInputSamples || produced < numOutputSamples)
    {
        // 1. Push input samples while there is safe ring headroom
        bool pushedAny = false;
        while (consumed < numInputSamples)
        {
            const int64_t ahead = ringWritePos - static_cast<int64_t>(std::floor(virtualSourcePos));
            if (ahead >= ringCapacity - maxAaHalfTaps * 4 - 256)
                break;

            pushOneInputFrame(inputChannels, consumed);
            ++consumed;
            expectedOutExact += targetTimeRatio;
            pushedAny = true;

            if (ringWritePos >= static_cast<int64_t>(std::ceil(virtualSourcePos)) + lookahead && produced < numOutputSamples)
                break;
        }

        // 2. Render output samples while sufficient lookahead exists in ring buffer
        bool producedAny = false;
        while (produced < numOutputSamples)
        {
            const int64_t needed = static_cast<int64_t>(std::ceil(virtualSourcePos)) + lookahead;
            if (ringWritePos < needed)
                break;

            renderOneOutputSample(outputChannels, produced, false);
            ++produced;
            ++totalOutEmitted;
            producedAny = true;
        }

        if (!pushedAny && !producedAny)
            break;
    }

    if (inputSamplesConsumed != nullptr)
        *inputSamplesConsumed = consumed;
    logicalSourceCursor += consumed;
    return produced;
}

int TextureEngine::flush(float* const* outputChannels, int maxOutputSamples) noexcept
{
    if (!usedGranularEngine || maxOutputSamples <= 0)
        return 0;

    if (!flushing)
    {
        flushing = true;
        flushEndInputPos = ringWritePos;
        targetFinalOutFrames = static_cast<int64_t>(std::llround(expectedOutExact));
    }

    if (totalOutEmitted >= targetFinalOutFrames)
        return 0;

    const int toProduce = static_cast<int>(std::min<int64_t>(
        static_cast<int64_t>(maxOutputSamples),
        targetFinalOutFrames - totalOutEmitted));

    for (int i = 0; i < toProduce; ++i)
    {
        renderOneOutputSample(outputChannels, i, true);
        ++totalOutEmitted;
    }

    return toProduce;
}

} // namespace sluga
