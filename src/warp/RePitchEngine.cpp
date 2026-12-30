#include "warp/RePitchEngine.h"

#include <algorithm>
#include <cmath>

namespace sluga
{

namespace
{
inline constexpr double kPi = 3.14159265358979323846;

double besselI0(double x) noexcept
{
    double sum = 1.0;
    double term = 1.0;
    const double halfX = 0.5 * x;
    for (int k = 1; k <= 30; ++k)
    {
        term *= (halfX / static_cast<double>(k));
        const double termSq = term * term;
        sum += termSq;
        if (termSq < 1e-16 * sum)
            break;
    }
    return sum;
}

int nextPowerOfTwo(int v) noexcept
{
    int p = 1;
    while (p < v && p < (1 << 24))
        p <<= 1;
    return p;
}
} // namespace

RePitchEngine::RePitchEngine()
{
    prepare(48000.0, 512, 2, StretchQualityMode::RealTime);
}

void RePitchEngine::prepare(double sr, int maxBlock, int channels, StretchQualityMode quality)
{
    sampleRate = std::clamp(std::isfinite(sr) ? sr : 48000.0, 8000.0, 384000.0);
    maxBlockSize = std::clamp(maxBlock, 16, 65536);
    numChannels = std::clamp(channels, 1, 2);
    qualityMode = quality;

    if (qualityMode == StretchQualityMode::HighQualityOffline)
    {
        baseHalfTaps = 32;
        baseTotalTaps = 64;
        maxHalfTaps = 144;
        kaiserBeta = 11.0;
        smoothingCoeff = 1.0; // Instant parameter lock for deterministic offline length
    }
    else
    {
        baseHalfTaps = 16;
        baseTotalTaps = 32;
        maxHalfTaps = 72;
        kaiserBeta = 9.5;
        // ~2.0 ms exponential smoothing time constant for click-free real-time speed changes
        const double tauSamples = std::max(1.0, sampleRate * 0.002);
        smoothingCoeff = 1.0 - std::exp(-1.0 / tauSamples);
    }

    buildFilterTables();

    // Ensure ring buffer easily holds 4x speedup blocks plus full bilateral filter support
    const int minCap = maxBlockSize * 8 + maxHalfTaps * 6 + 1024;
    ringCapacity = nextPowerOfTwo(minCap);
    ringMask = ringCapacity - 1;

    ringBuffers.assign(static_cast<size_t>(numChannels), std::vector<float>(static_cast<size_t>(ringCapacity), 0.0f));
    reset();
}

void RePitchEngine::buildFilterTables()
{
    maxSincX = static_cast<double>(baseHalfTaps) + 4.0;
    const size_t sincCount = static_cast<size_t>(std::ceil(maxSincX * kSincOversample)) + 4;
    sincTable.resize(sincCount);
    sincTable[0] = 1.0f;
    for (size_t i = 1; i < sincCount; ++i)
    {
        const double x = static_cast<double>(i) / static_cast<double>(kSincOversample);
        const double px = kPi * x;
        sincTable[i] = static_cast<float>(std::sin(px) / px);
    }

    kaiserTable.resize(static_cast<size_t>(kKaiserTableSize) + 2);
    const double invI0Beta = 1.0 / besselI0(kaiserBeta);
    for (int i = 0; i <= kKaiserTableSize; ++i)
    {
        const double u = static_cast<double>(i) / static_cast<double>(kKaiserTableSize);
        const double arg = std::max(0.0, 1.0 - u * u);
        kaiserTable[static_cast<size_t>(i)] = static_cast<float>(besselI0(kaiserBeta * std::sqrt(arg)) * invI0Beta);
    }
    kaiserTable[static_cast<size_t>(kKaiserTableSize) + 1] = 0.0f;

    // Precompute normalized polyphase Kaiser-sinc kernels for cutoff = 0.96 (speed <= 1.0)
    constexpr double kUnityCutoff = 0.96;
    const double invHalf = 1.0 / static_cast<double>(baseHalfTaps);
    polyphaseTable.assign(static_cast<size_t>(kPolyphasePhases + 1) * static_cast<size_t>(baseTotalTaps), 0.0f);

    for (int p = 0; p <= kPolyphasePhases; ++p)
    {
        const double frac = static_cast<double>(p) / static_cast<double>(kPolyphasePhases);
        float* row = polyphaseTable.data() + static_cast<size_t>(p) * static_cast<size_t>(baseTotalTaps);
        double sum = 0.0;
        for (int t = 0; t < baseTotalTaps; ++t)
        {
            const int k = t - (baseHalfTaps - 1);
            const double d = frac - static_cast<double>(k);
            const double normPos = std::abs(d) * invHalf;
            double w = 0.0;
            if (normPos < 1.0)
            {
                const double win = besselI0(kaiserBeta * std::sqrt(std::max(0.0, 1.0 - normPos * normPos))) * invI0Beta;
                const double x = d * kUnityCutoff;
                const double sincVal = (std::abs(x) < 1e-12) ? 1.0 : (std::sin(kPi * x) / (kPi * x));
                w = win * kUnityCutoff * sincVal;
            }
            row[t] = static_cast<float>(w);
            sum += w;
        }
        if (std::abs(sum) > 1e-12)
        {
            const float invSum = static_cast<float>(1.0 / sum);
            for (int t = 0; t < baseTotalTaps; ++t)
                row[t] *= invSum;
        }
    }
}

float RePitchEngine::lookupSinc(double x) const noexcept
{
    const double ax = std::abs(x);
    if (ax >= maxSincX)
        return 0.0f;
    const double scaled = ax * static_cast<double>(kSincOversample);
    const size_t idx = static_cast<size_t>(scaled);
    if (idx + 1 >= sincTable.size())
        return 0.0f;
    const float frac = static_cast<float>(scaled - static_cast<double>(idx));
    return sincTable[idx] + frac * (sincTable[idx + 1] - sincTable[idx]);
}

float RePitchEngine::lookupKaiser(double normalizedAbsPos) const noexcept
{
    if (normalizedAbsPos >= 1.0)
        return 0.0f;
    const double scaled = normalizedAbsPos * static_cast<double>(kKaiserTableSize);
    const size_t idx = static_cast<size_t>(scaled);
    const float frac = static_cast<float>(scaled - static_cast<double>(idx));
    return kaiserTable[idx] + frac * (kaiserTable[idx + 1] - kaiserTable[idx]);
}

void RePitchEngine::reset() noexcept
{
    for (auto& chBuf : ringBuffers)
        std::fill(chBuf.begin(), chBuf.end(), 0.0f);

    ringWritePos = 0;
    readIndex = 0;
    readFrac = 0.0;
    currentSpeed = targetSpeed;
    flushing = false;
    flushEndInputPos = 0;
    logicalSourceCursor = 0;
    resetAnchor();
}

void RePitchEngine::seek(int64_t sourceSample) noexcept
{
    reset();
    logicalSourceCursor = std::max<int64_t>(0, sourceSample);
}

void RePitchEngine::setTimeRatio(double timeRatio) noexcept
{
    const double safeRatio = std::isfinite(timeRatio)
        ? std::clamp(timeRatio, kMinStretchTimeRatio, kMaxStretchTimeRatio)
        : 1.0;

    targetTimeRatio = safeRatio;
    targetSpeed = 1.0 / safeRatio;

    if (qualityMode == StretchQualityMode::HighQualityOffline || ringWritePos == 0)
    {
        currentSpeed = targetSpeed;
        resetAnchor();
    }
}

void RePitchEngine::setPitchSemitones(double semitones) noexcept
{
    requestedPitchSemitones = std::isfinite(semitones)
        ? std::clamp(semitones, kMinPitchSemitones, kMaxPitchSemitones)
        : 0.0;
}

void RePitchEngine::setFormant(float, float) noexcept
{
    // Re-Pitch models tape speed change; formants shift naturally with pitch.
}

int RePitchEngine::getLatency() const noexcept
{
    return maxHalfTaps;
}

int RePitchEngine::getRequiredInputSamples(int desiredOutputSamples) const noexcept
{
    if (desiredOutputSamples <= 0)
        return 0;
    return static_cast<int>(std::ceil(static_cast<double>(desiredOutputSamples) * targetSpeed)) + 2;
}

bool RePitchEngine::isBypassActive() const noexcept
{
    return std::abs(targetTimeRatio - 1.0) < 1e-9
        && std::abs(currentSpeed - 1.0) < 1e-9
        && std::abs(readFrac) < 1e-12;
}

void RePitchEngine::resetAnchor() noexcept
{
    anchorReadIndex = readIndex;
    anchorReadFrac = readFrac;
    anchorOutSamples = 0;
    anchorSpeed = currentSpeed;
}

void RePitchEngine::advanceCursorOneOutputSample() noexcept
{
    if (std::abs(currentSpeed - targetSpeed) > 1e-12)
    {
        currentSpeed += smoothingCoeff * (targetSpeed - currentSpeed);
        if (std::abs(currentSpeed - targetSpeed) <= 1e-12)
            currentSpeed = targetSpeed;

        const double nextFrac = readFrac + currentSpeed;
        const int64_t whole = static_cast<int64_t>(std::floor(nextFrac));
        readIndex += whole;
        readFrac = nextFrac - static_cast<double>(whole);
        resetAnchor();
    }
    else
    {
        if (std::abs(anchorSpeed - currentSpeed) > 1e-15)
            resetAnchor();

        ++anchorOutSamples;
        const double totalDelta = anchorReadFrac + static_cast<double>(anchorOutSamples) * anchorSpeed;
        const int64_t whole = static_cast<int64_t>(std::floor(totalDelta));
        readIndex = anchorReadIndex + whole;
        readFrac = totalDelta - static_cast<double>(whole);
    }
}

void RePitchEngine::synthesizeSamplePolyphase(float* const* outputChannels, int outIndex) noexcept
{
    if (outputChannels == nullptr)
        return;

    // Exact bit-identical bypass when running at unity speed aligned on integer sample boundary
    if (std::abs(currentSpeed - 1.0) < 1e-9 && std::abs(targetSpeed - 1.0) < 1e-9 && readFrac < 1e-12)
    {
        const size_t slot = static_cast<size_t>(readIndex & ringMask);
        for (int ch = 0; ch < numChannels; ++ch)
        {
            if (outputChannels[ch] != nullptr)
                outputChannels[ch][outIndex] = (readIndex >= 0 && readIndex < ringWritePos) ? ringBuffers[static_cast<size_t>(ch)][slot] : 0.0f;
        }
        return;
    }

    const double phaseScaled = readFrac * static_cast<double>(kPolyphasePhases);
    const int p0 = std::clamp(static_cast<int>(phaseScaled), 0, kPolyphasePhases - 1);
    const float alpha = static_cast<float>(phaseScaled - static_cast<double>(p0));
    const float oneMinusAlpha = 1.0f - alpha;

    const float* row0 = polyphaseTable.data() + static_cast<size_t>(p0) * static_cast<size_t>(baseTotalTaps);
    const float* row1 = row0 + static_cast<size_t>(baseTotalTaps);

    const int64_t startPos = readIndex - static_cast<int64_t>(baseHalfTaps - 1);
    const bool interiorFast = (startPos >= 0) && (startPos + baseTotalTaps <= ringWritePos);

    if (numChannels == 1)
    {
        const float* ring0 = ringBuffers[0].data();
        float acc0 = 0.0f;
        if (interiorFast)
        {
            for (int t = 0; t < baseTotalTaps; ++t)
            {
                const float w = row0[t] * oneMinusAlpha + row1[t] * alpha;
                acc0 += w * ring0[static_cast<size_t>((startPos + t) & ringMask)];
            }
        }
        else
        {
            for (int t = 0; t < baseTotalTaps; ++t)
            {
                const int64_t sp = startPos + t;
                if (sp >= 0 && sp < ringWritePos)
                {
                    const float w = row0[t] * oneMinusAlpha + row1[t] * alpha;
                    acc0 += w * ring0[static_cast<size_t>(sp & ringMask)];
                }
            }
        }
        if (outputChannels[0] != nullptr)
            outputChannels[0][outIndex] = acc0;
        return;
    }

    const float* ring0 = ringBuffers[0].data();
    const float* ring1 = ringBuffers[1].data();
    float acc0 = 0.0f;
    float acc1 = 0.0f;
    if (interiorFast)
    {
        for (int t = 0; t < baseTotalTaps; ++t)
        {
            const float w = row0[t] * oneMinusAlpha + row1[t] * alpha;
            const size_t slot = static_cast<size_t>((startPos + t) & ringMask);
            acc0 += w * ring0[slot];
            acc1 += w * ring1[slot];
        }
    }
    else
    {
        for (int t = 0; t < baseTotalTaps; ++t)
        {
            const int64_t sp = startPos + t;
            if (sp >= 0 && sp < ringWritePos)
            {
                const float w = row0[t] * oneMinusAlpha + row1[t] * alpha;
                const size_t slot = static_cast<size_t>(sp & ringMask);
                acc0 += w * ring0[slot];
                acc1 += w * ring1[slot];
            }
        }
    }
    if (outputChannels[0] != nullptr)
        outputChannels[0][outIndex] = acc0;
    if (outputChannels[1] != nullptr)
        outputChannels[1][outIndex] = acc1;
}

void RePitchEngine::synthesizeSampleDynamicAA(float* const* outputChannels, int outIndex, double cutoff, int halfWidth) noexcept
{
    if (outputChannels == nullptr || kaiserTable.size() < 2 || sincTable.size() < 2)
        return;

    const int kMin = -halfWidth + 1;
    const int kMax = halfWidth;
    const float fReadFrac = static_cast<float>(readFrac);
    const float fInvHalf = 1.0f / static_cast<float>(halfWidth);
    const float fCutoff = static_cast<float>(cutoff);
    const float kScale = fInvHalf * static_cast<float>(kKaiserTableSize);
    const float sScale = fCutoff * static_cast<float>(kSincOversample);
    const size_t sMaxIdx = sincTable.size() - 2;
    const float* kTbl = kaiserTable.data();
    const float* sTbl = sincTable.data();

    const int64_t startPos = readIndex + static_cast<int64_t>(kMin);
    const bool interiorFast = (startPos >= 0) && (readIndex + static_cast<int64_t>(kMax) < ringWritePos);

    if (interiorFast && numChannels == 2)
    {
        const float* ring0 = ringBuffers[0].data();
        const float* ring1 = ringBuffers[1].data();
        float acc0 = 0.0f;
        float acc1 = 0.0f;
        float weightSum = 0.0f;

        for (int k = kMin; k <= kMax; ++k)
        {
            const float ad = std::abs(fReadFrac - static_cast<float>(k));
            const float ks = ad * kScale;
            const size_t ki = static_cast<size_t>(ks);
            if (ki >= static_cast<size_t>(kKaiserTableSize))
                continue;
            const float kf = ks - static_cast<float>(ki);
            const float kw = kTbl[ki] + kf * (kTbl[ki + 1] - kTbl[ki]);

            const float ss = ad * sScale;
            const size_t si = static_cast<size_t>(ss);
            const float sw = (si <= sMaxIdx)
                ? (sTbl[si] + (ss - static_cast<float>(si)) * (sTbl[si + 1] - sTbl[si]))
                : 0.0f;

            const float w = kw * sw;
            weightSum += w;
            const size_t slot = static_cast<size_t>((readIndex + static_cast<int64_t>(k)) & ringMask);
            acc0 += w * ring0[slot];
            acc1 += w * ring1[slot];
        }

        const float invNorm = (std::abs(weightSum) > 1e-9f) ? (1.0f / weightSum) : 1.0f;
        if (outputChannels[0] != nullptr)
            outputChannels[0][outIndex] = acc0 * invNorm;
        if (outputChannels[1] != nullptr)
            outputChannels[1][outIndex] = acc1 * invNorm;
        return;
    }

    float accum[2] = { 0.0f, 0.0f };
    float weightSum = 0.0f;

    for (int k = kMin; k <= kMax; ++k)
    {
        const float ad = std::abs(fReadFrac - static_cast<float>(k));
        const float ks = ad * kScale;
        const size_t ki = static_cast<size_t>(ks);
        if (ki >= static_cast<size_t>(kKaiserTableSize))
            continue;
        const float kf = ks - static_cast<float>(ki);
        const float kw = kTbl[ki] + kf * (kTbl[ki + 1] - kTbl[ki]);

        const float ss = ad * sScale;
        const size_t si = static_cast<size_t>(ss);
        const float sw = (si <= sMaxIdx)
            ? (sTbl[si] + (ss - static_cast<float>(si)) * (sTbl[si + 1] - sTbl[si]))
            : 0.0f;

        const float w = kw * sw;
        weightSum += w;

        const int64_t samplePos = readIndex + static_cast<int64_t>(k);
        if (samplePos >= 0 && samplePos < ringWritePos)
        {
            const size_t slot = static_cast<size_t>(samplePos & ringMask);
            for (int ch = 0; ch < numChannels; ++ch)
                accum[ch] += w * ringBuffers[static_cast<size_t>(ch)][slot];
        }
    }

    const float invNorm = (std::abs(weightSum) > 1e-9f) ? (1.0f / weightSum) : 1.0f;
    for (int ch = 0; ch < numChannels; ++ch)
    {
        if (outputChannels[ch] != nullptr)
            outputChannels[ch][outIndex] = accum[ch] * invNorm;
    }
}

int RePitchEngine::process(const float* const* inputChannels,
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
        // 1. Push input samples into the ring buffer without overwriting unread left filter support
        if (pushed < numInputSamples && inputChannels != nullptr)
        {
            const int64_t earliestNeeded = std::max<int64_t>(0, readIndex - static_cast<int64_t>(maxHalfTaps) - 2);
            const int64_t used = ringWritePos - earliestNeeded;
            const int64_t freeSpace = std::max<int64_t>(0, static_cast<int64_t>(ringCapacity) - used - 4);
            const int toPush = static_cast<int>(std::min<int64_t>(static_cast<int64_t>(numInputSamples - pushed), freeSpace));

            for (int i = 0; i < toPush; ++i)
            {
                const size_t slot = static_cast<size_t>(ringWritePos & ringMask);
                for (int ch = 0; ch < numChannels; ++ch)
                {
                    const float* src = inputChannels[ch];
                    ringBuffers[static_cast<size_t>(ch)][slot] = (src != nullptr) ? src[pushed + i] : 0.0f;
                }
                ++ringWritePos;
            }
            pushed += toPush;
        }

        if (produced >= numOutputSamples)
            break;

        // 2. Synthesize output samples while bilateral lookahead is satisfied
        const int64_t lookaheadNeeded = static_cast<int64_t>(maxHalfTaps);
        if (readIndex + lookaheadNeeded >= ringWritePos)
            break;

        const int producedBefore = produced;
        while (produced < numOutputSamples && (readIndex + lookaheadNeeded < ringWritePos))
        {
            if (currentSpeed <= 1.000001)
            {
                synthesizeSamplePolyphase(outputChannels, produced);
            }
            else
            {
                const double effectiveRatio = 1.0 / std::max(0.25, currentSpeed);
                const double cutoff = std::clamp(0.92 * effectiveRatio, 0.20, 0.96);
                const int halfWidth = std::clamp(static_cast<int>(std::ceil(static_cast<double>(baseHalfTaps) / cutoff)),
                                                 baseHalfTaps, maxHalfTaps);
                synthesizeSampleDynamicAA(outputChannels, produced, cutoff, halfWidth);
            }
            ++produced;
            advanceCursorOneOutputSample();
        }

        if (produced == producedBefore && pushed >= numInputSamples)
            break;
    }

    if (inputSamplesConsumed != nullptr)
        *inputSamplesConsumed = pushed;
    logicalSourceCursor += pushed;
    return produced;
}

int RePitchEngine::flush(float* const* outputChannels, int maxOutputSamples) noexcept
{
    if (ringCapacity <= 0 || maxOutputSamples <= 0)
        return 0;

    if (!flushing)
    {
        flushing = true;
        flushEndInputPos = ringWritePos;
    }

    const double stopThreshold = static_cast<double>(flushEndInputPos) - 0.5 * currentSpeed + 1e-9;
    int produced = 0;

    while (produced < maxOutputSamples)
    {
        const double curPos = static_cast<double>(readIndex) + readFrac;
        if (curPos >= stopThreshold)
            break;

        // Pad ring buffer with zeros as needed so bilateral filter lookahead can advance to the end
        const int64_t neededWrite = readIndex + static_cast<int64_t>(maxHalfTaps) + 2;
        while (ringWritePos <= neededWrite)
        {
            const size_t slot = static_cast<size_t>(ringWritePos & ringMask);
            for (int ch = 0; ch < numChannels; ++ch)
                ringBuffers[static_cast<size_t>(ch)][slot] = 0.0f;
            ++ringWritePos;
        }

        if (currentSpeed <= 1.000001)
        {
            synthesizeSamplePolyphase(outputChannels, produced);
        }
        else
        {
            const double effectiveRatio = 1.0 / std::max(0.25, currentSpeed);
            const double cutoff = std::clamp(0.92 * effectiveRatio, 0.20, 0.96);
            const int halfWidth = std::clamp(static_cast<int>(std::ceil(static_cast<double>(baseHalfTaps) / cutoff)),
                                             baseHalfTaps, maxHalfTaps);
            synthesizeSampleDynamicAA(outputChannels, produced, cutoff, halfWidth);
        }
        ++produced;
        advanceCursorOneOutputSample();
    }

    return produced;
}

} // namespace sluga
