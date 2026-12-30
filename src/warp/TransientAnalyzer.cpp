#include "warp/TransientAnalyzer.h"

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace sluga
{

namespace
{
inline constexpr double kPi = 3.14159265358979323846;

int chooseFftOrderForSampleRate(double sampleRate) noexcept
{
    // Target ~10.6 ms window & ~2.67 ms hop across 44.1-192 kHz
    if (sampleRate >= 150000.0)
        return 11; // 2048 FFT, 512 hop (~2.67 ms @ 192 kHz)
    if (sampleRate >= 75000.0)
        return 10; // 1024 FFT, 256 hop (~2.67 ms @ 96 kHz)
    return 9;      // 512 FFT, 128 hop (~2.67 ms @ 48 kHz, ~2.90 ms @ 44.1 kHz)
}

float computeMedian(std::vector<float>& scratch)
{
    if (scratch.empty())
        return 0.0f;
    const size_t mid = scratch.size() / 2;
    std::nth_element(scratch.begin(), scratch.begin() + static_cast<std::ptrdiff_t>(mid), scratch.end());
    return scratch[mid];
}

// Lightweight YIN periodicity confidence on a slice of mono audio (returns 0..1 tonality score).
float estimateMonophonicPitchClarity(const std::vector<float>& mono, double sampleRate)
{
    if (mono.size() < 2048)
        return 0.0f;

    const int winLen = std::clamp(static_cast<int>(sampleRate * 0.025), 512, 4096); // 25 ms
    const int minLag = std::max(8, static_cast<int>(sampleRate / 1200.0));         // <= 1200 Hz
    const int maxLag = std::min(winLen / 2, static_cast<int>(sampleRate / 50.0));  // >= 50 Hz
    if (maxLag <= minLag + 4 || static_cast<int>(mono.size()) < winLen + maxLag)
        return 0.0f;

    constexpr int kNumProbes = 8;
    const size_t span = mono.size() - static_cast<size_t>(winLen + maxLag);
    double sumClarity = 0.0;
    int activeProbes = 0;

    std::vector<double> diff(static_cast<size_t>(maxLag + 1), 0.0);

    for (int p = 0; p < kNumProbes; ++p)
    {
        const size_t start = (kNumProbes > 1)
            ? (span * static_cast<size_t>(p) / static_cast<size_t>(kNumProbes - 1))
            : 0;

        double energy = 0.0;
        for (int i = 0; i < winLen; ++i)
        {
            const double v = mono[start + static_cast<size_t>(i)];
            energy += v * v;
        }
        if (energy / static_cast<double>(winLen) < 1e-6)
            continue;

        diff[0] = 0.0;
        double runningSum = 0.0;
        double minCmnd = 1.0;

        for (int tau = 1; tau <= maxLag; ++tau)
        {
            double d = 0.0;
            for (int i = 0; i < winLen - maxLag; i += 2) // stride-2 for speed
            {
                const double delta = static_cast<double>(mono[start + static_cast<size_t>(i)])
                                   - static_cast<double>(mono[start + static_cast<size_t>(i + tau)]);
                d += delta * delta;
            }
            runningSum += d;
            const double cmnd = (runningSum > 1e-12) ? (d * static_cast<double>(tau) / runningSum) : 1.0;
            if (tau >= minLag && cmnd < minCmnd)
                minCmnd = cmnd;
        }

        // Low CMND minimum (< 0.12) means strong monophonic periodicity
        const double clarity = std::clamp(1.0 - minCmnd * 2.5, 0.0, 1.0);
        sumClarity += clarity;
        ++activeProbes;
    }

    return (activeProbes > 0) ? static_cast<float>(sumClarity / static_cast<double>(activeProbes)) : 0.0f;
}

// Estimates autocorrelation tempo on a slice [startFrame, endFrame) of the onset function.
struct TempoPeakResult
{
    double bpm = 120.0;
    double confidence = 0.0;
};

TempoPeakResult estimateTempoOnSlice(const std::vector<float>& odf,
                                     size_t startFrame,
                                     size_t endFrame,
                                     double frameRate,
                                     double minBpm,
                                     double maxBpm)
{
    TempoPeakResult res;
    if (endFrame <= startFrame + 32 || frameRate <= 0.0)
        return res;

    const size_t len = endFrame - startFrame;
    const int minLag = std::max(4, static_cast<int>(std::floor(frameRate * 60.0 / maxBpm)));
    const int maxLag = std::min(static_cast<int>(len / 2),
                                static_cast<int>(std::ceil(frameRate * 60.0 / minBpm)));
    if (maxLag <= minLag + 2)
        return res;

    // Mean-centered ODF slice
    double mean = 0.0;
    for (size_t i = startFrame; i < endFrame; ++i)
        mean += static_cast<double>(odf[i]);
    mean /= static_cast<double>(len);

    std::vector<double> centered(len, 0.0);
    double energy = 0.0;
    for (size_t i = 0; i < len; ++i)
    {
        centered[i] = std::max(0.0, static_cast<double>(odf[startFrame + i]) - mean * 0.5);
        energy += centered[i] * centered[i];
    }
    if (energy < 1e-10)
        return res;

    // Compute normalized autocorrelation with perceptual octave prior centered gently around 120 BPM
    std::vector<double> acf(static_cast<size_t>(maxLag + 2), 0.0);
    std::vector<double> weighted(static_cast<size_t>(maxLag + 2), 0.0);

    for (int lag = minLag; lag <= maxLag; ++lag)
    {
        double sum = 0.0;
        const size_t count = len - static_cast<size_t>(lag);
        for (size_t i = 0; i < count; ++i)
            sum += centered[i] * centered[i + static_cast<size_t>(lag)];

        const double normVal = (count > 0) ? (sum / (static_cast<double>(count) * (energy / static_cast<double>(len)))) : 0.0;
        acf[static_cast<size_t>(lag)] = normVal;

        // Add harmonic support (2x period and 0.5x period) to disambiguate true beat pulse
        double harmonicBoost = normVal;
        if (lag * 2 <= maxLag)
        {
            double s2 = 0.0;
            const size_t c2 = len - static_cast<size_t>(lag * 2);
            for (size_t i = 0; i < c2; ++i)
                s2 += centered[i] * centered[i + static_cast<size_t>(lag * 2)];
            harmonicBoost += 0.35 * ((c2 > 0) ? (s2 / (static_cast<double>(c2) * (energy / static_cast<double>(len)))) : 0.0);
        }

        const double candidateBpm = 60.0 * frameRate / static_cast<double>(lag);
        // Gentle log-normal prior around 120 BPM (sigma = 0.55 octaves) to prefer musical beat level over 2x/0.5x
        const double logDist = std::log2(candidateBpm / 120.0);
        const double prior = std::exp(-0.5 * (logDist * logDist) / (0.55 * 0.55));
        weighted[static_cast<size_t>(lag)] = harmonicBoost * (0.75 + 0.25 * prior);
    }

    int bestLag = minLag;
    double bestScore = -1.0;
    double scoreSum = 0.0;
    int scoreCount = 0;

    for (int lag = minLag; lag <= maxLag; ++lag)
    {
        const double v = weighted[static_cast<size_t>(lag)];
        scoreSum += std::max(0.0, v);
        ++scoreCount;
        if (v > bestScore)
        {
            bestScore = v;
            bestLag = lag;
        }
    }

    // Parabolic refinement around bestLag using raw autocorrelation
    double refinedLag = static_cast<double>(bestLag);
    if (bestLag > minLag && bestLag < maxLag)
    {
        const double y0 = acf[static_cast<size_t>(bestLag - 1)];
        const double y1 = acf[static_cast<size_t>(bestLag)];
        const double y2 = acf[static_cast<size_t>(bestLag + 1)];
        const double denom = (y0 - 2.0 * y1 + y2);
        if (std::abs(denom) > 1e-12)
            refinedLag += std::clamp(0.5 * (y0 - y2) / denom, -0.5, 0.5);
    }

    res.bpm = std::clamp(60.0 * frameRate / std::max(1.0, refinedLag), minBpm, maxBpm);

    const double avgScore = (scoreCount > 0) ? (scoreSum / static_cast<double>(scoreCount)) : 0.0;
    const double peakRatio = (avgScore > 1e-9) ? (bestScore / avgScore) : 0.0;
    // Map peak-to-average ratio (~1.0 = flat noise, >= 3.5 = rock-solid pulse) + raw acf strength to [0..1]
    const double rawStrength = std::clamp(acf[static_cast<size_t>(bestLag)], 0.0, 1.0);
    res.confidence = std::clamp(0.55 * std::clamp((peakRatio - 1.1) / 3.0, 0.0, 1.0) + 0.45 * rawStrength, 0.0, 1.0);
    return res;
}

} // namespace

TransientAnalyzer::OnsetFeatureTrack TransientAnalyzer::computeFeatures(const juce::AudioBuffer<float>& buffer,
                                                                        double sampleRate)
{
    OnsetFeatureTrack feat;
    const int numSamples = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();
    if (numSamples <= 0 || numChannels <= 0 || sampleRate <= 0.0)
        return feat;

    const int fftOrder = chooseFftOrderForSampleRate(sampleRate);
    feat.fftSize = 1 << fftOrder;
    feat.hopSize = feat.fftSize / 4;
    feat.frameRate = sampleRate / static_cast<double>(feat.hopSize);

    // 1. Build normalized mono downmix
    feat.monoSignal.resize(static_cast<size_t>(numSamples), 0.0f);
    const float invCh = 1.0f / static_cast<float>(numChannels);
    for (int ch = 0; ch < numChannels; ++ch)
    {
        const float* src = buffer.getReadPointer(ch);
        for (int i = 0; i < numSamples; ++i)
            feat.monoSignal[static_cast<size_t>(i)] += src[i] * invCh;
    }

    const int numFrames = std::max(1, (numSamples + feat.hopSize - 1) / feat.hopSize);
    feat.flux.assign(static_cast<size_t>(numFrames), 0.0f);
    feat.highBandFlux.assign(static_cast<size_t>(numFrames), 0.0f);
    feat.frameRms.assign(static_cast<size_t>(numFrames), 0.0f);
    feat.spectralFlatness.assign(static_cast<size_t>(numFrames), 0.0f);

    // Precompute Hann window
    std::vector<float> window(static_cast<size_t>(feat.fftSize), 0.0f);
    for (int i = 0; i < feat.fftSize; ++i)
        window[static_cast<size_t>(i)] = static_cast<float>(0.5 * (1.0 - std::cos(2.0 * kPi * i / static_cast<double>(feat.fftSize - 1))));

    juce::dsp::FFT fft(fftOrder);
    std::vector<float> fftBuf(static_cast<size_t>(feat.fftSize) * 2, 0.0f);
    const int numBins = feat.fftSize / 2 + 1;
    std::vector<float> prevLogMag(static_cast<size_t>(numBins), 0.0f);

    // Multi-band boundaries: low (<220 Hz), mid (220-2600 Hz), high (>2600 Hz)
    const double binHz = sampleRate / static_cast<double>(feat.fftSize);
    const int lowEndBin = std::clamp(static_cast<int>(std::round(220.0 / binHz)), 1, numBins - 1);
    const int midEndBin = std::clamp(static_cast<int>(std::round(2600.0 / binHz)), lowEndBin + 1, numBins - 1);

    constexpr float kLogCompression = 12.0f;

    for (int f = 0; f < numFrames; ++f)
    {
        // Center analysis window around frame center f * hopSize
        const int centerSample = f * feat.hopSize;
        const int startSample = centerSample - feat.fftSize / 2;

        std::fill(fftBuf.begin(), fftBuf.end(), 0.0f);
        double sqSum = 0.0;
        for (int i = 0; i < feat.fftSize; ++i)
        {
            const int idx = startSample + i;
            const float s = (idx >= 0 && idx < numSamples) ? feat.monoSignal[static_cast<size_t>(idx)] : 0.0f;
            fftBuf[static_cast<size_t>(i)] = s * window[static_cast<size_t>(i)];
            sqSum += static_cast<double>(s) * static_cast<double>(s);
        }
        feat.frameRms[static_cast<size_t>(f)] = static_cast<float>(std::sqrt(sqSum / static_cast<double>(feat.fftSize)));

        fft.performRealOnlyForwardTransform(fftBuf.data(), true);

        double lowFlux = 0.0;
        double midFlux = 0.0;
        double highFlux = 0.0;
        double sumLogMag = 0.0;
        double sumMag = 0.0;

        for (int b = 1; b < numBins; ++b)
        {
            const float re = fftBuf[static_cast<size_t>(b * 2)];
            const float im = fftBuf[static_cast<size_t>(b * 2 + 1)];
            const float mag = std::sqrt(re * re + im * im);
            const float logMag = std::log1p(kLogCompression * mag);

            const float diff = std::max(0.0f, logMag - prevLogMag[static_cast<size_t>(b)]);
            prevLogMag[static_cast<size_t>(b)] = logMag;

            if (b < lowEndBin)
                lowFlux += static_cast<double>(diff);
            else if (b < midEndBin)
                midFlux += static_cast<double>(diff);
            else
                highFlux += static_cast<double>(diff);

            sumLogMag += std::log(static_cast<double>(mag) + 1e-9);
            sumMag += static_cast<double>(mag);
        }

        // Normalize each band by bin count so kick, snare, and hi-hat contribute evenly
        const double lowNorm = lowFlux / static_cast<double>(std::max(1, lowEndBin - 1));
        const double midNorm = midFlux / static_cast<double>(std::max(1, midEndBin - lowEndBin));
        const double highNorm = highFlux / static_cast<double>(std::max(1, numBins - midEndBin));

        const double combined = 0.35 * lowNorm + 0.40 * midNorm + 0.25 * highNorm;
        feat.flux[static_cast<size_t>(f)] = static_cast<float>(combined);
        feat.highBandFlux[static_cast<size_t>(f)] = static_cast<float>(highNorm);

        const int validBins = std::max(1, numBins - 1);
        const double geomMean = std::exp(sumLogMag / static_cast<double>(validBins));
        const double arithMean = sumMag / static_cast<double>(validBins);
        feat.spectralFlatness[static_cast<size_t>(f)] = (arithMean > 1e-9)
            ? static_cast<float>(std::clamp(geomMean / arithMean, 0.0, 1.0))
            : 0.0f;
    }

    // Normalize flux to [0..1] peak scale (preserving silence as 0)
    float maxFlux = 0.0f;
    for (float v : feat.flux)
        maxFlux = std::max(maxFlux, v);
    if (maxFlux > 1e-6f)
    {
        const float invMax = 1.0f / maxFlux;
        for (float& v : feat.flux)
            v *= invMax;
    }

    return feat;
}

int64_t TransientAnalyzer::refineAttackStart(const std::vector<float>& mono,
                                             int64_t approxPeakSample,
                                             int searchBackSamples,
                                             int searchForwardSamples,
                                             double sampleRate) noexcept
{
    const int64_t total = static_cast<int64_t>(mono.size());
    if (total <= 0)
        return 0;

    const int64_t winStart = std::max<int64_t>(0, approxPeakSample - searchBackSamples);
    const int64_t winEnd = std::min<int64_t>(total - 1, approxPeakSample + searchForwardSamples);
    if (winEnd <= winStart)
        return std::clamp<int64_t>(approxPeakSample, 0, total - 1);

    // 1. Find local peak absolute amplitude inside the attack window
    float localPeak = 0.0f;
    int64_t peakIdx = approxPeakSample;
    for (int64_t i = winStart; i <= winEnd; ++i)
    {
        const float a = std::abs(mono[static_cast<size_t>(i)]);
        if (a > localPeak)
        {
            localPeak = a;
            peakIdx = i;
        }
    }
    if (localPeak < 1e-5f)
        return std::clamp<int64_t>(approxPeakSample, 0, total - 1);

    // 2. Compute short ~0.4 ms smoothed amplitude envelope and backtrack from peakIdx
    //    to find where attack energy first rises above 10% of local peak (or minimum floor before attack).
    const int envRadius = std::max(2, static_cast<int>(std::round(sampleRate * 0.00025)));
    const float riseThreshold = localPeak * 0.12f;

    int64_t onsetIdx = peakIdx;
    for (int64_t i = peakIdx; i >= winStart; --i)
    {
        float localEnv = 0.0f;
        const int64_t e0 = std::max<int64_t>(0, i - envRadius);
        const int64_t e1 = std::min<int64_t>(total - 1, i + envRadius);
        for (int64_t j = e0; j <= e1; ++j)
            localEnv = std::max(localEnv, std::abs(mono[static_cast<size_t>(j)]));

        if (localEnv < riseThreshold)
        {
            onsetIdx = std::min(peakIdx, i + 1);
            break;
        }
        onsetIdx = i;
    }

    // 3. Snap within +-0.25 ms to nearest preceding zero-crossing or minimum-magnitude sample for click-free slicing
    const int snapBack = std::max(4, static_cast<int>(std::round(sampleRate * 0.00025)));
    const int64_t snapStart = std::max<int64_t>(0, onsetIdx - snapBack);
    int64_t bestZero = onsetIdx;
    float bestAbs = std::abs(mono[static_cast<size_t>(onsetIdx)]);
    for (int64_t i = onsetIdx; i > snapStart; --i)
    {
        const float cur = mono[static_cast<size_t>(i)];
        const float prev = mono[static_cast<size_t>(i - 1)];
        if ((prev <= 0.0f && cur >= 0.0f) || (prev >= 0.0f && cur <= 0.0f))
        {
            bestZero = (std::abs(prev) < std::abs(cur)) ? (i - 1) : i;
            break;
        }
        if (std::abs(cur) < bestAbs)
        {
            bestAbs = std::abs(cur);
            bestZero = i;
        }
    }

    return std::clamp<int64_t>(bestZero, 0, total - 1);
}

std::vector<TransientCandidate> TransientAnalyzer::detectAndRefineTransients(const OnsetFeatureTrack& feat,
                                                                             double sampleRate,
                                                                             float sensitivity,
                                                                             double minGapMs)
{
    std::vector<TransientCandidate> result;
    const size_t numFrames = feat.flux.size();
    if (numFrames < 3 || feat.monoSignal.empty())
        return result;

    // Check if audio is essentially silent
    float maxRms = 0.0f;
    for (float r : feat.frameRms)
        maxRms = std::max(maxRms, r);
    if (maxRms < 1e-5f)
        return result;

    const float sensNorm = std::clamp(sensitivity, 0.0f, 100.0f) / 100.0f;
    // Higher sensitivity -> lower adaptive threshold multiplier and lower noise floor
    const float madMultiplier = 2.8f - sensNorm * 2.35f; // 2.80 at 0%, 1.625 at 50%, 0.45 at 100%
    const float absFloor = 0.18f - sensNorm * 0.155f;    // 0.18 at 0%, 0.1025 at 50%, 0.025 at 100%

    const int medianHalfWin = std::max(4, static_cast<int>(std::round(0.060 * feat.frameRate))); // +-60 ms context
    const int64_t minGapSamples = std::max<int64_t>(1, static_cast<int64_t>(std::round(sampleRate * (minGapMs / 1000.0))));

    std::vector<float> winScratch;
    winScratch.reserve(static_cast<size_t>(medianHalfWin * 2 + 1));

    const int refineBack = std::max(feat.hopSize * 2, static_cast<int>(std::round(sampleRate * 0.008)));
    const int refineFwd = std::max(feat.hopSize, static_cast<int>(std::round(sampleRate * 0.004)));

    for (size_t f = 0; f < numFrames; ++f)
    {
        const float val = feat.flux[f];
        if (val < absFloor)
            continue;

        // Local maximum check (allow f == 0 if strong initial transient at clip start!)
        const bool greaterLeft = (f == 0) ? true : (val >= feat.flux[f - 1]);
        const bool greaterRight = (f + 1 == numFrames) ? true : (val > feat.flux[f + 1]);
        if (!greaterLeft || !greaterRight)
            continue;

        // Adaptive median + mean absolute deviation threshold
        winScratch.clear();
        const int f0 = std::max(0, static_cast<int>(f) - medianHalfWin);
        const int f1 = std::min(static_cast<int>(numFrames) - 1, static_cast<int>(f) + medianHalfWin);
        for (int k = f0; k <= f1; ++k)
            winScratch.push_back(feat.flux[static_cast<size_t>(k)]);

        const float med = computeMedian(winScratch);
        float madSum = 0.0f;
        for (float v : winScratch)
            madSum += std::abs(v - med);
        const float meanDev = madSum / static_cast<float>(std::max<size_t>(1, winScratch.size()));

        const float threshold = std::max(absFloor, med + madMultiplier * std::max(meanDev, 0.02f));
        const float minContrast = 0.16f - sensNorm * 0.12f; // rejects steady broadband noise/pad ripple
        if (val < threshold || (val - med) < minContrast)
            continue;

        // Refine approximate frame center down to exact sub-millisecond waveform attack onset
        const int64_t approxSample = static_cast<int64_t>(f) * static_cast<int64_t>(feat.hopSize);
        const int64_t refinedSample = refineAttackStart(feat.monoSignal, approxSample, refineBack, refineFwd, sampleRate);

        if (!result.empty() && (refinedSample - result.back().samplePosition) < minGapSamples)
        {
            // Keep the stronger hit if two triggers fall inside refractory gap
            if (val > result.back().strength)
                result.back() = { refinedSample, std::clamp(val, 0.0f, 1.0f) };
            continue;
        }

        result.push_back({ refinedSample, std::clamp(val, 0.0f, 1.0f) });
    }

    return result;
}

void TransientAnalyzer::estimateTempoAndStability(const OnsetFeatureTrack& feat,
                                                  const Config& config,
                                                  AnalysisSummary& outSummary)
{
    const size_t n = feat.flux.size();
    if (n < 64)
    {
        outSummary.estimatedBpm = 120.0;
        outSummary.bpmConfidence = 0.0;
        outSummary.halfTimeBpm = 60.0;
        outSummary.doubleTimeBpm = 240.0;
        outSummary.variableTempoDetected = false;
        return;
    }

    const TempoPeakResult globalRes = estimateTempoOnSlice(feat.flux, 0, n, feat.frameRate, config.minBpm, config.maxBpm);
    outSummary.estimatedBpm = globalRes.bpm;
    outSummary.bpmConfidence = globalRes.confidence;
    outSummary.halfTimeBpm = std::max(kMinProjectBpm, globalRes.bpm * 0.5);
    outSummary.doubleTimeBpm = std::min(kMaxProjectBpm, globalRes.bpm * 2.0);
    outSummary.variableTempoDetected = false;

    // Detect variable tempo (live drummer / rubato) using sliding ~4.5 second analysis windows
    const size_t winFrames = static_cast<size_t>(std::round(4.5 * feat.frameRate));
    const size_t stepFrames = static_cast<size_t>(std::round(2.0 * feat.frameRate));

    if (n >= winFrames + stepFrames)
    {
        std::vector<double> localBpms;
        for (size_t s = 0; s + winFrames <= n; s += stepFrames)
        {
            const auto local = estimateTempoOnSlice(feat.flux, s, s + winFrames, feat.frameRate,
                                                    std::max(config.minBpm, globalRes.bpm * 0.65),
                                                    std::min(config.maxBpm, globalRes.bpm * 1.45));
            if (local.confidence >= 0.30)
                localBpms.push_back(local.bpm);
        }

        if (localBpms.size() >= 3)
        {
            double minLocal = localBpms.front();
            double maxLocal = localBpms.front();
            for (double b : localBpms)
            {
                minLocal = std::min(minLocal, b);
                maxLocal = std::max(maxLocal, b);
            }
            if ((maxLocal - minLocal) > 3.0)
                outSummary.variableTempoDetected = true;
        }
    }

    // Secondary check on inter-onset intervals of strong transients (catches shorter tempo drifts < 8s too)
    if (!outSummary.variableTempoDetected && outSummary.transients.size() >= 8)
    {
        const double expectedBeatSec = 60.0 / outSummary.estimatedBpm;
        std::vector<double> beatBpms;
        for (size_t i = 1; i < outSummary.transients.size(); ++i)
        {
            const double dt = static_cast<double>(outSummary.transients[i].samplePosition
                                                - outSummary.transients[i - 1].samplePosition)
                            / (feat.frameRate * static_cast<double>(feat.hopSize));
            if (dt > expectedBeatSec * 0.65 && dt < expectedBeatSec * 1.45)
                beatBpms.push_back(60.0 / dt);
        }
        if (beatBpms.size() >= 6)
        {
            // Compare smoothed early tempo vs middle vs late tempo
            const size_t third = beatBpms.size() / 3;
            auto avgSlice = [&](size_t a, size_t b) {
                double s = 0.0;
                for (size_t k = a; k < b; ++k) s += beatBpms[k];
                return s / static_cast<double>(std::max<size_t>(1, b - a));
            };
            const double early = avgSlice(0, third);
            const double mid = avgSlice(third, 2 * third);
            const double late = avgSlice(2 * third, beatBpms.size());
            const double spread = std::max({ early, mid, late }) - std::min({ early, mid, late });
            if (spread > 3.5)
                outSummary.variableTempoDetected = true;
        }
    }
}

void TransientAnalyzer::classifyMaterial(const OnsetFeatureTrack& feat,
                                         const std::vector<TransientCandidate>& transients,
                                         double sampleRate,
                                         AnalysisSummary& outSummary)
{
    if (feat.monoSignal.empty() || feat.frameRms.empty())
    {
        outSummary.materialKind = AudioMaterialKind::Unknown;
        outSummary.suggestedMode = WarpMode::Complex;
        return;
    }

    const double durationSec = static_cast<double>(feat.monoSignal.size()) / sampleRate;
    const double transientRatePerSec = (durationSec > 0.05)
        ? (static_cast<double>(transients.size()) / durationSec)
        : 0.0;

    // 1. Crest factor & RMS variability (drums have high peak-to-RMS crest & spiky RMS envelope)
    double sumSq = 0.0;
    float absPeak = 0.0f;
    for (float s : feat.monoSignal)
    {
        sumSq += static_cast<double>(s) * static_cast<double>(s);
        absPeak = std::max(absPeak, std::abs(s));
    }
    const double totalRms = std::sqrt(sumSq / static_cast<double>(feat.monoSignal.size()));
    const double crestFactor = (totalRms > 1e-6) ? (static_cast<double>(absPeak) / totalRms) : 1.0;

    // 2. Average spectral flatness & RMS modulation ratio
    double sumFlat = 0.0;
    double meanRms = 0.0;
    int activeFrames = 0;
    for (size_t i = 0; i < feat.frameRms.size(); ++i)
    {
        if (feat.frameRms[i] > totalRms * 0.15)
        {
            sumFlat += static_cast<double>(feat.spectralFlatness[i]);
            ++activeFrames;
        }
        meanRms += static_cast<double>(feat.frameRms[i]);
    }
    meanRms /= static_cast<double>(feat.frameRms.size());
    const double avgFlatness = (activeFrames > 0) ? (sumFlat / static_cast<double>(activeFrames)) : 0.0;

    double rmsVar = 0.0;
    for (float r : feat.frameRms)
    {
        const double d = static_cast<double>(r) - meanRms;
        rmsVar += d * d;
    }
    const double rmsCv = (meanRms > 1e-6) ? (std::sqrt(rmsVar / static_cast<double>(feat.frameRms.size())) / meanRms) : 0.0;

    // 3. Monophonic pitch clarity via YIN CMND
    const float pitchClarity = estimateMonophonicPitchClarity(feat.monoSignal, sampleRate);

    // 4. Decision tree mapping acoustic descriptors -> AudioMaterialKind & Auto WarpMode
    //    - Monophonic tonal (vocal, bass, solo synth/brass): high YIN clarity + low spectral flatness
    //    - Percussive (drums, loops): spiky envelope (high crest / rmsCv) + strong transient density + low sustained pitch clarity
    //    - Ambient / Texture (pads, drones, noise): low transient rate, smooth RMS envelope, or high spectral flatness without drums
    //    - Polyphonic Mix: broadband harmonic + rhythmic content -> Complex (or ComplexPro when tonal+broadband)
    if (pitchClarity >= 0.72f && rmsCv < 0.85 && avgFlatness < 0.25)
    {
        outSummary.materialKind = AudioMaterialKind::MonophonicTonal;
        outSummary.suggestedMode = WarpMode::Tones;
    }
    else if ((transientRatePerSec >= 1.2 && (rmsCv >= 0.55 || crestFactor >= 5.0) && pitchClarity < 0.55f)
             || (transientRatePerSec >= 2.0 && rmsCv >= 0.45 && pitchClarity < 0.65f))
    {
        outSummary.materialKind = AudioMaterialKind::Percussive;
        outSummary.suggestedMode = WarpMode::Beats;
    }
    else if ((avgFlatness >= 0.35 && rmsCv < 0.30 && pitchClarity < 0.50f)
             || (transientRatePerSec < 0.9 && rmsCv < 0.35 && pitchClarity < 0.55f))
    {
        outSummary.materialKind = AudioMaterialKind::AmbientTexture;
        outSummary.suggestedMode = WarpMode::Texture;
    }
    else
    {
        outSummary.materialKind = AudioMaterialKind::PolyphonicMix;
        outSummary.suggestedMode = WarpMode::Complex;
    }
}

AnalysisSummary TransientAnalyzer::analyze(const juce::AudioBuffer<float>& buffer,
                                           double sampleRate,
                                           const Config& config)
{
    AnalysisSummary summary;
    if (buffer.getNumSamples() <= 0 || buffer.getNumChannels() <= 0 || sampleRate <= 0.0)
        return summary;

    const auto feat = computeFeatures(buffer, sampleRate);
    summary.transients = detectAndRefineTransients(feat, sampleRate, config.sensitivity, config.minTransientGapMs);
    estimateTempoAndStability(feat, config, summary);
    classifyMaterial(feat, summary.transients, sampleRate, summary);
    return summary;
}

AnalysisSummary TransientAnalyzer::analyze(const juce::AudioBuffer<float>& buffer,
                                           double sampleRate,
                                           float sensitivity)
{
    Config cfg;
    cfg.sensitivity = sensitivity;
    return analyze(buffer, sampleRate, cfg);
}

AnalysisSummary TransientAnalyzer::analyzeDrumGroup(const std::vector<const juce::AudioBuffer<float>*>& trackBuffers,
                                                    double sampleRate,
                                                    const Config& config)
{
    AnalysisSummary summary;
    if (trackBuffers.empty() || sampleRate <= 0.0)
        return summary;

    int maxSamples = 0;
    for (const auto* buf : trackBuffers)
        if (buf != nullptr)
            maxSamples = std::max(maxSamples, buf->getNumSamples());

    if (maxSamples <= 0)
        return summary;

    // Combine normalized per-track onset functions + composite waveform so Kick, Snare, Hats, and Overheads
    // all contribute equally and produce ONE shared phase-locked set of transients & WarpMap markers.
    OnsetFeatureTrack composite;
    bool initialized = false;
    int validTracks = 0;

    for (const auto* buf : trackBuffers)
    {
        if (buf == nullptr || buf->getNumSamples() <= 0 || buf->getNumChannels() <= 0)
            continue;

        const auto trFeat = computeFeatures(*buf, sampleRate);
        if (!initialized)
        {
            composite.hopSize = trFeat.hopSize;
            composite.fftSize = trFeat.fftSize;
            composite.frameRate = trFeat.frameRate;
            const int totalFrames = std::max(1, (maxSamples + composite.hopSize - 1) / composite.hopSize);
            composite.flux.assign(static_cast<size_t>(totalFrames), 0.0f);
            composite.highBandFlux.assign(static_cast<size_t>(totalFrames), 0.0f);
            composite.frameRms.assign(static_cast<size_t>(totalFrames), 0.0f);
            composite.spectralFlatness.assign(static_cast<size_t>(totalFrames), 0.0f);
            composite.monoSignal.assign(static_cast<size_t>(maxSamples), 0.0f);
            initialized = true;
        }

        // Track peak normalization so quiet snare/hat mics aren't drowned out by a loud kick mic
        float peakAmp = 0.0f;
        for (float s : trFeat.monoSignal)
            peakAmp = std::max(peakAmp, std::abs(s));
        const float normGain = (peakAmp > 1e-5f) ? (1.0f / peakAmp) : 0.0f;

        for (size_t i = 0; i < trFeat.monoSignal.size() && i < composite.monoSignal.size(); ++i)
            composite.monoSignal[i] += trFeat.monoSignal[i] * normGain;

        for (size_t f = 0; f < trFeat.flux.size() && f < composite.flux.size(); ++f)
        {
            // Max-blend flux across mics preserves crisp isolated drum hits across the kit
            composite.flux[f] = std::max(composite.flux[f], trFeat.flux[f]);
            composite.highBandFlux[f] = std::max(composite.highBandFlux[f], trFeat.highBandFlux[f]);
            composite.frameRms[f] += trFeat.frameRms[f];
            composite.spectralFlatness[f] += trFeat.spectralFlatness[f];
        }
        ++validTracks;
    }

    if (validTracks <= 0)
        return summary;

    const float invTracks = 1.0f / static_cast<float>(validTracks);
    for (float& s : composite.monoSignal)
        s *= invTracks;
    for (float& r : composite.frameRms)
        r *= invTracks;
    for (float& sf : composite.spectralFlatness)
        sf *= invTracks;

    summary.transients = detectAndRefineTransients(composite, sampleRate, config.sensitivity, config.minTransientGapMs);
    estimateTempoAndStability(composite, config, summary);
    summary.materialKind = AudioMaterialKind::Percussive;
    summary.suggestedMode = WarpMode::Beats;
    return summary;
}

WarpMap TransientAnalyzer::buildAutoWarpMap(const AnalysisSummary& summary,
                                            int64_t totalSourceSamples,
                                            double sampleRate,
                                            double bpmOverride,
                                            bool lockBounds)
{
    const double baseBpm = (bpmOverride > 0.0)
        ? std::clamp(bpmOverride, kMinProjectBpm, kMaxProjectBpm)
        : std::clamp(summary.estimatedBpm, kMinProjectBpm, kMaxProjectBpm);

    WarpMap map(totalSourceSamples, sampleRate, baseBpm);

    if (totalSourceSamples <= 0 || sampleRate <= 0.0)
    {
        map.setBoundsLocked(lockBounds, false);
        return map;
    }

    const double nominalSamplesPerBeat = (60.0 / baseBpm) * sampleRate;

    // Constant tempo: anchor phase to first strong transient (if near start) with clean 2-marker linear map
    if (!summary.variableTempoDetected || summary.transients.size() < 4)
    {
        map.initializeLinear(totalSourceSamples, sampleRate, baseBpm, 0.0, lockBounds);
        return map;
    }

    // Variable tempo (live drummer): track beat positions greedily/dynamically across detected transients
    std::vector<WarpMarker> markers;
    int64_t firstSample = summary.transients.front().samplePosition;
    double currentBeat = (firstSample > static_cast<int64_t>(sampleRate * 0.02))
        ? (static_cast<double>(firstSample) / nominalSamplesPerBeat)
        : 0.0;

    if (firstSample > 0)
    {
        markers.push_back({ 0, 0.0, lockBounds });
        if (currentBeat < WarpMap::kMinBeatSeparation)
            currentBeat = static_cast<double>(firstSample) / nominalSamplesPerBeat;
    }

    markers.push_back({ firstSample, currentBeat, false });
    double localSpb = nominalSamplesPerBeat;
    int64_t lastBeatSample = firstSample;

    // Walk forward beat-by-beat, snapping each predicted beat to the strongest transient inside +-35% window
    while (true)
    {
        const double predictedSample = static_cast<double>(lastBeatSample) + localSpb;
        if (predictedSample >= static_cast<double>(totalSourceSamples) - localSpb * 0.25)
            break;

        const double searchTol = localSpb * 0.35;
        int bestIdx = -1;
        double bestScore = -1.0;

        for (size_t i = 0; i < summary.transients.size(); ++i)
        {
            const int64_t ts = summary.transients[i].samplePosition;
            if (ts <= lastBeatSample + static_cast<int64_t>(localSpb * 0.5))
                continue;
            const double dist = std::abs(static_cast<double>(ts) - predictedSample);
            if (dist <= searchTol)
            {
                const double prox = 1.0 - (dist / searchTol);
                const double score = prox * 0.65 + static_cast<double>(summary.transients[i].strength) * 0.35;
                if (score > bestScore)
                {
                    bestScore = score;
                    bestIdx = static_cast<int>(i);
                }
            }
        }

        currentBeat += 1.0;
        int64_t nextBeatSample = static_cast<int64_t>(std::llround(predictedSample));
        if (bestIdx >= 0)
        {
            nextBeatSample = summary.transients[static_cast<size_t>(bestIdx)].samplePosition;
            const double observedSpb = static_cast<double>(nextBeatSample - lastBeatSample);
            // Smoothly adapt local tempo period within +-35% of nominal so rubato/drummer drift is tracked cleanly
            const double clampedSpb = std::clamp(observedSpb, nominalSamplesPerBeat * 0.65, nominalSamplesPerBeat * 1.45);
            localSpb = 0.60 * localSpb + 0.40 * clampedSpb;
        }

        if (nextBeatSample > markers.back().sourceSample && nextBeatSample < totalSourceSamples)
        {
            markers.push_back({ nextBeatSample, currentBeat, false });
            lastBeatSample = nextBeatSample;
        }
        else
        {
            break;
        }
    }

    // Ensure clip end marker exists
    if (markers.back().sourceSample < totalSourceSamples)
    {
        const double tailBeats = static_cast<double>(totalSourceSamples - markers.back().sourceSample) / localSpb;
        markers.push_back({ totalSourceSamples,
                            markers.back().beatPosition + std::max(WarpMap::kMinBeatSeparation, tailBeats),
                            lockBounds });
    }

    if (!map.setMarkers(markers, sampleRate, baseBpm, false))
        map.initializeLinear(totalSourceSamples, sampleRate, baseBpm, 0.0, lockBounds);
    else
        map.setBoundsLocked(lockBounds, false);

    return map;
}

std::vector<int64_t> TransientAnalyzer::extractTransientSamples(const AnalysisSummary& summary)
{
    std::vector<int64_t> samples;
    samples.reserve(summary.transients.size());
    for (const auto& t : summary.transients)
        samples.push_back(t.samplePosition);
    return samples;
}

int64_t TransientAnalyzer::refineManualTransientSample(const juce::AudioBuffer<float>& buffer,
                                                       double sampleRate,
                                                       int64_t approxSample,
                                                       double searchWindowMs) noexcept
{
    const int total = buffer.getNumSamples();
    const int numCh = buffer.getNumChannels();
    if (total <= 0 || numCh <= 0)
        return 0;

    const int64_t clampedApprox = std::clamp<int64_t>(approxSample, 0, static_cast<int64_t>(total - 1));
    const double safeSr = (std::isfinite(sampleRate) && sampleRate >= 8000.0) ? sampleRate : 48000.0;
    const int radius = std::max(8, static_cast<int>(std::llround(safeSr * std::clamp(searchWindowMs, 1.0, 40.0) * 0.001)));

    const int64_t winStart = std::max<int64_t>(0, clampedApprox - radius);
    const int64_t winEnd = std::min<int64_t>(static_cast<int64_t>(total - 1), clampedApprox + radius);
    if (winEnd <= winStart)
        return clampedApprox;

    const float invCh = 1.0f / static_cast<float>(numCh);
    auto monoAt = [&](int64_t idx) noexcept -> float {
        float sum = 0.0f;
        const int sIdx = static_cast<int>(idx);
        for (int ch = 0; ch < numCh; ++ch)
        {
            const float v = buffer.getSample(ch, sIdx);
            if (std::isfinite(v))
                sum += v;
        }
        return sum * invCh;
    };

    // 1. Find local peak amplitude inside +-searchWindowMs around the clicked sample
    float localPeak = 0.0f;
    int64_t peakIdx = clampedApprox;
    for (int64_t i = winStart; i <= winEnd; ++i)
    {
        const float a = std::abs(monoAt(i));
        if (a > localPeak)
        {
            localPeak = a;
            peakIdx = i;
        }
    }
    if (localPeak < 1e-4f)
        return clampedApprox;

    // 2. Backtrack from peak to where short envelope first crosses 14% of peak (attack onset)
    const int envRadius = std::max(2, static_cast<int>(std::llround(safeSr * 0.00025)));
    const float riseThreshold = localPeak * 0.14f;
    int64_t onsetIdx = peakIdx;
    for (int64_t i = peakIdx; i >= winStart; --i)
    {
        float localEnv = 0.0f;
        const int64_t e0 = std::max<int64_t>(0, i - envRadius);
        const int64_t e1 = std::min<int64_t>(static_cast<int64_t>(total - 1), i + envRadius);
        for (int64_t j = e0; j <= e1; ++j)
            localEnv = std::max(localEnv, std::abs(monoAt(j)));

        if (localEnv < riseThreshold)
        {
            onsetIdx = std::min(peakIdx, i + 1);
            break;
        }
        onsetIdx = i;
    }

    // 3. Snap within +-0.25 ms to nearest preceding zero-crossing for click-free Beats slicing
    const int snapBack = std::max(4, static_cast<int>(std::llround(safeSr * 0.00025)));
    const int64_t snapStart = std::max<int64_t>(0, onsetIdx - snapBack);
    int64_t bestZero = onsetIdx;
    float bestAbs = std::abs(monoAt(onsetIdx));
    for (int64_t i = onsetIdx; i > snapStart; --i)
    {
        const float cur = monoAt(i);
        const float prev = monoAt(i - 1);
        if ((prev <= 0.0f && cur >= 0.0f) || (prev >= 0.0f && cur <= 0.0f))
        {
            bestZero = (std::abs(prev) < std::abs(cur)) ? (i - 1) : i;
            break;
        }
        if (std::abs(cur) < bestAbs)
        {
            bestAbs = std::abs(cur);
            bestZero = i;
        }
    }

    return std::clamp<int64_t>(bestZero, 0, static_cast<int64_t>(total - 1));
}

std::vector<TransientCandidate> TransientAnalyzer::mergeManualTransients(
    std::vector<TransientCandidate> autoTransients,
    const std::vector<TransientCandidate>& existingTransients,
    double sampleRate,
    double mergeGapMs)
{
    const double safeSr = (std::isfinite(sampleRate) && sampleRate >= 8000.0) ? sampleRate : 48000.0;
    const int64_t gapSamples = std::max<int64_t>(8, static_cast<int64_t>(std::llround(safeSr * std::clamp(mergeGapMs, 1.0, 50.0) * 0.001)));

    std::vector<TransientCandidate> manuals;
    for (const auto& t : existingTransients)
    {
        if (t.userCreated && t.samplePosition >= 0)
            manuals.push_back(t);
    }

    if (manuals.empty())
        return autoTransients;

    // Remove auto-detected transients that collide closely with a user-placed manual transient (user wins!)
    autoTransients.erase(
        std::remove_if(autoTransients.begin(), autoTransients.end(),
                       [&](const TransientCandidate& a) {
                           for (const auto& m : manuals)
                           {
                               if (std::abs(a.samplePosition - m.samplePosition) <= gapSamples)
                                   return true;
                           }
                           return false;
                       }),
        autoTransients.end());

    for (const auto& m : manuals)
        autoTransients.push_back(m);

    std::sort(autoTransients.begin(), autoTransients.end(),
              [](const TransientCandidate& a, const TransientCandidate& b) {
                  if (a.samplePosition != b.samplePosition)
                      return a.samplePosition < b.samplePosition;
                  return a.userCreated && !b.userCreated;
              });

    return autoTransients;
}

} // namespace sluga
