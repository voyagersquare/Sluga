#include "warp/TonesEngine.h"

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
} // namespace

TonesEngine::TonesEngine()
{
    prepare(48000.0, 512, 2, StretchQualityMode::RealTime);
}

void TonesEngine::prepare(double sr, int maxBlock, int channels, StretchQualityMode quality)
{
    sampleRate = std::clamp(std::isfinite(sr) ? sr : 48000.0, 8000.0, 384000.0);
    maxBlockSize = std::clamp(maxBlock, 16, 65536);
    numChannels = std::clamp(channels, 1, 2);
    qualityMode = quality;

    // Grain length bounds (half-grain = 50% Hann overlap hop)
    minHalfGrainSamples = std::max(32, static_cast<int>(std::llround(sampleRate * 0.006)));  // 6 ms (12 ms grain)
    maxHalfGrainSamples = std::max(minHalfGrainSamples + 64,
                                   static_cast<int>(std::llround(sampleRate * 0.050)));      // 50 ms (100 ms grain)
    maxSearchRadiusSamples = std::max(64, static_cast<int>(std::llround(sampleRate * 0.025))); // 25 ms (~40 Hz period)

    // YIN decimation to ~22-24 kHz for constant O(1) cost across 44.1-192 kHz
    yinDecimation = std::max(1, static_cast<int>(std::llround(sampleRate / 24000.0)));
    yinEffectiveSr = sampleRate / static_cast<double>(yinDecimation);
    yinMinTau = std::max(4, static_cast<int>(std::floor(yinEffectiveSr / 1250.0)));
    yinMaxTau = std::min(kYinMaxTau - 2, std::max(yinMinTau + 8, static_cast<int>(std::ceil(yinEffectiveSr / 50.0))));

    yinFft = std::make_unique<juce::dsp::FFT>(kYinFftOrder);
    yinDecimSignal.assign(static_cast<size_t>(kYinWindowSize + kYinMaxTau), 0.0f);
    yinFftBufA.assign(static_cast<size_t>(2 * kYinFftSize), 0.0f);
    yinFftBufB.assign(static_cast<size_t>(2 * kYinFftSize), 0.0f);
    yinDiff.assign(static_cast<size_t>(kYinMaxTau + 1), 0.0f);
    yinCmndf.assign(static_cast<size_t>(kYinMaxTau + 1), 1.0f);

    // Ring buffer large enough for max grain + search + YIN lookahead + extreme speed shifts
    const int yinFullSamples = (kYinWindowSize + kYinMaxTau) * yinDecimation;
    const int minRing = maxHalfGrainSamples * 4 + maxSearchRadiusSamples * 4 + yinFullSamples + maxBlockSize * 8 + 4096;
    ringCapacity = nextPowerOfTwo(minRing);
    ringMask = ringCapacity - 1;
    ringBuffers.assign(static_cast<size_t>(numChannels), std::vector<float>(static_cast<size_t>(ringCapacity), 0.0f));
    ringMonoBuffer.assign(static_cast<size_t>(ringCapacity), 0.0f);

    olaBuffer.assign(static_cast<size_t>(numChannels), std::vector<float>(static_cast<size_t>(maxHalfGrainSamples), 0.0f));
    prevOverlapTemplate.assign(static_cast<size_t>(maxHalfGrainSamples), 0.0f);
    wsolaSearchLinear.assign(static_cast<size_t>(maxSearchRadiusSamples * 2 + maxHalfGrainSamples + 64), 0.0f);

    const int minFifo = maxHalfGrainSamples * 4 + maxBlockSize * 4 + 2048;
    outFifoCapacity = nextPowerOfTwo(minFifo);
    outFifoMask = outFifoCapacity - 1;
    outFifo.assign(static_cast<size_t>(numChannels), std::vector<float>(static_cast<size_t>(outFifoCapacity), 0.0f));

    scratchBuffers.assign(static_cast<size_t>(numChannels), std::vector<float>(static_cast<size_t>(kInternalChunk * 4), 0.0f));
    for (int ch = 0; ch < numChannels; ++ch)
    {
        scratchPtrs[ch] = scratchBuffers[static_cast<size_t>(ch)].data();
        scratchConstPtrs[ch] = scratchBuffers[static_cast<size_t>(ch)].data();
    }

    pitchResampler.prepare(sampleRate, std::max(maxBlockSize, kInternalChunk * 4), numChannels, qualityMode);

    // Real-time smoothing constant (~20 ms time constant per grain hop)
    smoothingCoeff = (qualityMode == StretchQualityMode::RealTime) ? 0.35 : 1.0;

    updateDerivedRates();
    baseLatencySamples = std::clamp(static_cast<int>(std::llround(sampleRate * grainSizeMs * 0.001)),
                                    minHalfGrainSamples * 2,
                                    maxHalfGrainSamples * 2);
    reset();
}

void TonesEngine::updateDerivedRates() noexcept
{
    pitchFactor = std::pow(2.0, pitchSemitones / 12.0);
    targetWsolaRatio = std::clamp(targetTimeRatio * pitchFactor, 0.0625, 16.0);
    if (qualityMode == StretchQualityMode::HighQualityOffline || !usedTonesEngine)
    {
        currentWsolaRatio = targetWsolaRatio;
        resetVirtualAnchor();
    }

    const double resamplerTimeRatio = std::clamp(1.0 / pitchFactor, kMinStretchTimeRatio, kMaxStretchTimeRatio);
    pitchResampler.setTimeRatio(resamplerTimeRatio);
}

void TonesEngine::resetVirtualAnchor() noexcept
{
    anchorAnalysisPos = virtualAnalysisPos;
    anchorWsolaOutSamples = 0;
    anchorWsolaRatio = currentWsolaRatio;
}

void TonesEngine::reset() noexcept
{
    for (auto& buf : ringBuffers)
        std::fill(buf.begin(), buf.end(), 0.0f);
    std::fill(ringMonoBuffer.begin(), ringMonoBuffer.end(), 0.0f);
    for (auto& buf : olaBuffer)
        std::fill(buf.begin(), buf.end(), 0.0f);
    std::fill(prevOverlapTemplate.begin(), prevOverlapTemplate.end(), 0.0f);
    for (auto& buf : outFifo)
        std::fill(buf.begin(), buf.end(), 0.0f);

    ringWritePos = 0;
    outFifoRead = 0;
    outFifoWrite = 0;
    outFifoCount = 0;

    prevHalfGrainLen = std::clamp(static_cast<int>(std::llround(sampleRate * grainSizeMs * 0.0005)),
                                  minHalfGrainSamples,
                                  maxHalfGrainSamples);
    baseLatencySamples = prevHalfGrainLen * 2;
    firstGrainPending = true;

    lastDetectedPeriodSamples = 0.0;
    lastDetectedPitchHz = 0.0;
    lastFrameVoiced = false;
    yinGrainCounter = 0;

    currentWsolaRatio = targetWsolaRatio;
    virtualAnalysisPos = 0.0;
    resetVirtualAnchor();

    pitchResampler.reset();
    updateDerivedRates();
    scratchReadPos = 0;
    scratchCount = 0;

    usedTonesEngine = false;
    usedPitchResampler = false;
    wsolaFlushing = false;
    finalFlushing = false;
    flushEndInputPos = 0;
    expectedWsolaOutExact = 0.0;
    wsolaOutEmitted = 0;
    targetWsolaOutFrames = 0;
    expectedFinalOutExact = 0.0;
    finalOutEmitted = 0;
    targetFinalOutFrames = 0;
    logicalSourceCursor = 0;
}

void TonesEngine::seek(int64_t sourceSample) noexcept
{
    reset();
    logicalSourceCursor = std::max<int64_t>(0, sourceSample);
}

void TonesEngine::setTimeRatio(double timeRatio) noexcept
{
    targetTimeRatio = std::isfinite(timeRatio)
        ? std::clamp(timeRatio, kMinStretchTimeRatio, kMaxStretchTimeRatio)
        : 1.0;
    updateDerivedRates();
}

void TonesEngine::setPitchSemitones(double semitones) noexcept
{
    pitchSemitones = std::isfinite(semitones)
        ? std::clamp(semitones, kMinPitchSemitones, kMaxPitchSemitones)
        : 0.0;
    updateDerivedRates();
}

void TonesEngine::setFormant(float /*preservePercent*/, float /*envelopeOrShift*/) noexcept
{
    // TonesEngine preserves pitch-synchronous waveform cycles; formant envelope control belongs to Complex Pro.
}

void TonesEngine::setGrainSizeMs(float ms) noexcept
{
    grainSizeMs = std::isfinite(ms) ? std::clamp(ms, 12.0f, 100.0f) : 30.0f;
    if (!usedTonesEngine)
    {
        prevHalfGrainLen = std::clamp(static_cast<int>(std::llround(sampleRate * grainSizeMs * 0.0005)),
                                      minHalfGrainSamples,
                                      maxHalfGrainSamples);
        baseLatencySamples = prevHalfGrainLen * 2;
    }
}

int TonesEngine::getLatency() const noexcept
{
    const bool pitchActive = std::abs(pitchSemitones) >= 1e-9 || usedPitchResampler;
    return baseLatencySamples + (pitchActive ? pitchResampler.getLatency() : 0);
}

int TonesEngine::getRequiredInputSamples(int desiredOutputSamples) const noexcept
{
    if (desiredOutputSamples <= 0)
        return 0;
    if (isBypassActive() && !usedTonesEngine)
        return desiredOutputSamples;
    return static_cast<int>(std::ceil(static_cast<double>(desiredOutputSamples) / targetTimeRatio)) + baseLatencySamples;
}

bool TonesEngine::isBypassActive() const noexcept
{
    return std::abs(targetTimeRatio - 1.0) < 1e-9 && std::abs(pitchSemitones) < 1e-9;
}

void TonesEngine::pushOneInputFrame(const float* const* inputChannels, int idx) noexcept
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

float TonesEngine::readRingSampleCubic(int channel, double pos) const noexcept
{
    if (pos < 0.0 || ringWritePos <= 0)
        return 0.0f;

    const int64_t i1 = static_cast<int64_t>(std::floor(pos));
    const double frac = pos - static_cast<double>(i1);
    const int64_t oldest = std::max<int64_t>(0, ringWritePos - ringCapacity);

    const auto& buf = ringBuffers[static_cast<size_t>(channel)];
    auto fetch = [&](int64_t idx) noexcept -> float
    {
        if (idx < oldest || idx >= ringWritePos)
            return 0.0f;
        return buf[static_cast<size_t>(idx & ringMask)];
    };

    const float y0 = fetch(i1 - 1);
    const float y1 = fetch(i1);
    const float y2 = fetch(i1 + 1);
    const float y3 = fetch(i1 + 2);

    const float t = static_cast<float>(frac);
    const float c0 = y1;
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + c0;
}

float TonesEngine::readRingMonoCubic(double pos) const noexcept
{
    if (pos < 0.0 || ringWritePos <= 0)
        return 0.0f;

    const int64_t i1 = static_cast<int64_t>(std::floor(pos));
    const double frac = pos - static_cast<double>(i1);
    const int64_t oldest = std::max<int64_t>(0, ringWritePos - ringCapacity);

    auto fetch = [&](int64_t idx) noexcept -> float
    {
        if (idx < oldest || idx >= ringWritePos)
            return 0.0f;
        return ringMonoBuffer[static_cast<size_t>(idx & ringMask)];
    };

    const float y0 = fetch(i1 - 1);
    const float y1 = fetch(i1);
    const float y2 = fetch(i1 + 1);
    const float y3 = fetch(i1 + 2);

    const float t = static_cast<float>(frac);
    const float c0 = y1;
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + c0;
}

bool TonesEngine::estimatePitchPeriodYin(int64_t centerSourcePos, double& outPeriodSamples) noexcept
{
    if (!yinFft)
        return false;

    const int decimNeed = kYinWindowSize + yinMaxTau + 1;
    const int64_t fullNeed = static_cast<int64_t>(decimNeed) * yinDecimation;
    const int64_t oldest = std::max<int64_t>(0, ringWritePos - ringCapacity);
    const int64_t available = ringWritePos - oldest;
    if (available < fullNeed)
    {
        lastFrameVoiced = false;
        return false;
    }

    int64_t startPos = centerSourcePos - fullNeed / 2;
    startPos = std::clamp(startPos, oldest, ringWritePos - fullNeed);

    const float invDecim = 1.0f / static_cast<float>(yinDecimation);
    double e0 = 0.0;
    for (int i = 0; i < decimNeed; ++i)
    {
        float sum = 0.0f;
        const int64_t base = startPos + static_cast<int64_t>(i) * yinDecimation;
        for (int d = 0; d < yinDecimation; ++d)
            sum += ringMonoBuffer[static_cast<size_t>((base + d) & ringMask)];
        const float val = sum * invDecim;
        yinDecimSignal[static_cast<size_t>(i)] = val;
        if (i < kYinWindowSize)
            e0 += static_cast<double>(val) * static_cast<double>(val);
    }

    // Silence / near-silence guard
    if (e0 < 1e-8 * static_cast<double>(kYinWindowSize))
    {
        lastFrameVoiced = false;
        return false;
    }

    // Fast FFT cross-correlation: r[tau] = sum_{j=0}^{W-1} x[j] * x[j + tau]
    std::fill(yinFftBufA.begin(), yinFftBufA.end(), 0.0f);
    std::fill(yinFftBufB.begin(), yinFftBufB.end(), 0.0f);
    std::memcpy(yinFftBufA.data(), yinDecimSignal.data(), static_cast<size_t>(kYinWindowSize) * sizeof(float));
    std::memcpy(yinFftBufB.data(), yinDecimSignal.data(), static_cast<size_t>(kYinWindowSize + yinMaxTau) * sizeof(float));

    yinFft->performRealOnlyForwardTransform(yinFftBufA.data(), true);
    yinFft->performRealOnlyForwardTransform(yinFftBufB.data(), true);

    const int numBins = kYinFftSize / 2 + 1;
    for (int k = 0; k < numBins; ++k)
    {
        const float aRe = yinFftBufA[static_cast<size_t>(2 * k)];
        const float aIm = yinFftBufA[static_cast<size_t>(2 * k + 1)];
        const float bRe = yinFftBufB[static_cast<size_t>(2 * k)];
        const float bIm = yinFftBufB[static_cast<size_t>(2 * k + 1)];
        // conj(A) * B
        yinFftBufA[static_cast<size_t>(2 * k)] = aRe * bRe + aIm * bIm;
        yinFftBufA[static_cast<size_t>(2 * k + 1)] = aRe * bIm - aIm * bRe;
    }
    yinFft->performRealOnlyInverseTransform(yinFftBufA.data());

    // Difference function d(tau) & Cumulative Mean Normalized Difference Function (CMNDF)
    yinDiff[0] = 0.0f;
    yinCmndf[0] = 1.0f;
    double eTau = e0;
    double runningSum = 0.0;
    for (int tau = 1; tau <= yinMaxTau; ++tau)
    {
        const double leaving = static_cast<double>(yinDecimSignal[static_cast<size_t>(tau - 1)]);
        const double entering = static_cast<double>(yinDecimSignal[static_cast<size_t>(tau - 1 + kYinWindowSize)]);
        eTau = std::max(0.0, eTau - leaving * leaving + entering * entering);

        const double corr = static_cast<double>(yinFftBufA[static_cast<size_t>(tau)]);
        const double diff = std::max(0.0, e0 + eTau - 2.0 * corr);
        yinDiff[static_cast<size_t>(tau)] = static_cast<float>(diff);
        runningSum += diff;
        yinCmndf[static_cast<size_t>(tau)] = (runningSum > 1e-12)
            ? static_cast<float>(diff * static_cast<double>(tau) / runningSum)
            : 1.0f;
    }

    // Standard YIN absolute threshold selection (avoids octave/subharmonic jumps)
    constexpr float kYinStrictThreshold = 0.15f;
    constexpr float kYinFallbackThreshold = 0.35f;

    int bestTau = -1;
    for (int tau = yinMinTau; tau < yinMaxTau; ++tau)
    {
        if (yinCmndf[static_cast<size_t>(tau)] < kYinStrictThreshold)
        {
            while (tau + 1 < yinMaxTau && yinCmndf[static_cast<size_t>(tau + 1)] < yinCmndf[static_cast<size_t>(tau)])
                ++tau;
            bestTau = tau;
            break;
        }
    }

    if (bestTau < 0)
    {
        float minVal = 1.0e9f;
        int minIdx = -1;
        for (int tau = yinMinTau; tau < yinMaxTau; ++tau)
        {
            const float v = yinCmndf[static_cast<size_t>(tau)];
            if (v < minVal)
            {
                minVal = v;
                minIdx = tau;
            }
        }
        if (minIdx >= yinMinTau && minVal < kYinFallbackThreshold)
            bestTau = minIdx;
    }

    if (bestTau < yinMinTau || bestTau >= yinMaxTau)
    {
        lastFrameVoiced = false;
        return false;
    }

    // YIN Step 5: refine minimum on the raw difference function d(tau) (avoids CMNDF tau-tilt bias)
    while (bestTau > yinMinTau && yinDiff[static_cast<size_t>(bestTau - 1)] < yinDiff[static_cast<size_t>(bestTau)])
        --bestTau;
    while (bestTau + 1 < yinMaxTau && yinDiff[static_cast<size_t>(bestTau + 1)] < yinDiff[static_cast<size_t>(bestTau)])
        ++bestTau;

    double tauRefined = static_cast<double>(bestTau);
    if (bestTau > yinMinTau && bestTau + 1 <= yinMaxTau)
    {
        const double y0 = static_cast<double>(yinDiff[static_cast<size_t>(bestTau - 1)]);
        const double y1 = static_cast<double>(yinDiff[static_cast<size_t>(bestTau)]);
        const double y2 = static_cast<double>(yinDiff[static_cast<size_t>(bestTau + 1)]);
        const double denom = 2.0 * (y0 - 2.0 * y1 + y2);
        if (denom > 1e-12)
        {
            const double shift = std::clamp((y0 - y2) / denom, -0.5, 0.5);
            tauRefined += shift;
        }
    }

    outPeriodSamples = tauRefined * static_cast<double>(yinDecimation);
    lastDetectedPeriodSamples = outPeriodSamples;
    lastDetectedPitchHz = sampleRate / std::max(1.0, outPeriodSamples);
    lastFrameVoiced = true;
    return true;
}

int TonesEngine::computeTargetHalfGrainSamples(bool voiced, double periodSamples) const noexcept
{
    const double desiredHalf = std::clamp(sampleRate * static_cast<double>(grainSizeMs) * 0.0005,
                                          static_cast<double>(minHalfGrainSamples),
                                          static_cast<double>(maxHalfGrainSamples));
    if (!voiced || periodSamples < 8.0)
        return std::clamp(static_cast<int>(std::llround(desiredHalf)), minHalfGrainSamples, maxHalfGrainSamples);

    // Snap half-grain length to an integer number of pitch periods closest to user's Grain Size
    const int numPeriods = std::max(1, static_cast<int>(std::llround(desiredHalf / periodSamples)));
    const int snapped = static_cast<int>(std::llround(static_cast<double>(numPeriods) * periodSamples));
    return std::clamp(snapped, minHalfGrainSamples, maxHalfGrainSamples);
}

double TonesEngine::findBestOverlapOffset(double idealPos, int overlapLen, int searchRadius) const noexcept
{
    if (overlapLen <= 4 || searchRadius <= 0 || ringWritePos <= 0)
        return 0.0;

    // Reference template energy check
    const float* refPtr = prevOverlapTemplate.data();
    float refEnergy = 0.0f;
    for (int i = 0; i < overlapLen; ++i)
        refEnergy += refPtr[i] * refPtr[i];
    if (refEnergy < 1e-10f)
        return 0.0;

    const int64_t oldest = std::max<int64_t>(0, ringWritePos - ringCapacity + 4);
    const int64_t newestMaxStart = ringWritePos - overlapLen - 4;
    if (newestMaxStart <= oldest)
        return 0.0;

    const int64_t basePos = static_cast<int64_t>(std::llround(idealPos));
    const double fracBias = idealPos - static_cast<double>(basePos);
    const int minLag = static_cast<int>(std::max<int64_t>(-searchRadius, oldest - basePos));
    const int maxLag = static_cast<int>(std::min<int64_t>(searchRadius, newestMaxStart - basePos));
    if (minLag > maxLag)
        return 0.0;

    // Linearize the candidate ring slice once so inner dot products are branch-free & SIMD vectorizable
    const int spanLen = (maxLag - minLag) + overlapLen;
    if (spanLen > static_cast<int>(wsolaSearchLinear.size()))
        return 0.0;

    const int64_t copyStart = basePos + minLag;
    const int ringStart = static_cast<int>(copyStart & ringMask);
    const int firstChunk = std::min(spanLen, ringCapacity - ringStart);
    std::memcpy(wsolaSearchLinear.data(),
                ringMonoBuffer.data() + ringStart,
                static_cast<size_t>(firstChunk) * sizeof(float));
    if (firstChunk < spanLen)
    {
        std::memcpy(wsolaSearchLinear.data() + firstChunk,
                    ringMonoBuffer.data(),
                    static_cast<size_t>(spanLen - firstChunk) * sizeof(float));
    }

    const float* linPtr = wsolaSearchLinear.data();
    const bool hq = (qualityMode == StretchQualityMode::HighQualityOffline);

    auto evalCorrStride1 = [&](int lag) noexcept -> float
    {
        const float* cand = linPtr + (lag - minLag);
        float dot = 0.0f;
        float candE = 0.0f;
        for (int i = 0; i < overlapLen; ++i)
        {
            const float r = refPtr[i];
            const float c = cand[i];
            dot += r * c;
            candE += c * c;
        }
        return dot / (std::sqrt(refEnergy * candE) + 1e-10f);
    };

    auto evalCorrStrided = [&](int lag, int step) noexcept -> float
    {
        const float* cand = linPtr + (lag - minLag);
        float dot = 0.0f;
        float candE = 0.0f;
        for (int i = 0; i < overlapLen; i += step)
        {
            const float r = refPtr[i];
            const float c = cand[i];
            dot += r * c;
            candE += c * c;
        }
        return dot / (std::sqrt((refEnergy / static_cast<float>(step)) * candE) + 1e-10f);
    };

    int bestLag = std::clamp(0, minLag, maxLag);
    float bestScore = -1.0e9f;

    if (hq)
    {
        for (int lag = minLag; lag <= maxLag; ++lag)
        {
            const float score = evalCorrStride1(lag);
            if (score > bestScore)
            {
                bestScore = score;
                bestLag = lag;
            }
        }
    }
    else
    {
        // Fast 3-stage coarse -> medium -> fine search in RT mode (preserves exact stride-1 peak & sub-sample accuracy)
        const int coarseLagStep = (searchRadius > 180) ? 6 : 4;
        const int coarseSampleStep = (overlapLen > 480) ? 4 : 2;

        int bestCoarseLag = bestLag;
        float bestCoarseScore = -1.0e9f;
        for (int lag = minLag; lag <= maxLag; lag += coarseLagStep)
        {
            const float score = evalCorrStrided(lag, coarseSampleStep);
            if (score > bestCoarseScore)
            {
                bestCoarseScore = score;
                bestCoarseLag = lag;
            }
        }

        const int medMin = std::max(minLag, bestCoarseLag - coarseLagStep);
        const int medMax = std::min(maxLag, bestCoarseLag + coarseLagStep);
        int bestMedLag = bestCoarseLag;
        float bestMedScore = -1.0e9f;
        for (int lag = medMin; lag <= medMax; lag += 2)
        {
            const float score = evalCorrStrided(lag, 2);
            if (score > bestMedScore)
            {
                bestMedScore = score;
                bestMedLag = lag;
            }
        }

        const int fineMin = std::max(minLag, bestMedLag - 2);
        const int fineMax = std::min(maxLag, bestMedLag + 2);
        for (int lag = fineMin; lag <= fineMax; ++lag)
        {
            const float score = evalCorrStride1(lag);
            if (score > bestScore)
            {
                bestScore = score;
                bestLag = lag;
            }
        }
    }

    // Parabolic sub-sample refinement for < 0.1 cent pitch precision on fractional-period tones
    double subShift = 0.0;
    if (bestLag > minLag && bestLag < maxLag)
    {
        const double cMinus = static_cast<double>(evalCorrStride1(bestLag - 1));
        const double cZero = static_cast<double>(bestScore);
        const double cPlus = static_cast<double>(evalCorrStride1(bestLag + 1));
        const double denom = 2.0 * (cMinus - 2.0 * cZero + cPlus);
        if (denom < -1e-9)
            subShift = std::clamp((cMinus - cPlus) / denom, -0.5, 0.5);
    }

    // Return offset relative to idealPos (since basePos + lag = idealPos - fracBias + lag)
    return static_cast<double>(bestLag) + subShift - fracBias;
}

bool TonesEngine::canSynthesizeNextGrain(bool allowEndPad) const noexcept
{
    if (outFifoCapacity - outFifoCount < prevHalfGrainLen + 8)
        return false;

    if (allowEndPad)
        return true;

    const int margin = prevHalfGrainLen + maxHalfGrainSamples + maxSearchRadiusSamples + 8;
    const int64_t requiredWrite = static_cast<int64_t>(std::ceil(virtualAnalysisPos)) + margin;
    return ringWritePos >= requiredWrite;
}

void TonesEngine::synthesizeOneGrain(bool allowEndPad) noexcept
{
    // Real-time smooth ratio transition per grain while keeping constant-speed segments anchored
    if (std::abs(currentWsolaRatio - targetWsolaRatio) > 1e-9)
    {
        if (qualityMode == StretchQualityMode::HighQualityOffline || smoothingCoeff >= 0.999)
        {
            currentWsolaRatio = targetWsolaRatio;
        }
        else
        {
            currentWsolaRatio += smoothingCoeff * (targetWsolaRatio - currentWsolaRatio);
            if (std::abs(currentWsolaRatio - targetWsolaRatio) < 1e-6)
                currentWsolaRatio = targetWsolaRatio;
        }
        resetVirtualAnchor();
    }

    // 1. Estimate fundamental pitch period around virtualAnalysisPos via YIN
    //    (in RT mode run YIN every 2nd grain ~30 ms while WSOLA phase alignment runs every grain)
    double periodSamples = lastDetectedPeriodSamples;
    bool voiced = lastFrameVoiced;
    const bool runYinNow = (qualityMode == StretchQualityMode::HighQualityOffline)
                        || firstGrainPending
                        || ((yinGrainCounter & 1) == 0);
    ++yinGrainCounter;
    if (runYinNow)
        voiced = estimatePitchPeriodYin(static_cast<int64_t>(std::llround(virtualAnalysisPos)), periodSamples);
    const int nextHalfLen = computeTargetHalfGrainSamples(voiced, periodSamples);

    // 2. Determine optimal pitch-synchronous fractional read position
    double grainReadPos = virtualAnalysisPos;
    if (firstGrainPending)
    {
        grainReadPos = 0.0;
    }
    else if (!allowEndPad || virtualAnalysisPos < static_cast<double>(flushEndInputPos))
    {
        const int searchRadius = voiced
            ? std::clamp(static_cast<int>(std::ceil(0.65 * periodSamples)), 16, maxSearchRadiusSamples)
            : std::min({ prevHalfGrainLen / 2, static_cast<int>(std::llround(sampleRate * 0.008)), maxSearchRadiusSamples });

        const double bestOffset = findBestOverlapOffset(virtualAnalysisPos, prevHalfGrainLen, searchRadius);
        grainReadPos = virtualAnalysisPos + bestOffset;
    }

    const double oldestAllowed = static_cast<double>(std::max<int64_t>(0, ringWritePos - ringCapacity + 4));
    const double maxReadStart = std::max(oldestAllowed,
                                         static_cast<double>(ringWritePos - (prevHalfGrainLen + nextHalfLen) - 4));
    grainReadPos = std::clamp(grainReadPos, oldestAllowed, maxReadStart);

    // 3. Rising half (prevHalfGrainLen samples): overlap-add with previous grain's falling half -> finalized FIFO
    //    Chebyshev recurrence computes exact cos(i * pi / N) without per-sample std::cos() calls.
    const double prevStep = (prevHalfGrainLen > 0) ? (kPi / static_cast<double>(prevHalfGrainLen)) : 0.0;
    const double twoCosPrev = 2.0 * std::cos(prevStep);
    double cosPrev0 = 1.0;
    double cosPrev1 = std::cos(prevStep);
    for (int i = 0; i < prevHalfGrainLen; ++i)
    {
        const float wRise = firstGrainPending ? 1.0f : static_cast<float>(0.5 * (1.0 - cosPrev0));
        const double nextCos = twoCosPrev * cosPrev1 - cosPrev0;
        cosPrev0 = cosPrev1;
        cosPrev1 = nextCos;

        const double srcPos = grainReadPos + static_cast<double>(i);
        const float s0 = readRingSampleCubic(0, srcPos);
        const float out0 = firstGrainPending ? s0 : (olaBuffer[0][static_cast<size_t>(i)] + wRise * s0);
        float out1 = out0;
        if (numChannels > 1)
        {
            const float s1 = readRingSampleCubic(1, srcPos);
            out1 = firstGrainPending ? s1 : (olaBuffer[1][static_cast<size_t>(i)] + wRise * s1);
        }
        pushWsolaSampleToFifo(out0, out1);
    }

    // 4. Falling half (nextHalfLen samples): store windowed tail in olaBuffer + unwindowed mono reference template
    const double nextStep = (nextHalfLen > 0) ? (kPi / static_cast<double>(nextHalfLen)) : 0.0;
    const double twoCosNext = 2.0 * std::cos(nextStep);
    double cosNext0 = 1.0;
    double cosNext1 = std::cos(nextStep);
    const double tailBasePos = grainReadPos + static_cast<double>(prevHalfGrainLen);
    for (int i = 0; i < nextHalfLen; ++i)
    {
        const float wFall = static_cast<float>(0.5 * (1.0 + cosNext0));
        const double nextCos = twoCosNext * cosNext1 - cosNext0;
        cosNext0 = cosNext1;
        cosNext1 = nextCos;

        const double srcPos = tailBasePos + static_cast<double>(i);
        const float s0 = readRingSampleCubic(0, srcPos);
        olaBuffer[0][static_cast<size_t>(i)] = wFall * s0;
        if (numChannels > 1)
        {
            const float s1 = readRingSampleCubic(1, srcPos);
            olaBuffer[1][static_cast<size_t>(i)] = wFall * s1;
            prevOverlapTemplate[static_cast<size_t>(i)] = 0.5f * (s0 + s1);
        }
        else
        {
            prevOverlapTemplate[static_cast<size_t>(i)] = s0;
        }
    }

    // 5. Advance drift-free anchored virtual analysis cursor by exactly prevHalfGrainLen / currentWsolaRatio
    anchorWsolaOutSamples += prevHalfGrainLen;
    virtualAnalysisPos = anchorAnalysisPos + static_cast<double>(anchorWsolaOutSamples) / anchorWsolaRatio;

    prevHalfGrainLen = nextHalfLen;
    firstGrainPending = false;
}

void TonesEngine::pushWsolaSampleToFifo(float s0, float s1) noexcept
{
    if (outFifoCapacity <= 0 || outFifoCount >= outFifoCapacity)
        return;
    outFifo[0][static_cast<size_t>(outFifoWrite)] = std::isfinite(s0) ? s0 : 0.0f;
    if (numChannels > 1)
        outFifo[1][static_cast<size_t>(outFifoWrite)] = std::isfinite(s1) ? s1 : 0.0f;
    outFifoWrite = (outFifoWrite + 1) & outFifoMask;
    ++outFifoCount;
}

int TonesEngine::popWsolaFifo(float* const* dst, int maxSamples) noexcept
{
    const int n = std::clamp(maxSamples, 0, outFifoCount);
    for (int i = 0; i < n; ++i)
    {
        const int idx = outFifoRead;
        if (dst != nullptr && dst[0] != nullptr)
            dst[0][i] = outFifo[0][static_cast<size_t>(idx)];
        if (numChannels > 1 && dst != nullptr && dst[1] != nullptr)
            dst[1][i] = outFifo[1][static_cast<size_t>(idx)];
        outFifoRead = (outFifoRead + 1) & outFifoMask;
    }
    outFifoCount -= n;
    return n;
}

int TonesEngine::processWsolaStage(const float* const* inputChannels,
                                   int numInputSamples,
                                   float* const* outputChannels,
                                   int numOutputSamples,
                                   int* inputSamplesConsumed) noexcept
{
    int consumed = 0;
    int produced = 0;

    auto drainFifo = [&]() noexcept
    {
        if (produced < numOutputSamples && outFifoCount > 0)
        {
            float* dst[2] = {
                (outputChannels != nullptr && outputChannels[0] != nullptr) ? (outputChannels[0] + produced) : nullptr,
                (numChannels > 1 && outputChannels != nullptr && outputChannels[1] != nullptr) ? (outputChannels[1] + produced) : nullptr
            };
            const int got = popWsolaFifo(dst, numOutputSamples - produced);
            produced += got;
            wsolaOutEmitted += got;
        }
    };

    drainFifo();

    while (consumed < numInputSamples || (produced < numOutputSamples && canSynthesizeNextGrain(false)))
    {
        // Push input samples while there is safe ring headroom
        while (consumed < numInputSamples)
        {
            const int64_t unreadBehind = ringWritePos - static_cast<int64_t>(std::floor(virtualAnalysisPos));
            if (unreadBehind >= ringCapacity - maxHalfGrainSamples * 2 - maxSearchRadiusSamples - 128)
                break;

            pushOneInputFrame(inputChannels, consumed);
            ++consumed;
            expectedWsolaOutExact += targetWsolaRatio;
            expectedFinalOutExact += targetTimeRatio;

            if (canSynthesizeNextGrain(false))
                break;
        }

        // Synthesize grains while enough lookahead is present and output room exists
        bool madeProgress = false;
        while (produced < numOutputSamples && canSynthesizeNextGrain(false))
        {
            synthesizeOneGrain(false);
            drainFifo();
            madeProgress = true;
        }

        if (!madeProgress)
        {
            if (consumed >= numInputSamples || produced >= numOutputSamples)
                break;
            if (outFifoCapacity - outFifoCount >= prevHalfGrainLen + 8)
            {
                synthesizeOneGrain(false);
                drainFifo();
            }
            else
            {
                break;
            }
        }
    }

    drainFifo();

    if (inputSamplesConsumed != nullptr)
        *inputSamplesConsumed = consumed;
    return produced;
}

int TonesEngine::flushWsolaStage(float* const* outputChannels, int maxOutputSamples) noexcept
{
    if (maxOutputSamples <= 0)
        return 0;

    if (!wsolaFlushing)
    {
        wsolaFlushing = true;
        flushEndInputPos = ringWritePos;
        targetWsolaOutFrames = static_cast<int64_t>(std::llround(expectedWsolaOutExact));
    }

    if (wsolaOutEmitted >= targetWsolaOutFrames)
        return 0;

    int produced = 0;
    const float* nullInputs[2] = { nullptr, nullptr };

    int guard = 0;
    while (produced < maxOutputSamples && wsolaOutEmitted < targetWsolaOutFrames && guard < 128)
    {
        ++guard;
        const int64_t remainingWanted = targetWsolaOutFrames - wsolaOutEmitted;
        if (outFifoCount > 0)
        {
            const int toPop = static_cast<int>(std::min<int64_t>({
                static_cast<int64_t>(outFifoCount),
                static_cast<int64_t>(maxOutputSamples - produced),
                remainingWanted
            }));
            float* dst[2] = {
                (outputChannels != nullptr && outputChannels[0] != nullptr) ? (outputChannels[0] + produced) : nullptr,
                (numChannels > 1 && outputChannels != nullptr && outputChannels[1] != nullptr) ? (outputChannels[1] + produced) : nullptr
            };
            const int got = popWsolaFifo(dst, toPop);
            produced += got;
            wsolaOutEmitted += got;
            continue;
        }

        // Pad ring buffer with zeros past flushEndInputPos so final grains synthesize smoothly to exact target length
        const int64_t neededWrite = static_cast<int64_t>(std::ceil(virtualAnalysisPos))
                                  + prevHalfGrainLen + maxHalfGrainSamples + maxSearchRadiusSamples + 32;
        while (ringWritePos < neededWrite)
            pushOneInputFrame(nullInputs, 0);

        synthesizeOneGrain(true);
    }

    return produced;
}

int TonesEngine::process(const float* const* inputChannels,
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
    if (isBypassActive() && !usedTonesEngine)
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
        expectedWsolaOutExact += static_cast<double>(n);
        wsolaOutEmitted += n;
        expectedFinalOutExact += static_cast<double>(n);
        finalOutEmitted += n;
        logicalSourceCursor += n;
        return n;
    }

    usedTonesEngine = true;
    wsolaFlushing = false;
    finalFlushing = false;

    const bool pitchActive = (std::abs(pitchSemitones) >= 1e-9) || usedPitchResampler;
    if (!pitchActive)
    {
        int consumed = 0;
        const int produced = processWsolaStage(inputChannels, numInputSamples, outputChannels, numOutputSamples, &consumed);
        if (inputSamplesConsumed != nullptr)
            *inputSamplesConsumed = consumed;
        finalOutEmitted += produced;
        logicalSourceCursor += consumed;
        return produced;
    }

    usedPitchResampler = true;
    int totalConsumed = 0;
    int totalProduced = 0;

    auto drainScratchIntoResampler = [&]() noexcept -> bool
    {
        bool progressed = false;
        while (scratchCount > 0 && totalProduced < numOutputSamples)
        {
            const float* resIn[2] = {
                scratchConstPtrs[0] + scratchReadPos,
                (numChannels > 1) ? (scratchConstPtrs[1] + scratchReadPos) : nullptr
            };
            float* resOut[2] = {
                (outputChannels != nullptr && outputChannels[0] != nullptr) ? (outputChannels[0] + totalProduced) : nullptr,
                (numChannels > 1 && outputChannels != nullptr && outputChannels[1] != nullptr) ? (outputChannels[1] + totalProduced) : nullptr
            };
            int resConsumed = 0;
            const int resProduced = pitchResampler.process(resIn,
                                                           scratchCount,
                                                           resOut,
                                                           numOutputSamples - totalProduced,
                                                           &resConsumed);
            scratchReadPos += resConsumed;
            scratchCount -= resConsumed;
            if (scratchCount == 0)
                scratchReadPos = 0;
            totalProduced += resProduced;
            if (resConsumed > 0 || resProduced > 0)
                progressed = true;
            else
                break;
        }
        return progressed;
    };

    // Two-stage cascade: Pitch-Synchronous WSOLA (ratio * pitchFactor) -> Kaiser Windowed-Sinc Resampler (1 / pitchFactor)
    if (numOutputSamples == 0 && numInputSamples > 0)
    {
        // Pre-roll priming path (e.g. ClipWarpPlayer::primeStretchEngineAt): feed WSOLA ring without emitting output
        int wsolaConsumed = 0;
        (void)processWsolaStage(inputChannels, numInputSamples, nullptr, 0, &wsolaConsumed);
        if (inputSamplesConsumed != nullptr)
            *inputSamplesConsumed = wsolaConsumed;
        logicalSourceCursor += wsolaConsumed;
        return 0;
    }

    int guard = 0;
    while (totalProduced < numOutputSamples && guard < 64)
    {
        ++guard;
        drainScratchIntoResampler();
        if (totalProduced >= numOutputSamples)
            break;

        if (scratchCount == 0)
        {
            scratchReadPos = 0;
            const int remIn = numInputSamples - totalConsumed;
            const float* inSlice[2] = {
                (inputChannels != nullptr && inputChannels[0] != nullptr) ? (inputChannels[0] + totalConsumed) : nullptr,
                (numChannels > 1 && inputChannels != nullptr && inputChannels[1] != nullptr) ? (inputChannels[1] + totalConsumed) : nullptr
            };
            int wsolaConsumed = 0;
            const int wsolaProduced = processWsolaStage(remIn > 0 ? inSlice : nullptr,
                                                        remIn,
                                                        scratchPtrs,
                                                        kInternalChunk * 2,
                                                        &wsolaConsumed);
            totalConsumed += wsolaConsumed;
            scratchCount = wsolaProduced;

            if (wsolaProduced == 0 && wsolaConsumed == 0)
                break;
        }
        else if (!drainScratchIntoResampler())
        {
            break;
        }
    }

    if (inputSamplesConsumed != nullptr)
        *inputSamplesConsumed = totalConsumed;
    finalOutEmitted += totalProduced;
    logicalSourceCursor += totalConsumed;
    return totalProduced;
}

int TonesEngine::flush(float* const* outputChannels, int maxOutputSamples) noexcept
{
    if (!usedTonesEngine || maxOutputSamples <= 0)
        return 0;

    if (!finalFlushing)
    {
        finalFlushing = true;
        targetFinalOutFrames = static_cast<int64_t>(std::llround(expectedFinalOutExact));
    }

    if (finalOutEmitted >= targetFinalOutFrames)
        return 0;

    if (!usedPitchResampler)
    {
        const int maxWanted = static_cast<int>(std::min<int64_t>(
            static_cast<int64_t>(maxOutputSamples),
            targetFinalOutFrames - finalOutEmitted));
        const int got = flushWsolaStage(outputChannels, maxWanted);
        finalOutEmitted += got;
        return got;
    }

    int produced = 0;
    int guard = 0;
    while (produced < maxOutputSamples && finalOutEmitted < targetFinalOutFrames && guard < 128)
    {
        ++guard;
        // 1. Refill scratch from WSOLA flush if empty
        if (scratchCount == 0)
        {
            scratchReadPos = 0;
            scratchCount = flushWsolaStage(scratchPtrs, kInternalChunk);
        }

        // 2. Feed pending scratch frames into pitchResampler
        if (scratchCount > 0)
        {
            const int stepWanted = static_cast<int>(std::min<int64_t>(
                static_cast<int64_t>(maxOutputSamples - produced),
                targetFinalOutFrames - finalOutEmitted));
            const float* resIn[2] = {
                scratchConstPtrs[0] + scratchReadPos,
                (numChannels > 1) ? (scratchConstPtrs[1] + scratchReadPos) : nullptr
            };
            float* resOut[2] = {
                (outputChannels != nullptr && outputChannels[0] != nullptr) ? (outputChannels[0] + produced) : nullptr,
                (numChannels > 1 && outputChannels != nullptr && outputChannels[1] != nullptr) ? (outputChannels[1] + produced) : nullptr
            };
            int resConsumed = 0;
            const int resProduced = pitchResampler.process(resIn, scratchCount, resOut, stepWanted, &resConsumed);
            scratchReadPos += resConsumed;
            scratchCount -= resConsumed;
            if (scratchCount == 0)
                scratchReadPos = 0;
            produced += resProduced;
            finalOutEmitted += resProduced;
            if (resConsumed > 0 || resProduced > 0)
                continue;
        }

        // 3. WSOLA & scratch fully drained -> flush pitchResampler
        const int maxWanted = static_cast<int>(std::min<int64_t>(
            static_cast<int64_t>(maxOutputSamples - produced),
            targetFinalOutFrames - finalOutEmitted));
        float* resOut[2] = {
            (outputChannels != nullptr && outputChannels[0] != nullptr) ? (outputChannels[0] + produced) : nullptr,
            (numChannels > 1 && outputChannels != nullptr && outputChannels[1] != nullptr) ? (outputChannels[1] + produced) : nullptr
        };
        const int resFlushed = pitchResampler.flush(resOut, maxWanted);
        produced += resFlushed;
        finalOutEmitted += resFlushed;

        if (resFlushed == 0)
        {
            // Pad any 1-sample cascade rounding delta with exact digital zero
            const int pad = static_cast<int>(std::min<int64_t>(
                static_cast<int64_t>(maxOutputSamples - produced),
                targetFinalOutFrames - finalOutEmitted));
            for (int ch = 0; ch < numChannels; ++ch)
            {
                if (outputChannels != nullptr && outputChannels[ch] != nullptr)
                    std::memset(outputChannels[ch] + produced, 0, static_cast<size_t>(pad) * sizeof(float));
            }
            produced += pad;
            finalOutEmitted += pad;
            break;
        }
    }

    return produced;
}

} // namespace sluga

