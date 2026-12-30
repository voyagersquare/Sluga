#include "warp/SpectralEngine.h"

#include <rubberband/RubberBandStretcher.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sluga
{

SpectralEngine::SpectralEngine(bool proMode)
    : isProMode(proMode)
{
    prepare(48000.0, 512, 2, StretchQualityMode::RealTime);
}

SpectralEngine::~SpectralEngine() = default;

void SpectralEngine::prepare(double sr, int maxBlock, int channels, StretchQualityMode quality)
{
    sampleRate = std::clamp(std::isfinite(sr) ? sr : 48000.0, 8000.0, 384000.0);
    maxBlockSize = std::clamp(maxBlock, 16, 65536);
    numChannels = std::clamp(channels, 1, 2);
    qualityMode = quality;

    using RBS = RubberBand::RubberBandStretcher;
    RBS::Options opts = RBS::OptionProcessRealTime
                      | RBS::OptionEngineFiner          // Rubber Band R3 engine
                      | RBS::OptionThreadingNever       // Deterministic, no internal worker threads on audio thread
                      | RBS::OptionChannelsTogether     // Phase-coherent stereo image & mono compatibility
                      | RBS::OptionPitchHighConsistency; // Click-free dynamic pitch changes across 1.0

    if (qualityMode == StretchQualityMode::HighQualityOffline)
        opts |= RBS::OptionWindowStandard; // Full R3 multi-resolution STFT (longer bass window, shorter high window)
    else
        opts |= RBS::OptionWindowShort;    // Lower latency & faster CPU for real-time playback

    if (isProMode)
        opts |= RBS::OptionFormantPreserved;
    else
        opts |= RBS::OptionFormantShifted;

    try
    {
        stretcher = std::make_unique<RBS>(static_cast<size_t>(std::llround(sampleRate)),
                                          static_cast<size_t>(numChannels),
                                          opts,
                                          targetTimeRatio,
                                          pitchScale);
        stretcher->setMaxProcessSize(static_cast<size_t>(std::max(maxBlockSize * 4, kScratchChunk * 4)));
    }
    catch (...)
    {
        stretcher.reset();
    }

    zeroPadBuffers.assign(static_cast<size_t>(numChannels), std::vector<float>(static_cast<size_t>(kScratchChunk), 0.0f));
    discardBuffers.assign(static_cast<size_t>(numChannels), std::vector<float>(static_cast<size_t>(kScratchChunk), 0.0f));
    for (int ch = 0; ch < numChannels; ++ch)
    {
        zeroPadPtrs[ch] = zeroPadBuffers[static_cast<size_t>(ch)].data();
        discardPtrs[ch] = discardBuffers[static_cast<size_t>(ch)].data();
    }

    applyParametersToStretcher();
    if (stretcher)
    {
        try { cachedLatencySamples = static_cast<int>(stretcher->getStartDelay()); }
        catch (...) { cachedLatencySamples = 0; }
    }
    else
    {
        cachedLatencySamples = 0;
    }
    reset();
}

void SpectralEngine::applyParametersToStretcher() noexcept
{
    if (!stretcher)
        return;

    try
    {
        stretcher->setTimeRatio(targetTimeRatio);
        stretcher->setPitchScale(pitchScale);

        if (isProMode)
        {
            const double preserveFrac = std::clamp(static_cast<double>(formantsPercent) / 100.0, 0.0, 1.0);
            const double envNorm = std::clamp((static_cast<double>(formantEnvelope) - 128.0) / 128.0, -1.0, 1.0);
            const double envBias = std::pow(2.0, envNorm * 0.5); // +-6 semitones spectral envelope weighting

            if (preserveFrac >= 0.999 && std::abs(envNorm) < 1e-4)
            {
                // Native R3 automatic formant preservation (1.0 / pitchScale)
                stretcher->setFormantOption(RubberBand::RubberBandStretcher::OptionFormantPreserved);
                stretcher->setFormantScale(0.0);
            }
            else if (preserveFrac <= 0.001 && std::abs(envNorm) < 1e-4)
            {
                stretcher->setFormantOption(RubberBand::RubberBandStretcher::OptionFormantShifted);
                stretcher->setFormantScale(0.0);
            }
            else
            {
                // Continuous 0..100 % formant preservation + Envelope bias via R3 setFormantScale
                const double scale = std::clamp(std::pow(pitchScale, -preserveFrac) * envBias, 0.25, 4.0);
                stretcher->setFormantOption(RubberBand::RubberBandStretcher::OptionFormantPreserved);
                stretcher->setFormantScale(scale);
            }
        }
        else
        {
            stretcher->setFormantOption(RubberBand::RubberBandStretcher::OptionFormantShifted);
            stretcher->setFormantScale(0.0);
        }
    }
    catch (...)
    {
    }
}

void SpectralEngine::reset() noexcept
{
    if (stretcher)
    {
        try
        {
            stretcher->reset();
            applyParametersToStretcher();
            cachedLatencySamples = static_cast<int>(stretcher->getStartDelay());
        }
        catch (...)
        {
            cachedLatencySamples = 0;
        }
    }
    primed = false;
    usedSpectralEngine = false;
    flushing = false;
    finalPadSent = false;
    startDelayRemaining = 0;
    totalInputFramesFed = 0;
    expectedOutputFramesExact = 0.0;
    totalOutputFramesEmitted = 0;
    targetFinalOutputFrames = 0;
    logicalSourceCursor = 0;
}

void SpectralEngine::seek(int64_t sourceSample) noexcept
{
    reset();
    logicalSourceCursor = std::max<int64_t>(0, sourceSample);
}

void SpectralEngine::setTimeRatio(double timeRatio) noexcept
{
    targetTimeRatio = std::isfinite(timeRatio)
        ? std::clamp(timeRatio, kMinStretchTimeRatio, kMaxStretchTimeRatio)
        : 1.0;

    if (stretcher)
    {
        try
        {
            stretcher->setTimeRatio(targetTimeRatio);
            if (!primed)
                cachedLatencySamples = static_cast<int>(stretcher->getStartDelay());
        }
        catch (...)
        {
        }
    }
}

void SpectralEngine::setPitchSemitones(double semitones) noexcept
{
    pitchSemitones = std::isfinite(semitones)
        ? std::clamp(semitones, kMinPitchSemitones, kMaxPitchSemitones)
        : 0.0;
    pitchScale = std::pow(2.0, pitchSemitones / 12.0);
    applyParametersToStretcher();
    if (stretcher && !primed)
    {
        try { cachedLatencySamples = static_cast<int>(stretcher->getStartDelay()); }
        catch (...) {}
    }
}

void SpectralEngine::setFormant(float preservePercent, float envelopeOrShift) noexcept
{
    formantsPercent = std::isfinite(preservePercent) ? std::clamp(preservePercent, 0.0f, 100.0f) : 100.0f;
    formantEnvelope = std::isfinite(envelopeOrShift) ? std::clamp(envelopeOrShift, 0.0f, 256.0f) : 128.0f;
    applyParametersToStretcher();
}

int SpectralEngine::getLatency() const noexcept
{
    return cachedLatencySamples;
}

int SpectralEngine::getRequiredInputSamples(int desiredOutputSamples) const noexcept
{
    if (desiredOutputSamples <= 0)
        return 0;
    if (isBypassActive() && !usedSpectralEngine)
        return desiredOutputSamples;
    return static_cast<int>(std::ceil(static_cast<double>(desiredOutputSamples) / targetTimeRatio)) + 16;
}

bool SpectralEngine::isBypassActive() const noexcept
{
    const bool neutralFormant = !isProMode || std::abs(formantEnvelope - 128.0f) < 0.05f;
    return std::abs(targetTimeRatio - 1.0) < 1e-9
        && std::abs(pitchSemitones) < 1e-9
        && neutralFormant;
}

void SpectralEngine::drainStartDelay() noexcept
{
    if (!stretcher || startDelayRemaining <= 0)
        return;

    try
    {
        while (startDelayRemaining > 0)
        {
            const int avail = stretcher->available();
            if (avail <= 0)
                break;
            const int toDiscard = static_cast<int>(std::min<int64_t>({
                startDelayRemaining,
                static_cast<int64_t>(avail),
                static_cast<int64_t>(kScratchChunk)
            }));
            const size_t got = stretcher->retrieve(discardPtrs, static_cast<size_t>(toDiscard));
            if (got == 0)
                break;
            startDelayRemaining -= static_cast<int64_t>(got);
        }
    }
    catch (...)
    {
        startDelayRemaining = 0;
    }
}

void SpectralEngine::primeStartPadIfNeeded() noexcept
{
    if (primed || !stretcher)
        return;

    try
    {
        applyParametersToStretcher();
        int64_t padRemaining = static_cast<int64_t>(stretcher->getPreferredStartPad());
        startDelayRemaining = static_cast<int64_t>(stretcher->getStartDelay());
        cachedLatencySamples = static_cast<int>(startDelayRemaining);

        while (padRemaining > 0)
        {
            const int chunk = static_cast<int>(std::min<int64_t>(padRemaining, kScratchChunk));
            stretcher->process(zeroPadPtrs, static_cast<size_t>(chunk), false);
            padRemaining -= chunk;
            drainStartDelay();
        }
    }
    catch (...)
    {
        startDelayRemaining = 0;
    }

    primed = true;
}

int SpectralEngine::process(const float* const* inputChannels,
                            int numInputSamples,
                            float* const* outputChannels,
                            int numOutputSamples,
                            int* inputSamplesConsumed) noexcept
{
    if (inputSamplesConsumed != nullptr)
        *inputSamplesConsumed = 0;

    if (!stretcher || numInputSamples < 0 || numOutputSamples < 0)
        return 0;

    if (numInputSamples == 0 && numOutputSamples == 0)
        return 0;

    // Exact bit-identical bypass when running at unity speed, 0 pitch shift, neutral envelope
    if (isBypassActive() && !usedSpectralEngine)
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
        totalInputFramesFed += n;
        expectedOutputFramesExact += static_cast<double>(n);
        totalOutputFramesEmitted += n;
        logicalSourceCursor += n;
        return n;
    }

    // If a previous flush() sent the final EOF marker, R3Stretcher refuses further process() until reset()!
    if (finalPadSent)
        reset();

    usedSpectralEngine = true;
    flushing = false;
    finalPadSent = false;
    primeStartPadIfNeeded();

    int pushed = 0;
    int produced = 0;
    const int maxStep = std::max(64, std::min(maxBlockSize, kScratchChunk));

    try
    {
        while (true)
        {
            // 1. Drain any remaining start delay samples first
            drainStartDelay();

            // 2. Retrieve available output frames up to numOutputSamples
            if (produced < numOutputSamples && startDelayRemaining <= 0)
            {
                const int avail = stretcher->available();
                if (avail > 0)
                {
                    const bool needsDiscard = (outputChannels == nullptr || outputChannels[0] == nullptr
                                               || (numChannels > 1 && outputChannels[1] == nullptr));
                    int toRead = std::min(avail, numOutputSamples - produced);
                    if (needsDiscard)
                        toRead = std::min(toRead, kScratchChunk);
                    float* dstPtrs[2] = {
                        (outputChannels != nullptr && outputChannels[0] != nullptr) ? (outputChannels[0] + produced) : discardPtrs[0],
                        (numChannels > 1 && outputChannels != nullptr && outputChannels[1] != nullptr) ? (outputChannels[1] + produced) : discardPtrs[1]
                    };
                    const size_t got = stretcher->retrieve(dstPtrs, static_cast<size_t>(toRead));
                    produced += static_cast<int>(got);
                    totalOutputFramesEmitted += static_cast<int64_t>(got);
                }
            }

            if (produced >= numOutputSamples && (numOutputSamples > 0 || pushed >= numInputSamples))
                break;

            // 3. Push more input frames if available and output isn't full yet
            if (pushed < numInputSamples && inputChannels != nullptr)
            {
                const bool needsZeroPad = (inputChannels[0] == nullptr
                                           || (numChannels > 1 && inputChannels[1] == nullptr));
                int chunk = std::min(numInputSamples - pushed, maxStep);
                if (needsZeroPad)
                    chunk = std::min(chunk, kScratchChunk);
                const float* srcPtrs[2] = {
                    (inputChannels[0] != nullptr) ? (inputChannels[0] + pushed) : zeroPadPtrs[0],
                    (numChannels > 1 && inputChannels[1] != nullptr) ? (inputChannels[1] + pushed) : zeroPadPtrs[1]
                };
                stretcher->process(srcPtrs, static_cast<size_t>(chunk), false);
                pushed += chunk;
                totalInputFramesFed += chunk;
                expectedOutputFramesExact += static_cast<double>(chunk) * targetTimeRatio;
            }
            else
            {
                break;
            }
        }

        // Final retrieve pass after pushing the last input chunk
        drainStartDelay();
        if (produced < numOutputSamples && startDelayRemaining <= 0)
        {
            const int avail = stretcher->available();
            if (avail > 0)
            {
                const bool needsDiscard = (outputChannels == nullptr || outputChannels[0] == nullptr
                                           || (numChannels > 1 && outputChannels[1] == nullptr));
                int toRead = std::min(avail, numOutputSamples - produced);
                if (needsDiscard)
                    toRead = std::min(toRead, kScratchChunk);
                float* dstPtrs[2] = {
                    (outputChannels != nullptr && outputChannels[0] != nullptr) ? (outputChannels[0] + produced) : discardPtrs[0],
                    (numChannels > 1 && outputChannels != nullptr && outputChannels[1] != nullptr) ? (outputChannels[1] + produced) : discardPtrs[1]
                };
                const size_t got = stretcher->retrieve(dstPtrs, static_cast<size_t>(toRead));
                produced += static_cast<int>(got);
                totalOutputFramesEmitted += static_cast<int64_t>(got);
            }
        }
    }
    catch (...)
    {
        // Zero any unwritten tail and reset safely on next call
        for (int ch = 0; ch < numChannels; ++ch)
        {
            if (outputChannels != nullptr && outputChannels[ch] != nullptr && produced < numOutputSamples)
                std::memset(outputChannels[ch] + produced, 0, static_cast<size_t>(numOutputSamples - produced) * sizeof(float));
        }
        finalPadSent = true;
    }

    if (inputSamplesConsumed != nullptr)
        *inputSamplesConsumed = pushed;
    logicalSourceCursor += pushed;
    return produced;
}

int SpectralEngine::flush(float* const* outputChannels, int maxOutputSamples) noexcept
{
    if (!stretcher || maxOutputSamples <= 0)
        return 0;

    if (!usedSpectralEngine)
        return 0; // Bypass mode already emitted every input sample 1:1

    if (!flushing)
    {
        flushing = true;
        targetFinalOutputFrames = static_cast<int64_t>(std::llround(expectedOutputFramesExact));
    }

    if (totalOutputFramesEmitted >= targetFinalOutputFrames)
        return 0;

    int produced = 0;

    try
    {
        // Feed zero-padded tail in bounded chunks until stretcher has enough frames to finish targetFinalOutputFrames
        int guard = 0;
        while (produced < maxOutputSamples && totalOutputFramesEmitted < targetFinalOutputFrames && guard < 128)
        {
            ++guard;
            drainStartDelay();

            const int64_t remainingWanted = targetFinalOutputFrames - totalOutputFramesEmitted;
            const int avail = stretcher->available();

            if (avail > 0 && startDelayRemaining <= 0)
            {
                const bool needsDiscard = (outputChannels == nullptr || outputChannels[0] == nullptr
                                           || (numChannels > 1 && outputChannels[1] == nullptr));
                int64_t toRead64 = std::min<int64_t>({
                    static_cast<int64_t>(avail),
                    static_cast<int64_t>(maxOutputSamples - produced),
                    remainingWanted
                });
                if (needsDiscard)
                    toRead64 = std::min<int64_t>(toRead64, kScratchChunk);
                const int toRead = static_cast<int>(toRead64);
                float* dstPtrs[2] = {
                    (outputChannels != nullptr && outputChannels[0] != nullptr) ? (outputChannels[0] + produced) : discardPtrs[0],
                    (numChannels > 1 && outputChannels != nullptr && outputChannels[1] != nullptr) ? (outputChannels[1] + produced) : discardPtrs[1]
                };
                const size_t got = stretcher->retrieve(dstPtrs, static_cast<size_t>(toRead));
                produced += static_cast<int>(got);
                totalOutputFramesEmitted += static_cast<int64_t>(got);
                continue;
            }

            if (!finalPadSent)
            {
                // Push enough silent tail to flush R3's internal multi-resolution STFT pipeline cleanly
                const int padChunk = std::min(kScratchChunk, std::max(256, cachedLatencySamples / 2 + 256));
                stretcher->process(zeroPadPtrs, static_cast<size_t>(padChunk), false);
                if (guard >= 32)
                {
                    stretcher->process(zeroPadPtrs, 0, true);
                    finalPadSent = true;
                }
            }
            else
            {
                // Stretcher reached EOF; zero-pad any residual 1-2 sample STFT rounding gap for exact duration
                const int padOut = static_cast<int>(std::min<int64_t>(
                    static_cast<int64_t>(maxOutputSamples - produced),
                    targetFinalOutputFrames - totalOutputFramesEmitted));
                for (int ch = 0; ch < numChannels; ++ch)
                {
                    if (outputChannels != nullptr && outputChannels[ch] != nullptr)
                        std::memset(outputChannels[ch] + produced, 0, static_cast<size_t>(padOut) * sizeof(float));
                }
                produced += padOut;
                totalOutputFramesEmitted += padOut;
                break;
            }
        }
    }
    catch (...)
    {
        finalPadSent = true;
    }

    return produced;
}

} // namespace sluga
