#include "WarpBenchAndSamples.h"
#include "engine/AudioEngine.h"
#include "model/ProjectSerializer.h"
#include "services/ExportService.h"
#include "services/PreferencesManager.h"
#include "ui/WarpEditor.h"
#include "warp/AudioQuantizer.h"
#include "warp/BeatsEngine.h"
#include "warp/ClipWarpPlayer.h"
#include "warp/IStretchEngine.h"
#include "warp/RePitchEngine.h"
#include "warp/SpectralEngine.h"
#include "warp/StretchCache.h"
#include "warp/TempoMap.h"
#include "warp/TextureEngine.h"
#include "warp/TonesEngine.h"
#include "warp/TransientAnalyzer.h"
#include "warp/WarpMap.h"
#include "warp/WarpTypes.h"

#include <juce_dsp/juce_dsp.h>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

using namespace sluga;

namespace
{

constexpr double kTwoPi = 6.28318530717958647692;
int gFailures = 0;

void check(bool cond, const char* msg, const std::string& detail = {})
{
    if (cond)
    {
        std::cout << "[PASS] " << msg << "\n";
    }
    else
    {
        std::cerr << "[FAIL] " << msg;
        if (!detail.empty())
            std::cerr << " -> " << detail;
        std::cerr << "\n";
        ++gFailures;
    }
}

juce::AudioBuffer<float> makeSineBuffer(int numChannels, int numSamples, double sampleRate, double freqHz, float amp = 0.7f)
{
    juce::AudioBuffer<float> buf(numChannels, numSamples);
    for (int i = 0; i < numSamples; ++i)
    {
        const float v = amp * static_cast<float>(std::sin(kTwoPi * freqHz * static_cast<double>(i) / sampleRate));
        for (int ch = 0; ch < numChannels; ++ch)
            buf.setSample(ch, i, v);
    }
    return buf;
}

// Measures fundamental frequency of a steady sinusoid via interpolated positive zero-crossings
// over the middle 70% of the buffer (ignoring edge fade/transients).
double measureSineFrequencyHz(const float* data, int numSamples, double sampleRate)
{
    const int start = numSamples * 15 / 100;
    const int end = numSamples * 85 / 100;
    if (end - start < 32)
        return 0.0;

    double firstCrossing = -1.0;
    double lastCrossing = -1.0;
    int numCrossings = 0;

    for (int i = start + 1; i < end; ++i)
    {
        const float prev = data[i - 1];
        const float curr = data[i];
        if (prev <= 0.0f && curr > 0.0f)
        {
            const double frac = static_cast<double>(-prev) / static_cast<double>(curr - prev);
            const double exactPos = static_cast<double>(i - 1) + frac;
            if (numCrossings == 0)
                firstCrossing = exactPos;
            lastCrossing = exactPos;
            ++numCrossings;
        }
    }

    if (numCrossings < 2 || lastCrossing <= firstCrossing)
        return 0.0;

    const double avgPeriodSamples = (lastCrossing - firstCrossing) / static_cast<double>(numCrossings - 1);
    return sampleRate / avgPeriodSamples;
}

double frequencyErrorCents(double measuredHz, double expectedHz)
{
    if (measuredHz <= 0.0 || expectedHz <= 0.0)
        return 1e9;
    return std::abs(1200.0 * std::log2(measuredHz / expectedHz));
}

double measureInteriorRmsDb(const float* data, int numSamples)
{
    const int start = numSamples * 15 / 100;
    const int end = numSamples * 85 / 100;
    if (end <= start)
        return -140.0;
    double sumSq = 0.0;
    for (int i = start; i < end; ++i)
        sumSq += static_cast<double>(data[i]) * static_cast<double>(data[i]);
    const double rms = std::sqrt(sumSq / static_cast<double>(end - start));
    return 20.0 * std::log10(std::max(rms, 1e-7));
}

bool bufferAllFinite(const juce::AudioBuffer<float>& buf)
{
    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
    {
        const float* p = buf.getReadPointer(ch);
        for (int i = 0; i < buf.getNumSamples(); ++i)
            if (!std::isfinite(p[i]))
                return false;
    }
    return true;
}

void runTempoMapTests()
{
    // 1. Constant BPM conversions
    {
        TempoMap tm(120.0);
        check(std::abs(tm.beatToSeconds(4.0) - 2.0) < 1e-12
                  && std::abs(tm.secondsToBeat(2.0) - 4.0) < 1e-12,
              "TempoMap: constant 120 BPM beat <-> seconds exact");
    }

    // 2. Step tempo map (0: 120, 4: 150, 8: 90)
    {
        std::vector<TempoEvent> ev { { 0.0, 120.0 }, { 4.0, 150.0 }, { 8.0, 90.0 } };
        TempoMap tm(ev);
        // [0..4] @ 120 = 2.0s; [4..8] @ 150 = 1.6s; [8..11] @ 90 = 2.0s -> total 5.6s
        const double secAt11 = tm.beatToSeconds(11.0);
        const double roundTripBeat = tm.secondsToBeat(secAt11);
        check(std::abs(secAt11 - 5.6) < 1e-12 && std::abs(roundTripBeat - 11.0) < 1e-11,
              "TempoMap: stepped tempo changes integrate and invert accurately");
    }

    // 3. Linear BPM ramp analytical integral vs high-res numerical integration
    {
        std::vector<TempoMapPoint> pts {
            { 0.0, 100.0, true },
            { 8.0, 160.0, false },
            { 12.0, 120.0, false }
        };
        TempoMap tm(pts);

        // Numerical midpoint integral of 60 / bpm(b) over [0, 8]
        constexpr int kSteps = 100000;
        const double db = 8.0 / static_cast<double>(kSteps);
        double numSec = 0.0;
        for (int i = 0; i < kSteps; ++i)
        {
            const double b = (static_cast<double>(i) + 0.5) * db;
            const double bpm = 100.0 + (b / 8.0) * 60.0;
            numSec += (60.0 / bpm) * db;
        }

        const double exactSec = tm.beatToSeconds(8.0);
        const double invBeat = tm.secondsToBeat(tm.beatToSeconds(5.37));
        check(std::abs(exactSec - numSec) < 1e-7 && std::abs(invBeat - 5.37) < 1e-10,
              "TempoMap: linear BPM ramp analytical integral & inverse match exact solution");
    }

    // 4. 10-minute (600 s) zero-drift across 44.1 / 48 / 96 / 192 kHz
    {
        std::vector<TempoMapPoint> pts {
            { 0.0, 128.0, true },
            { 64.0, 134.0, false },
            { 256.0, 118.0, true },
            { 320.0, 124.0, false }
        };
        TempoMap tm(pts);
        const double sampleRates[4] = { 44100.0, 48000.0, 96000.0, 192000.0 };
        double maxSampleDrift = 0.0;
        for (double sr : sampleRates)
        {
            const double sampleAt10Min = 600.0 * sr;
            const double beatAt10Min = tm.sampleToBeat(sampleAt10Min, sr);
            const double backToSample = tm.beatToSample(beatAt10Min, sr);
            maxSampleDrift = std::max(maxSampleDrift, std::abs(backToSample - sampleAt10Min));
        }
        check(maxSampleDrift < 1e-6,
              "TempoMap: zero drift after 10 minutes across 44.1-192 kHz",
              "maxSampleDrift=" + std::to_string(maxSampleDrift));
    }
}

void runWarpMapTests()
{
    constexpr double kSr = 48000.0;
    constexpr int64_t kFourBeatsSamples = 96000; // 2 seconds = 4 beats @ 120 BPM

    // 1. Initialization & strict monotonicity validation
    {
        WarpMap wm(kFourBeatsSamples, kSr, 120.0);
        check(wm.isValid() && wm.size() == 2
                  && std::abs(wm.sourceToBeat(48000.0) - 2.0) < 1e-12
                  && std::abs(wm.beatToSource(3.0) - 72000.0) < 1e-9,
              "WarpMap: linear initialization and bidirectional interpolation exact");

        // Reject non-monotonic marker sets
        WarpMap bad;
        const bool rejectedDupSample = !bad.setMarkers({ { 0, 0.0 }, { 1000, 1.0 }, { 1000, 2.0 } }, kSr, 120.0, false);
        const bool rejectedBackBeat = !bad.setMarkers({ { 0, 0.0 }, { 1000, 2.0 }, { 2000, 1.5 } }, kSr, 120.0, false);
        check(rejectedDupSample && rejectedBackBeat,
              "WarpMap: rejects non-monotonic sourceSample or beatPosition pairs");
    }

    // 2. Local edit isolation (moving 1 marker ONLY affects its 2 adjacent segments)
    {
        WarpMap wm(kFourBeatsSamples, kSr, 120.0);
        wm.addMarkerAtSource(24000); // index 1 -> beat 1.0
        wm.addMarkerAtSource(48000); // index 2 -> beat 2.0
        wm.addMarkerAtSource(72000); // index 3 -> beat 3.0
        check(wm.size() == 5 && wm.isValid(), "WarpMap: adding interior markers preserves monotonicity");

        const double beforeSeg0 = wm.sourceToBeat(12000.0);
        const double beforeSeg3 = wm.sourceToBeat(84000.0);

        const bool moved = wm.moveMarkerBeat(2, 2.35);
        const double afterSeg0 = wm.sourceToBeat(12000.0);
        const double afterSeg1 = wm.sourceToBeat(36000.0); // midpoint of [1.0, 2.35] = 1.675
        const double afterSeg2 = wm.sourceToBeat(60000.0); // midpoint of [2.35, 3.0] = 2.675
        const double afterSeg3 = wm.sourceToBeat(84000.0);

        check(moved && wm.isValid()
                  && std::abs(afterSeg0 - beforeSeg0) < 1e-12
                  && std::abs(afterSeg3 - beforeSeg3) < 1e-12
                  && std::abs(afterSeg1 - 1.675) < 1e-12
                  && std::abs(afterSeg2 - 2.675) < 1e-12,
              "WarpMap: moving a marker modifies ONLY the two adjacent segments");

        // Exact round-trip across warped segments
        const double rt = wm.beatToSource(wm.sourceToBeat(39123.75));
        check(std::abs(rt - 39123.75) < 1e-9,
              "WarpMap: sourceToBeat <-> beatToSource round-trip accurate to <1e-9 sample");
    }

    // 3. Clamping against neighbors, modifier source slide, bounds lock, close markers
    {
        WarpMap wm(kFourBeatsSamples, kSr, 120.0);
        wm.addMarkerAtSource(24000);
        wm.addMarkerAtSource(48000);
        wm.addMarkerAtSource(72000);

        // Try pushing marker 2 past marker 3 -> clamped strictly < marker 3
        wm.moveMarkerBeat(2, 99.0);
        check(wm.isValid() && wm[2].beatPosition < wm[3].beatPosition && wm[2].beatPosition > wm[1].beatPosition,
              "WarpMap: moving marker beyond neighbor clamps strictly within valid bounds");

        // Modifier-drag: slide waveform sample under fixed beat marker
        const double beatBefore = wm[1].beatPosition;
        const bool slid = wm.moveMarkerSource(1, 20000);
        check(slid && wm.isValid() && wm[1].sourceSample == 20000 && std::abs(wm[1].beatPosition - beatBefore) < 1e-12,
              "WarpMap: moveMarkerSource slides waveform under fixed beat marker");

        // Bounds lock protects first & last marker from move/delete while allowing interior edits
        wm.setBoundsLocked(true);
        const bool blockedMoveFirst = !wm.moveMarkerBeat(0, -1.0);
        const bool blockedMoveLast = !wm.moveMarkerBeat(wm.size() - 1, 10.0);
        const bool blockedDelFirst = !wm.removeMarker(0);
        const bool allowedDelMid = wm.removeMarker(2);
        check(blockedMoveFirst && blockedMoveLast && blockedDelFirst && allowedDelMid && wm.isValid(),
              "WarpMap: bounds lock protects clip start/end markers while allowing interior edits");

        // Edge case: two markers only 1 sample apart
        WarpMap closeMap(48000, kSr, 120.0);
        auto idxA = closeMap.addMarker(1000, 0.5);
        auto idxB = closeMap.addMarker(1001, 0.5 + 1e-4);
        check(idxA.has_value() && idxB.has_value() && closeMap.isValid()
                  && std::isfinite(closeMap.sourceToBeat(1000.5))
                  && std::isfinite(closeMap.beatToSource(0.5 + 0.5e-4)),
              "WarpMap: edge case with two markers 1 sample apart stays strictly valid & finite");
    }

    // 4. Musical commands (Warp From Here, Set 1.1.1 Here, Halve/Double BPM, Reset) + Undo/Redo
    {
        WarpMap wm(kFourBeatsSamples, kSr, 120.0); // 0->0, 96000->4
        wm.addMarkerAtSource(24000);               // 24000->1
        wm.addMarkerAtSource(48000);               // 48000->2

        // Warp From Here @ marker 1 (24000, beat 1.0) with 60 BPM -> remaining 72000 smp (1.5s) = 1.5 beats -> end 2.5
        check(wm.warpFromHere(1, 60.0) && wm.isValid() && wm.size() == 3
                  && std::abs(wm[2].beatPosition - 2.5) < 1e-9,
              "WarpMap: Warp From Here preserves prefix and rebuilds tail at new BPM");

        // Set 1.1.1 Here @ marker 1 -> marker 1 becomes 0.0, marker 0 becomes -1.0, marker 2 becomes 1.5
        check(wm.set111Here(1) && wm.isValid()
                  && std::abs(wm[1].beatPosition) < 1e-12
                  && std::abs(wm[0].beatPosition - (-1.0)) < 1e-12
                  && std::abs(wm[2].beatPosition - 1.5) < 1e-9,
              "WarpMap: Set 1.1.1 Here shifts timeline cleanly to chosen marker");

        // Halve & Double BPM round-trip
        const double spanBefore = wm[2].beatPosition - wm[0].beatPosition;
        check(wm.halveBpm() && std::abs((wm[2].beatPosition - wm[0].beatPosition) - spanBefore * 0.5) < 1e-9,
              "WarpMap: Halve BPM halves beat spans (2x speed)");
        check(wm.doubleBpm() && std::abs((wm[2].beatPosition - wm[0].beatPosition) - spanBefore) < 1e-9,
              "WarpMap: Double BPM restores exact beat spans");

        // Undo / Redo + Reset
        const uint64_t hashBeforeReset = wm.computeContentHash();
        wm.resetWarp(kFourBeatsSamples, kSr, 120.0);
        check(wm.size() == 2 && std::abs(wm[1].beatPosition - 4.0) < 1e-12
                  && wm.computeContentHash() != hashBeforeReset,
              "WarpMap: Reset Warp restores linear 2-marker map and updates content hash");

        check(wm.canUndo() && wm.undo() && wm.computeContentHash() == hashBeforeReset,
              "WarpMap: Undo restores exact previous WarpMap state");
        check(wm.canRedo() && wm.redo() && wm.size() == 2,
              "WarpMap: Redo reapplies Reset Warp cleanly");

        // localTimeRatio definition: timeRatio = outputDuration / inputDuration
        check(std::abs(wm.localTimeRatioAtSource(10000.0, 60.0) - 2.0) < 1e-12
                  && std::abs(wm.localTimeRatioAtSource(10000.0, 240.0) - 0.5) < 1e-12
                  && std::abs(wm.localTimeRatioAtSource(10000.0, 120.0) - 1.0) < 1e-12,
              "WarpMap: localTimeRatio strictly follows outputDuration / inputDuration");

        // Grid snap: straight 1/16, triplet 1/8T, swing 100%
        const double snapped16 = WarpMap::snapBeatToGrid(0.24, 0.25, 0.0f);
        const double snappedTriplet = WarpMap::snapBeatToGrid(0.35, 1.0 / 3.0, 0.0f);
        const double snappedSwing = WarpMap::snapBeatToGrid(0.31, 0.25, 100.0f); // odd 16th shifted to 1/3 of 0.5 beat = 0.3333
        check(std::abs(snapped16 - 0.25) < 1e-9
                  && std::abs(snappedTriplet - (1.0 / 3.0)) < 1e-9
                  && std::abs(snappedSwing - (1.0 / 3.0)) < 1e-9,
              "WarpMap: snapBeatToGrid supports straight, triplet, and swung grids");
    }
}

void runRePitchEngineTests()
{
    // 1. Exact bit-identical bypass across 44.1 / 48 / 96 / 192 kHz, mono & stereo
    {
        const double rates[4] = { 44100.0, 48000.0, 96000.0, 192000.0 };
        bool allExact = true;
        float worstDiff = 0.0f;

        for (double sr : rates)
        {
            for (int ch : { 1, 2 })
            {
                auto in = makeSineBuffer(ch, 4096, sr, 440.0);
                if (ch == 2)
                {
                    // Distinct R channel to verify channel independence in stereo
                    for (int i = 0; i < 4096; ++i)
                        in.setSample(1, i, 0.5f * static_cast<float>(std::cos(kTwoPi * 660.0 * i / sr)));
                }
                RePitchEngine eng;
                const auto res = renderOfflineStretch(eng, in, sr, 1.0, 0.0, 100.0f, 128.0f, StretchQualityMode::RealTime);
                if (!res.bypassed || res.actualSamples != in.getNumSamples())
                    allExact = false;
                for (int c = 0; c < ch; ++c)
                {
                    for (int i = 0; i < in.getNumSamples(); ++i)
                    {
                        const float d = std::abs(res.buffer.getSample(c, i) - in.getSample(c, i));
                        worstDiff = std::max(worstDiff, d);
                        if (d != 0.0f)
                            allExact = false;
                    }
                }
            }
        }
        check(allExact && worstDiff == 0.0f,
              "RePitchEngine: unity ratio (1.0x) is bit-identical bypass across 44.1-192 kHz mono & stereo",
              "worstDiff=" + std::to_string(worstDiff));
    }

    // 2. Exact offline duration within <= 1 sample across full allowed range [0.25x .. 4.0x]
    {
        constexpr double kSr = 48000.0;
        auto in = makeSineBuffer(2, 24000, kSr, 440.0);
        const double ratios[7] = { 0.25, 0.5, 0.8, 1.0, 1.25, 2.0, 4.0 };
        bool lengthOk = true;
        int64_t worstSampleErr = 0;

        for (StretchQualityMode q : { StretchQualityMode::RealTime, StretchQualityMode::HighQualityOffline })
        {
            for (double r : ratios)
            {
                RePitchEngine eng;
                const auto res = renderOfflineStretch(eng, in, kSr, r, 0.0, 100.0f, 128.0f, q);
                const int64_t err = std::abs(res.actualSamples - res.expectedSamples);
                worstSampleErr = std::max(worstSampleErr, err);
                if (err > 1 || !bufferAllFinite(res.buffer))
                    lengthOk = false;
            }
        }
        check(lengthOk && worstSampleErr <= 1,
              "RePitchEngine: offline duration matches target ratio within <= 1 sample (0.25x to 4.0x, RT & HQ)",
              "worstSampleErr=" + std::to_string(worstSampleErr));
    }

    // 3. Pitch follows speed accurately (< 0.5 cent on 440 Hz sine)
    {
        constexpr double kSr = 48000.0;
        auto in = makeSineBuffer(2, 48000, kSr, 440.0);
        const double ratios[4] = { 0.5, 0.8, 1.25, 2.0 };
        double worstCents = 0.0;

        for (double r : ratios)
        {
            RePitchEngine eng;
            const auto res = renderOfflineStretch(eng, in, kSr, r, 0.0, 100.0f, 128.0f, StretchQualityMode::HighQualityOffline);
            const double measured = measureSineFrequencyHz(res.buffer.getReadPointer(0), res.buffer.getNumSamples(), kSr);
            const double expected = 440.0 / r;
            worstCents = std::max(worstCents, frequencyErrorCents(measured, expected));
        }
        check(worstCents < 0.5,
              "RePitchEngine: 440 Hz sine pitch follows speed accurately (< 0.5 cent error)",
              "worstCents=" + std::to_string(worstCents));
    }

    // 4. Anti-aliasing rejection (18 kHz @ 48 kHz sped up 2x & 10 kHz sped up 4x)
    {
        constexpr double kSr = 48000.0;
        auto high18k = makeSineBuffer(2, 24000, kSr, 18000.0, 1.0f); // Ref RMS ~ -3 dBFS
        RePitchEngine rtEng, hqEng;
        const auto rt2x = renderOfflineStretch(rtEng, high18k, kSr, 0.5, 0.0, 100.0f, 128.0f, StretchQualityMode::RealTime);
        const auto hq2x = renderOfflineStretch(hqEng, high18k, kSr, 0.5, 0.0, 100.0f, 128.0f, StretchQualityMode::HighQualityOffline);

        const double rtAliasDb = measureInteriorRmsDb(rt2x.buffer.getReadPointer(0), rt2x.buffer.getNumSamples());
        const double hqAliasDb = measureInteriorRmsDb(hq2x.buffer.getReadPointer(0), hq2x.buffer.getNumSamples());

        auto mid10k = makeSineBuffer(2, 24000, kSr, 10000.0, 1.0f);
        const auto hq4x = renderOfflineStretch(hqEng, mid10k, kSr, 0.25, 0.0, 100.0f, 128.0f, StretchQualityMode::HighQualityOffline);
        const double hq4xAliasDb = measureInteriorRmsDb(hq4x.buffer.getReadPointer(0), hq4x.buffer.getNumSamples());

        check(rtAliasDb < -75.0 && hqAliasDb < -90.0 && hq4xAliasDb < -85.0,
              "RePitchEngine: Kaiser windowed-sinc anti-aliasing suppresses folding >75 dB (RT) / >90 dB (HQ)",
              "rt2x=" + std::to_string(rtAliasDb) + "dB hq2x=" + std::to_string(hqAliasDb) + "dB hq4x=" + std::to_string(hq4xAliasDb) + "dB");
    }

    // 5. Mono signal on L and R stays bit-identically equal
    {
        constexpr double kSr = 48000.0;
        auto monoStereo = makeSineBuffer(2, 16384, kSr, 440.0);
        float maxLRDiff = 0.0f;
        for (double r : { 0.5, 0.8, 1.25, 2.0 })
        {
            RePitchEngine eng;
            const auto res = renderOfflineStretch(eng, monoStereo, kSr, r);
            const float* l = res.buffer.getReadPointer(0);
            const float* rCh = res.buffer.getReadPointer(1);
            for (int i = 0; i < res.buffer.getNumSamples(); ++i)
                maxLRDiff = std::max(maxLRDiff, std::abs(l[i] - rCh[i]));
        }
        check(maxLRDiff == 0.0f,
              "RePitchEngine: identical mono signal on L and R stays bit-identical on output",
              "maxLRDiff=" + std::to_string(maxLRDiff));
    }

    // 6. Seek & Loop repeatability (zero state leakage across loops)
    {
        constexpr double kSr = 48000.0;
        auto loopSrc = makeSineBuffer(2, 4096, kSr, 330.0);
        RePitchEngine eng;
        eng.prepare(kSr, 512, 2, StretchQualityMode::RealTime);

        juce::AudioBuffer<float> firstPass;
        bool allLoopsIdentical = true;

        for (int pass = 0; pass < 8; ++pass)
        {
            eng.seek(0);
            eng.setTimeRatio(1.25);

            juce::AudioBuffer<float> passBuf(2, 6000);
            passBuf.clear();
            int inPos = 0;
            int outPos = 0;
            while (inPos < loopSrc.getNumSamples())
            {
                const int inChunk = std::min(512, loopSrc.getNumSamples() - inPos);
                const float* inPtrs[2] = { loopSrc.getReadPointer(0) + inPos, loopSrc.getReadPointer(1) + inPos };
                float* outPtrs[2] = { passBuf.getWritePointer(0) + outPos, passBuf.getWritePointer(1) + outPos };
                int consumed = 0;
                outPos += eng.process(inPtrs, inChunk, outPtrs, 6000 - outPos, &consumed);
                inPos += consumed;
                if (consumed == 0)
                    break;
            }
            float* flushPtrs[2] = { passBuf.getWritePointer(0) + outPos, passBuf.getWritePointer(1) + outPos };
            outPos += eng.flush(flushPtrs, 6000 - outPos);

            if (pass == 0)
            {
                firstPass.setSize(2, outPos);
                firstPass.copyFrom(0, 0, passBuf, 0, 0, outPos);
                firstPass.copyFrom(1, 0, passBuf, 1, 0, outPos);
            }
            else if (outPos != firstPass.getNumSamples())
            {
                allLoopsIdentical = false;
            }
            else
            {
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < outPos; ++i)
                        if (passBuf.getSample(ch, i) != firstPass.getSample(ch, i))
                            allLoopsIdentical = false;
            }
        }
        check(allLoopsIdentical && firstPass.getNumSamples() == 5120,
              "RePitchEngine: seek & loop passes are bit-identically repeatable without state leakage");
    }

    // 7. Edge cases: silence, very short clips (1..32 samples), extreme/invalid ratio clamping, live ratio automation
    {
        constexpr double kSr = 48000.0;

        // Silence
        juce::AudioBuffer<float> silence(2, 4096);
        silence.clear();
        RePitchEngine eng;
        const auto silRes = renderOfflineStretch(eng, silence, kSr, 1.5);
        float maxSil = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < silRes.buffer.getNumSamples(); ++i)
                maxSil = std::max(maxSil, std::abs(silRes.buffer.getSample(ch, i)));
        check(maxSil == 0.0f && silRes.actualSamples == 6144,
              "RePitchEngine: silence produces exact digital zero with exact length");

        // Very short clips
        bool shortOk = true;
        for (int len : { 1, 2, 5, 17, 32 })
        {
            auto tiny = makeSineBuffer(2, len, kSr, 440.0);
            for (double r : { 0.25, 0.5, 1.0, 2.0, 4.0 })
            {
                const auto res = renderOfflineStretch(eng, tiny, kSr, r);
                if (!bufferAllFinite(res.buffer) || std::abs(res.actualSamples - res.expectedSamples) > 1)
                    shortOk = false;
            }
        }
        check(shortOk, "RePitchEngine: very short clips (1-32 samples) handle 0.25x-4.0x cleanly");

        // Out-of-range & NaN ratio clamping + continuous RT automation smoothness
        auto src = makeSineBuffer(2, 16384, kSr, 440.0, 0.5f);
        eng.prepare(kSr, 128, 2, StretchQualityMode::RealTime);
        eng.reset();
        eng.setTimeRatio(std::numeric_limits<double>::quiet_NaN());
        eng.setTimeRatio(0.05); // clamped to 0.25
        eng.setTimeRatio(9.0);  // clamped to 4.0
        eng.setTimeRatio(0.5);

        std::vector<float> outL(128), outR(128);
        float* outPtrs[2] = { outL.data(), outR.data() };
        bool smoothOk = true;
        float prevSample = 0.0f;
        bool hasPrev = false;
        int srcPos = 0;

        for (int blk = 0; blk < 60 && srcPos + 128 <= src.getNumSamples(); ++blk)
        {
            const double ratio = 0.5 + 1.5 * (static_cast<double>(blk) / 60.0); // 0.5x -> 2.0x live ramp
            eng.setTimeRatio(ratio);
            const float* inPtrs[2] = { src.getReadPointer(0) + srcPos, src.getReadPointer(1) + srcPos };
            int consumed = 0;
            const int prod = eng.process(inPtrs, 128, outPtrs, 128, &consumed);
            srcPos += consumed;
            for (int i = 0; i < prod; ++i)
            {
                if (!std::isfinite(outL[static_cast<size_t>(i)]) || !std::isfinite(outR[static_cast<size_t>(i)]))
                    smoothOk = false;
                if (hasPrev && std::abs(outL[static_cast<size_t>(i)] - prevSample) > 0.25f)
                    smoothOk = false;
                prevSample = outL[static_cast<size_t>(i)];
                hasPrev = true;
            }
        }
        check(smoothOk && hasPrev,
              "RePitchEngine: continuous real-time timeRatio sweep (0.5x -> 2.0x) is click-free & finite");
    }

    // 8. 10-minute (600 s) continuous streaming zero-drift test at 48 kHz (timeRatio = 1.25)
    {
        constexpr double kSr = 48000.0;
        constexpr int64_t kTenMinInputSamples = 48000LL * 600LL; // 28,800,000 samples (10 minutes)
        constexpr double kRatio = 1.25;
        constexpr int64_t kExpectedOutput = static_cast<int64_t>(kTenMinInputSamples * 5 / 4); // 36,000,000 samples
        constexpr int kBlock = 1024;

        RePitchEngine eng;
        eng.prepare(kSr, kBlock, 1, StretchQualityMode::RealTime);
        eng.reset();
        eng.setTimeRatio(kRatio);

        std::vector<float> inChunk(kBlock, 0.0f);
        std::vector<float> outChunk(kBlock * 2, 0.0f);
        const float* inPtrs[1] = { inChunk.data() };
        float* outPtrs[1] = { outChunk.data() };

        int64_t totalIn = 0;
        int64_t totalOut = 0;
        while (totalIn < kTenMinInputSamples)
        {
            const int n = static_cast<int>(std::min<int64_t>(kBlock, kTenMinInputSamples - totalIn));
            int consumed = 0;
            const int produced = eng.process(inPtrs, n, outPtrs, kBlock * 2, &consumed);
            totalIn += consumed;
            totalOut += produced;
            if (consumed == 0 && produced == 0)
                break;
        }
        while (true)
        {
            const int produced = eng.flush(outPtrs, kBlock * 2);
            totalOut += produced;
            if (produced == 0)
                break;
        }

        const int64_t driftSamples = std::abs(totalOut - kExpectedOutput);
        check(driftSamples <= 1,
              "RePitchEngine: 10-minute streaming playback at 48 kHz (1.25x) has zero accumulated drift",
              "expected=" + std::to_string(kExpectedOutput) + " actual=" + std::to_string(totalOut));
    }
}

void addKickHit(juce::AudioBuffer<float>& buf, int startSample, double sr, float amp = 0.9f)
{
    const int len = static_cast<int>(sr * 0.22);
    double phase = 0.0;
    for (int i = 0; i < len && startSample + i < buf.getNumSamples(); ++i)
    {
        const double t = static_cast<double>(i) / sr;
        const double freq = 52.0 + 130.0 * std::exp(-t * 36.0);
        phase += kTwoPi * freq / sr;
        const float attack = (i < 16) ? (static_cast<float>(i) / 16.0f) : 1.0f;
        const float env = amp * attack * static_cast<float>(std::exp(-t * 14.0));
        const float s = env * static_cast<float>(std::sin(phase));
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            buf.addSample(ch, startSample + i, s);
    }
}

void addSnareHit(juce::AudioBuffer<float>& buf, int startSample, double sr, float amp = 0.75f, uint32_t seed = 1337u)
{
    const int len = static_cast<int>(sr * 0.18);
    uint32_t rng = seed;
    for (int i = 0; i < len && startSample + i < buf.getNumSamples(); ++i)
    {
        const double t = static_cast<double>(i) / sr;
        rng = rng * 1664525u + 1013904223u;
        const float noise = (static_cast<float>(rng >> 8) / static_cast<float>(1 << 24)) * 2.0f - 1.0f;
        const float body = static_cast<float>(std::sin(kTwoPi * 195.0 * t)) * static_cast<float>(std::exp(-t * 28.0));
        const float attack = (i < 12) ? (static_cast<float>(i) / 12.0f) : 1.0f;
        const float env = amp * attack * static_cast<float>(std::exp(-t * 18.0));
        const float s = env * (0.65f * noise + 0.35f * body);
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            buf.addSample(ch, startSample + i, s);
    }
}

void addHatHit(juce::AudioBuffer<float>& buf, int startSample, double sr, float amp = 0.4f, uint32_t seed = 4242u)
{
    const int len = static_cast<int>(sr * 0.06);
    uint32_t rng = seed;
    float prev = 0.0f;
    for (int i = 0; i < len && startSample + i < buf.getNumSamples(); ++i)
    {
        const double t = static_cast<double>(i) / sr;
        rng = rng * 1664525u + 1013904223u;
        const float raw = (static_cast<float>(rng >> 8) / static_cast<float>(1 << 24)) * 2.0f - 1.0f;
        const float hp = raw - 0.9f * prev;
        prev = raw;
        const float attack = (i < 8) ? (static_cast<float>(i) / 8.0f) : 1.0f;
        const float s = amp * attack * static_cast<float>(std::exp(-t * 55.0)) * hp;
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            buf.addSample(ch, startSample + i, s);
    }
}

double computeCorrelation(const float* a, const float* b, int n)
{
    double dot = 0.0, na = 0.0, nb = 0.0;
    for (int i = 0; i < n; ++i)
    {
        dot += static_cast<double>(a[i]) * static_cast<double>(b[i]);
        na += static_cast<double>(a[i]) * static_cast<double>(a[i]);
        nb += static_cast<double>(b[i]) * static_cast<double>(b[i]);
    }
    const double denom = std::sqrt(na * nb);
    return (denom > 1e-12) ? (dot / denom) : 0.0;
}

void runTransientAnalyzerTests()
{
    // 1. Sub-millisecond transient onset accuracy (< 1.0 ms) at 48 kHz and 96 kHz
    {
        bool allSubMs = true;
        double worstErrMs = 0.0;
        for (double sr : { 48000.0, 96000.0 })
        {
            const int beatSamples = static_cast<int>(std::round(0.5 * sr)); // 120 BPM
            juce::AudioBuffer<float> drums(2, beatSamples * 8);
            drums.clear();

            std::vector<int64_t> groundTruth;
            for (int b = 0; b < 8; ++b)
            {
                const int pos = b * beatSamples;
                groundTruth.push_back(pos);
                if (b % 2 == 0)
                    addKickHit(drums, pos, sr, 0.9f);
                else
                    addSnareHit(drums, pos, sr, 0.8f, 100u + static_cast<uint32_t>(b));
            }

            const auto summary = TransientAnalyzer::analyze(drums, sr, 50.0f);
            if (summary.transients.size() < 7)
                allSubMs = false;

            for (int64_t gt : groundTruth)
            {
                double bestMs = 1e9;
                for (const auto& t : summary.transients)
                {
                    const double errMs = std::abs(static_cast<double>(t.samplePosition - gt)) * 1000.0 / sr;
                    bestMs = std::min(bestMs, errMs);
                }
                worstErrMs = std::max(worstErrMs, bestMs);
                if (bestMs > 1.0)
                    allSubMs = false;
            }
        }
        check(allSubMs && worstErrMs <= 1.0,
              "TransientAnalyzer: detects & refines drum attacks within <= 1.0 ms at 48 kHz & 96 kHz",
              "worstErrMs=" + std::to_string(worstErrMs));
    }

    // 2. Sensitivity slider controls quiet ghost note detection monotonically
    {
        constexpr double kSr = 48000.0;
        const int beatSamples = 24000;
        juce::AudioBuffer<float> groove(2, beatSamples * 8);
        groove.clear();
        for (int b = 0; b < 8; ++b)
        {
            addKickHit(groove, b * beatSamples, kSr, 0.92f);
            // Quiet ghost hi-hat in between
            addHatHit(groove, b * beatSamples + beatSamples / 2, kSr, 0.08f, 777u + static_cast<uint32_t>(b));
        }
        const auto lowSens = TransientAnalyzer::analyze(groove, kSr, 15.0f);
        const auto highSens = TransientAnalyzer::analyze(groove, kSr, 90.0f);
        check(highSens.transients.size() > lowSens.transients.size() && lowSens.transients.size() >= 7,
              "TransientAnalyzer: Sensitivity slider increases detected subtle ghost hits cleanly",
              "low=" + std::to_string(lowSens.transients.size()) + " high=" + std::to_string(highSens.transients.size()));
    }

    // 3. Tempo estimation with confidence & x0.5 / x2 candidates on steady 128 BPM drum loop
    {
        constexpr double kSr = 48000.0;
        constexpr double kTrueBpm = 128.0;
        const double spb = (60.0 / kTrueBpm) * kSr;
        const int totalSamples = static_cast<int>(std::ceil(16.0 * spb));
        juce::AudioBuffer<float> loop(2, totalSamples);
        loop.clear();
        for (int b = 0; b < 16; ++b)
        {
            const int pos = static_cast<int>(std::llround(b * spb));
            if (b % 2 == 0) addKickHit(loop, pos, kSr, 0.9f);
            else addSnareHit(loop, pos, kSr, 0.8f, 200u + static_cast<uint32_t>(b));
            addHatHit(loop, pos + static_cast<int>(std::llround(spb * 0.5)), kSr, 0.35f, 300u + static_cast<uint32_t>(b));
        }

        const auto sum = TransientAnalyzer::analyze(loop, kSr, 50.0f);
        const double bpmErr = std::abs(sum.estimatedBpm - kTrueBpm);
        check(bpmErr < 1.0 && sum.bpmConfidence >= 0.45
                  && std::abs(sum.halfTimeBpm - sum.estimatedBpm * 0.5) < 0.01
                  && std::abs(sum.doubleTimeBpm - sum.estimatedBpm * 2.0) < 0.01
                  && !sum.variableTempoDetected,
              "TransientAnalyzer: estimates steady 128 BPM accurately with confidence & x0.5/x2 candidates",
              "est=" + std::to_string(sum.estimatedBpm) + " conf=" + std::to_string(sum.bpmConfidence));
    }

    // 4. Variable-tempo live drummer detection & Auto-Warp WarpMap tracking
    {
        constexpr double kSr = 48000.0;
        // 24 beats drifting smoothly from 108 BPM -> 132 BPM -> 114 BPM
        std::vector<int64_t> hitSamples;
        double cursor = 0.0;
        for (int b = 0; b < 24; ++b)
        {
            hitSamples.push_back(static_cast<int64_t>(std::llround(cursor)));
            double bpm = 108.0;
            if (b < 12)
                bpm = 108.0 + (24.0 * static_cast<double>(b) / 11.0); // 108 -> 132
            else
                bpm = 132.0 - (18.0 * static_cast<double>(b - 12) / 11.0); // 132 -> 114
            cursor += (60.0 / bpm) * kSr;
        }
        const int totalSamples = static_cast<int>(std::ceil(cursor)) + 4800;
        juce::AudioBuffer<float> liveDrums(2, totalSamples);
        liveDrums.clear();
        for (size_t i = 0; i < hitSamples.size(); ++i)
        {
            if (i % 2 == 0) addKickHit(liveDrums, static_cast<int>(hitSamples[i]), kSr, 0.9f);
            else addSnareHit(liveDrums, static_cast<int>(hitSamples[i]), kSr, 0.85f, 500u + static_cast<uint32_t>(i));
        }

        const auto sum = TransientAnalyzer::analyze(liveDrums, kSr, 50.0f);
        const auto autoMap = TransientAnalyzer::buildAutoWarpMap(sum, totalSamples, kSr);
        check(sum.variableTempoDetected && autoMap.isValid() && autoMap.size() >= 10,
              "TransientAnalyzer: detects variable-tempo live drummer & builds multi-marker Auto-Warp map",
              "var=" + std::to_string(sum.variableTempoDetected ? 1 : 0) + " markers=" + std::to_string(autoMap.size()));
    }

    // 5. Multi-channel drum group analysis (phase-locked shared transients across Kick, Snare, Hats)
    {
        constexpr double kSr = 48000.0;
        const int beatSamples = 24000;
        const int total = beatSamples * 8;
        juce::AudioBuffer<float> kickTrack(2, total), snareTrack(2, total), hatTrack(2, total);
        kickTrack.clear(); snareTrack.clear(); hatTrack.clear();

        for (int b = 0; b < 8; ++b)
        {
            if (b % 2 == 0) addKickHit(kickTrack, b * beatSamples, kSr, 0.9f);
            else addSnareHit(snareTrack, b * beatSamples, kSr, 0.85f, 800u + static_cast<uint32_t>(b));
            addHatHit(hatTrack, b * beatSamples + beatSamples / 2, kSr, 0.5f, 900u + static_cast<uint32_t>(b));
        }

        const auto groupSum = TransientAnalyzer::analyzeDrumGroup({ &kickTrack, &snareTrack, &hatTrack }, kSr);
        check(groupSum.transients.size() >= 14
                  && groupSum.materialKind == AudioMaterialKind::Percussive
                  && groupSum.suggestedMode == WarpMode::Beats,
              "TransientAnalyzer: multi-channel drum group merges all kit mics into one phase-locked marker set",
              "detected=" + std::to_string(groupSum.transients.size()));
    }

    // 6. Auto mode material classification (Percussive, MonophonicTonal, AmbientTexture, PolyphonicMix)
    {
        constexpr double kSr = 48000.0;
        const int len = static_cast<int>(kSr * 3.0);

        // 6a. Percussive (drums) -> Beats
        juce::AudioBuffer<float> drums(2, len);
        drums.clear();
        for (int i = 0; i < 12; ++i)
        {
            const int pos = i * 12000;
            if (i % 2 == 0) addKickHit(drums, pos, kSr, 0.9f);
            else addSnareHit(drums, pos, kSr, 0.85f, 600u + static_cast<uint32_t>(i));
        }
        const auto drumSum = TransientAnalyzer::analyze(drums, kSr, 50.0f);

        // 6b. Monophonic tonal (solo vocal/bass with vibrato & harmonics) -> Tones
        juce::AudioBuffer<float> vocal(2, len);
        double ph = 0.0;
        for (int i = 0; i < len; ++i)
        {
            const double t = static_cast<double>(i) / kSr;
            const double f0 = 220.0 * (1.0 + 0.008 * std::sin(kTwoPi * 5.2 * t));
            ph += kTwoPi * f0 / kSr;
            const float s = 0.5f * static_cast<float>(std::sin(ph) + 0.45 * std::sin(2.0 * ph) + 0.2 * std::sin(3.0 * ph));
            vocal.setSample(0, i, s);
            vocal.setSample(1, i, s);
        }
        const auto vocalSum = TransientAnalyzer::analyze(vocal, kSr, 50.0f);

        // 6c. Ambient texture (smooth filtered noise/drone pad) -> Texture
        juce::AudioBuffer<float> pad(2, len);
        uint32_t rng = 987654321u;
        float lp = 0.0f;
        for (int i = 0; i < len; ++i)
        {
            rng = rng * 1664525u + 1013904223u;
            const float n = (static_cast<float>(rng >> 8) / static_cast<float>(1 << 24)) * 2.0f - 1.0f;
            lp = lp * 0.65f + n * 0.35f;
            pad.setSample(0, i, lp * 0.4f);
            pad.setSample(1, i, lp * 0.4f);
        }
        const auto padSum = TransientAnalyzer::analyze(pad, kSr, 50.0f);

        // 6d. Polyphonic mix (dense 4-voice major-7th chord + soft rhythm) -> Complex
        juce::AudioBuffer<float> mix(2, len);
        const double chordFreqs[5] = { 130.81, 164.81, 196.00, 246.94, 329.63 };
        for (int i = 0; i < len; ++i)
        {
            const double t = static_cast<double>(i) / kSr;
            double v = 0.0;
            for (int k = 0; k < 5; ++k)
                v += 0.14 * std::sin(kTwoPi * chordFreqs[k] * t) + 0.05 * std::sin(kTwoPi * chordFreqs[k] * 2.0 * t);
            const float mod = 0.7f + 0.3f * static_cast<float>(std::sin(kTwoPi * 2.0 * t));
            mix.setSample(0, i, static_cast<float>(v) * mod);
            mix.setSample(1, i, static_cast<float>(v) * mod);
        }
        addKickHit(mix, 0, kSr, 0.35f);
        addKickHit(mix, 48000, kSr, 0.35f);
        addKickHit(mix, 96000, kSr, 0.35f);
        const auto mixSum = TransientAnalyzer::analyze(mix, kSr, 50.0f);

        check(drumSum.suggestedMode == WarpMode::Beats
                  && vocalSum.suggestedMode == WarpMode::Tones
                  && padSum.suggestedMode == WarpMode::Texture
                  && mixSum.suggestedMode == WarpMode::Complex,
              "TransientAnalyzer: Auto mode classifies drums->Beats, vocal->Tones, ambient->Texture, mix->Complex",
              "modes=" + std::to_string(static_cast<int>(drumSum.suggestedMode))
                  + "," + std::to_string(static_cast<int>(vocalSum.suggestedMode))
                  + "," + std::to_string(static_cast<int>(padSum.suggestedMode))
                  + "," + std::to_string(static_cast<int>(mixSum.suggestedMode)));
    }
}

void runBeatsEngineTests()
{
    // 1. Exact bit-identical bypass at 1.0x (pitch=0, Envelope=100) across 44.1-192 kHz mono & stereo
    {
        bool allExact = true;
        float worstDiff = 0.0f;
        for (double sr : { 44100.0, 48000.0, 96000.0, 192000.0 })
        {
            for (int ch : { 1, 2 })
            {
                auto in = makeSineBuffer(ch, 4096, sr, 440.0);
                BeatsEngine eng;
                const auto res = renderOfflineStretch(eng, in, sr, 1.0);
                if (!res.bypassed || res.actualSamples != in.getNumSamples())
                    allExact = false;
                for (int c = 0; c < ch; ++c)
                    for (int i = 0; i < in.getNumSamples(); ++i)
                    {
                        const float d = std::abs(res.buffer.getSample(c, i) - in.getSample(c, i));
                        worstDiff = std::max(worstDiff, d);
                        if (d != 0.0f) allExact = false;
                    }
            }
        }
        check(allExact && worstDiff == 0.0f,
              "BeatsEngine: unity ratio (1.0x, Env=100) is bit-identical bypass across 44.1-192 kHz",
              "worstDiff=" + std::to_string(worstDiff));
    }

    // 2. Exact offline duration within <= 1 sample across [0.25x .. 4.0x]
    {
        constexpr double kSr = 48000.0;
        juce::AudioBuffer<float> drums(2, 48000);
        drums.clear();
        for (int b = 0; b < 4; ++b)
            addKickHit(drums, b * 12000, kSr, 0.9f);
        const auto markers = TransientAnalyzer::extractTransientSamples(TransientAnalyzer::analyze(drums, kSr, 50.0f));

        bool lenOk = true;
        int64_t worstErr = 0;
        for (double r : { 0.25, 0.5, 0.8, 1.0, 1.25, 2.0, 4.0 })
        {
            BeatsEngine eng;
            eng.setTransientMarkers(markers);
            eng.setBeatsParameters(BeatsPreserve::Transients, BeatsLoopMode::BackAndForth, 100.0f);
            const auto res = renderOfflineStretch(eng, drums, kSr, r);
            const int64_t err = std::abs(res.actualSamples - res.expectedSamples);
            worstErr = std::max(worstErr, err);
            if (err > 1 || !bufferAllFinite(res.buffer))
                lenOk = false;
        }
        check(lenOk && worstErr <= 1,
              "BeatsEngine: offline duration matches target ratio within <= 1 sample (0.25x to 4.0x)",
              "worstErr=" + std::to_string(worstErr));
    }

    // 3. Attack preservation (1:1 untouched) AND < 1 ms alignment after 1.5x & 2.0x stretch
    {
        constexpr double kSr = 48000.0;
        const int sliceSamples = 16000; // 333.3 ms
        juce::AudioBuffer<float> drums(2, sliceSamples * 4);
        drums.clear();
        std::vector<int64_t> trueOnsets { 0, sliceSamples, sliceSamples * 2, sliceSamples * 3 };
        for (size_t i = 0; i < trueOnsets.size(); ++i)
        {
            if (i % 2 == 0) addKickHit(drums, static_cast<int>(trueOnsets[i]), kSr, 0.9f);
            else addSnareHit(drums, static_cast<int>(trueOnsets[i]), kSr, 0.85f, 111u + static_cast<uint32_t>(i));
        }

        double minAttackCorr = 1.0;
        double worstGridErrMs = 0.0;
        const int attackWindow = static_cast<int>(kSr * 0.008); // first 8 ms of each attack

        for (double ratio : { 1.5, 2.0 })
        {
            BeatsEngine eng;
            eng.setTransientMarkers(trueOnsets);
            eng.setBeatsParameters(BeatsPreserve::Transients, BeatsLoopMode::BackAndForth, 100.0f);
            const auto res = renderOfflineStretch(eng, drums, kSr, ratio);

            // Check each slice attack (skip index 0 edge, verify slices 1, 2, 3)
            for (size_t idx = 1; idx < trueOnsets.size(); ++idx)
            {
                const int expectedOut = static_cast<int>(std::llround(static_cast<double>(trueOnsets[idx]) * ratio));
                // Find best correlation offset within +-1 ms around expectedOut
                const int maxShift = static_cast<int>(kSr * 0.001);
                double bestCorr = -1.0;
                int bestOffset = 0;
                for (int sh = -maxShift; sh <= maxShift; ++sh)
                {
                    const int pos = expectedOut + sh;
                    if (pos >= 0 && pos + attackWindow <= res.buffer.getNumSamples())
                    {
                        const double c = computeCorrelation(drums.getReadPointer(0) + trueOnsets[idx],
                                                            res.buffer.getReadPointer(0) + pos,
                                                            attackWindow);
                        if (c > bestCorr)
                        {
                            bestCorr = c;
                            bestOffset = sh;
                        }
                    }
                }
                minAttackCorr = std::min(minAttackCorr, bestCorr);
                worstGridErrMs = std::max(worstGridErrMs, std::abs(static_cast<double>(bestOffset)) * 1000.0 / kSr);
            }
        }
        check(minAttackCorr > 0.98 && worstGridErrMs <= 1.0,
              "BeatsEngine: preserves transient attack 1:1 (corr > 0.98) within <= 1 ms of grid at 1.5x & 2.0x",
              "minCorr=" + std::to_string(minAttackCorr) + " worstErrMs=" + std::to_string(worstGridErrMs));
    }

    // 4. All 3 Loop modes (Off, Forward, BackAndForth), all 5 Preserve modes, and Envelope 0-100
    {
        constexpr double kSr = 48000.0;
        const int sliceSamples = 12000; // 250 ms
        juce::AudioBuffer<float> sustained(2, sliceSamples * 4);
        sustained.clear();
        for (int b = 0; b < 4; ++b)
        {
            const int base = b * sliceSamples;
            addKickHit(sustained, base, kSr, 0.7f);
            // Add steady resonant tail throughout the slice so loop modes have measurable tail energy
            for (int i = 0; i < sliceSamples; ++i)
            {
                const float tail = 0.25f * static_cast<float>(std::sin(kTwoPi * 180.0 * static_cast<double>(i) / kSr));
                sustained.addSample(0, base + i, tail);
                sustained.addSample(1, base + i, tail);
            }
        }
        const std::vector<int64_t> onsets { 0, sliceSamples, sliceSamples * 2, sliceSamples * 3 };

        BeatsEngine engOff, engFwd, engBaf, engEnvLow;
        engOff.setTransientMarkers(onsets);
        engFwd.setTransientMarkers(onsets);
        engBaf.setTransientMarkers(onsets);
        engEnvLow.setTransientMarkers(onsets);

        engOff.setBeatsParameters(BeatsPreserve::Transients, BeatsLoopMode::Off, 100.0f);
        engFwd.setBeatsParameters(BeatsPreserve::Transients, BeatsLoopMode::Forward, 100.0f);
        engBaf.setBeatsParameters(BeatsPreserve::Transients, BeatsLoopMode::BackAndForth, 100.0f);
        engEnvLow.setBeatsParameters(BeatsPreserve::Transients, BeatsLoopMode::BackAndForth, 15.0f);

        const auto resOff = renderOfflineStretch(engOff, sustained, kSr, 2.0);
        const auto resFwd = renderOfflineStretch(engFwd, sustained, kSr, 2.0);
        const auto resBaf = renderOfflineStretch(engBaf, sustained, kSr, 2.0);
        const auto resEnv = renderOfflineStretch(engEnvLow, sustained, kSr, 2.0);

        // Measure energy in the stretched second half of slice 0: [15000 .. 22000]
        auto rmsRange = [](const juce::AudioBuffer<float>& b, int s0, int s1) {
            double sum = 0.0;
            for (int i = s0; i < s1; ++i)
                sum += static_cast<double>(b.getSample(0, i)) * static_cast<double>(b.getSample(0, i));
            return std::sqrt(sum / static_cast<double>(std::max(1, s1 - s0)));
        };
        const double offTailRms = rmsRange(resOff.buffer, 15000, 22000);
        const double fwdTailRms = rmsRange(resFwd.buffer, 15000, 22000);
        const double bafTailRms = rmsRange(resBaf.buffer, 15000, 22000);
        const double envTailRms = rmsRange(resEnv.buffer, 15000, 22000);

        check(offTailRms < 1e-4 && fwdTailRms > 0.08 && bafTailRms > 0.08 && envTailRms < bafTailRms * 0.25,
              "BeatsEngine: Loop Off silences stretched tail, Forward/BackAndForth sustain tail, Envelope=15 tightens tail",
              "off=" + std::to_string(offTailRms) + " fwd=" + std::to_string(fwdTailRms)
                  + " baf=" + std::to_string(bafTailRms) + " env15=" + std::to_string(envTailRms));

        // Verify all 5 Preserve modes + click-free crossfade smoothness + mono L==R identity
        bool allPreserveOk = true;
        float maxLRDiff = 0.0f;
        for (BeatsPreserve pm : { BeatsPreserve::Transients, BeatsPreserve::Quarter, BeatsPreserve::Eighth,
                                  BeatsPreserve::Sixteenth, BeatsPreserve::ThirtySecond })
        {
            BeatsEngine eng;
            eng.setSourceTempoBpm(120.0);
            eng.setBeatsParameters(pm, BeatsLoopMode::BackAndForth, 100.0f);
            const auto res = renderOfflineStretch(eng, sustained, kSr, 1.4);
            if (!bufferAllFinite(res.buffer) || std::abs(res.actualSamples - res.expectedSamples) > 1)
                allPreserveOk = false;
            for (int i = 0; i < res.buffer.getNumSamples(); ++i)
                maxLRDiff = std::max(maxLRDiff, std::abs(res.buffer.getSample(0, i) - res.buffer.getSample(1, i)));
        }
        check(allPreserveOk && maxLRDiff == 0.0f,
              "BeatsEngine: all 5 Preserve modes (Transients, 1/4..1/32) are valid, exact-length & mono L==R identical");

        // Click-free crossfade check on continuous smooth 110 Hz sine sliced at 1/8 grid
        auto smoothTone = makeSineBuffer(2, 24000, kSr, 110.0, 0.5f);
        BeatsEngine clickEng;
        clickEng.setSourceTempoBpm(120.0);
        clickEng.setBeatsParameters(BeatsPreserve::Eighth, BeatsLoopMode::BackAndForth, 100.0f);
        const auto clickRes = renderOfflineStretch(clickEng, smoothTone, kSr, 1.5);
        float maxJump = 0.0f;
        const float* p = clickRes.buffer.getReadPointer(0);
        for (int i = 1; i < clickRes.buffer.getNumSamples(); ++i)
            maxJump = std::max(maxJump, std::abs(p[i] - p[i - 1]));
        check(maxJump < 0.08f,
              "BeatsEngine: equal-power crossfades eliminate hard splice clicks across slices & tail loops",
              "maxSampleDelta=" + std::to_string(maxJump));
    }

    // 5. Pitch shift, silence, short clip & factory integration
    {
        constexpr double kSr = 48000.0;
        auto factoryEng = createStretchEngine(WarpMode::Beats);
        check(factoryEng != nullptr && factoryEng->getMode() == WarpMode::Beats,
              "IStretchEngine factory: creates BeatsEngine for WarpMode::Beats");

        juce::AudioBuffer<float> silence(2, 4096);
        silence.clear();
        const auto silRes = renderOfflineStretch(*factoryEng, silence, kSr, 1.5);
        float maxSil = 0.0f;
        for (int i = 0; i < silRes.buffer.getNumSamples(); ++i)
            maxSil = std::max(maxSil, std::abs(silRes.buffer.getSample(0, i)));

        auto tiny = makeSineBuffer(2, 16, kSr, 440.0);
        const auto tinyRes = renderOfflineStretch(*factoryEng, tiny, kSr, 2.0, 3.0); // +3 semitones

        check(maxSil == 0.0f && bufferAllFinite(tinyRes.buffer)
                  && std::abs(tinyRes.actualSamples - tinyRes.expectedSamples) <= 1,
              "BeatsEngine: handles silence, 16-sample tiny clip & +3 st transposition cleanly");
    }
}

// Computes spectral energy inside [lowHz, highHz] via Goertzel/DFT probe over the middle 60% of a buffer
double measureBandEnergy(const float* data, int numSamples, double sampleRate, double lowHz, double highHz)
{
    const int start = numSamples * 20 / 100;
    const int len = std::min(8192, numSamples * 60 / 100);
    if (len < 256)
        return 0.0;

    // Sample 16 evenly spaced frequency probes inside [lowHz, highHz]
    constexpr int kProbes = 16;
    double total = 0.0;
    for (int p = 0; p < kProbes; ++p)
    {
        const double freq = lowHz + (highHz - lowHz) * (static_cast<double>(p) / static_cast<double>(kProbes - 1));
        const double omega = kTwoPi * freq / sampleRate;
        double re = 0.0, im = 0.0;
        for (int i = 0; i < len; ++i)
        {
            const double win = 0.5 * (1.0 - std::cos(kTwoPi * i / static_cast<double>(len - 1)));
            const double x = static_cast<double>(data[start + i]) * win;
            re += x * std::cos(omega * i);
            im -= x * std::sin(omega * i);
        }
        total += (re * re + im * im) / (static_cast<double>(len) * static_cast<double>(len));
    }
    return total;
}

void runSpectralEngineTests()
{
    // 1. Factory instantiation & latency profile (RT short window < HQ multi-res standard window)
    {
        auto cplx = createStretchEngine(WarpMode::Complex);
        auto pro = createStretchEngine(WarpMode::ComplexPro);
        check(cplx != nullptr && cplx->getMode() == WarpMode::Complex
                  && pro != nullptr && pro->getMode() == WarpMode::ComplexPro,
              "IStretchEngine factory: creates SpectralEngine for Complex and ComplexPro");

        SpectralEngine rtEng(false), hqEng(false);
        rtEng.prepare(48000.0, 512, 2, StretchQualityMode::RealTime);
        hqEng.prepare(48000.0, 512, 2, StretchQualityMode::HighQualityOffline);
        check(rtEng.getLatency() > 0 && hqEng.getLatency() >= rtEng.getLatency(),
              "SpectralEngine (R3): reports positive latency with RT OptionWindowShort <= HQ multi-res latency",
              "rtLat=" + std::to_string(rtEng.getLatency()) + " hqLat=" + std::to_string(hqEng.getLatency()));
    }

    // 2. Exact bit-identical bypass at 1.0x, 0 st, neutral envelope across 44.1-192 kHz mono & stereo
    {
        bool allExact = true;
        float worstDiff = 0.0f;
        for (bool isPro : { false, true })
        {
            for (double sr : { 44100.0, 48000.0, 96000.0, 192000.0 })
            {
                for (int ch : { 1, 2 })
                {
                    auto in = makeSineBuffer(ch, 4096, sr, 440.0);
                    SpectralEngine eng(isPro);
                    const auto res = renderOfflineStretch(eng, in, sr, 1.0, 0.0, 100.0f, 128.0f, StretchQualityMode::RealTime);
                    if (!res.bypassed || res.actualSamples != in.getNumSamples())
                        allExact = false;
                    for (int c = 0; c < ch; ++c)
                        for (int i = 0; i < in.getNumSamples(); ++i)
                        {
                            const float d = std::abs(res.buffer.getSample(c, i) - in.getSample(c, i));
                            worstDiff = std::max(worstDiff, d);
                            if (d != 0.0f) allExact = false;
                        }
                }
            }
        }
        check(allExact && worstDiff == 0.0f,
              "SpectralEngine (Complex & ComplexPro): unity 1.0x is bit-identical bypass across 44.1-192 kHz",
              "worstDiff=" + std::to_string(worstDiff));
    }

    // 3. Exact offline duration (<= 1 sample) across full range [0.25x .. 4.0x] in RT and HQ multi-res
    {
        constexpr double kSr = 48000.0;
        auto in = makeSineBuffer(2, 24000, kSr, 440.0, 0.6f);
        bool lenOk = true;
        int64_t worstErr = 0;
        for (StretchQualityMode q : { StretchQualityMode::RealTime, StretchQualityMode::HighQualityOffline })
        {
            for (double r : { 0.25, 0.5, 0.8, 1.0, 1.25, 2.0, 4.0 })
            {
                SpectralEngine eng(q == StretchQualityMode::HighQualityOffline);
                const auto res = renderOfflineStretch(eng, in, kSr, r, 0.0, 100.0f, 128.0f, q);
                const int64_t err = std::abs(res.actualSamples - res.expectedSamples);
                worstErr = std::max(worstErr, err);
                if (err > 1 || !bufferAllFinite(res.buffer))
                    lenOk = false;
            }
        }
        check(lenOk && worstErr <= 1,
              "SpectralEngine (R3): offline duration matches target ratio within <= 1 sample (0.25x to 4.0x, RT & HQ)",
              "worstErr=" + std::to_string(worstErr));
    }

    // 4. 440 Hz sinusoid pitch stays within <= 1.0 cent after stretching (0.5x, 0.8x, 1.25x, 2.0x)
    {
        constexpr double kSr = 48000.0;
        auto sine440 = makeSineBuffer(2, 48000, kSr, 440.0, 0.6f);
        double worstCents = 0.0;
        for (bool isPro : { false, true })
        {
            for (double r : { 0.5, 0.8, 1.25, 2.0 })
            {
                SpectralEngine eng(isPro);
                const auto res = renderOfflineStretch(eng, sine440, kSr, r, 0.0, 100.0f, 128.0f, StretchQualityMode::HighQualityOffline);
                const double measured = measureSineFrequencyHz(res.buffer.getReadPointer(0), res.buffer.getNumSamples(), kSr);
                worstCents = std::max(worstCents, frequencyErrorCents(measured, 440.0));
            }
        }
        check(worstCents <= 1.0,
              "SpectralEngine (Complex & ComplexPro): 440 Hz sinusoid remains within <= 1.0 cent across 0.5x-2.0x",
              "worstCents=" + std::to_string(worstCents));
    }

    // 5. Independent pitch shift (+3, -3, +12, -12 semitones) while preserving/stretching duration
    {
        constexpr double kSr = 48000.0;
        auto sine440 = makeSineBuffer(2, 48000, kSr, 440.0, 0.6f);
        double worstCents = 0.0;
        bool lenOk = true;
        for (double st : { -12.0, -3.0, 3.0, 12.0 })
        {
            SpectralEngine eng(false);
            const auto res = renderOfflineStretch(eng, sine440, kSr, 1.25, st, 100.0f, 128.0f, StretchQualityMode::HighQualityOffline);
            const double measured = measureSineFrequencyHz(res.buffer.getReadPointer(0), res.buffer.getNumSamples(), kSr);
            const double expectedHz = 440.0 * std::pow(2.0, st / 12.0);
            worstCents = std::max(worstCents, frequencyErrorCents(measured, expectedHz));
            if (std::abs(res.actualSamples - res.expectedSamples) > 1)
                lenOk = false;
        }
        check(lenOk && worstCents <= 2.5,
              "SpectralEngine (R3): independent pitch shifts (-12/-3/+3/+12 st @ 1.25x) hit target pitch & duration",
              "worstCents=" + std::to_string(worstCents));
    }

    // 6. Complex Pro Formant preservation (0% vs 100%) & Envelope weighting on harmonic vowel signal
    {
        constexpr double kSr = 48000.0;
        const int numSamples = 48000;
        // Synthesize vowel-like rich harmonic stack (f0 = 140 Hz) shaped by two fixed vocal formants:
        // F1 = 650 Hz (BW 140 Hz), F2 = 1750 Hz (BW 220 Hz)
        juce::AudioBuffer<float> vowel(2, numSamples);
        vowel.clear();
        const double f0 = 140.0;
        for (int h = 1; h <= 30; ++h)
        {
            const double fh = f0 * static_cast<double>(h);
            const double g1 = std::exp(-0.5 * std::pow((fh - 650.0) / 140.0, 2.0));
            const double g2 = 0.75 * std::exp(-0.5 * std::pow((fh - 1750.0) / 220.0, 2.0));
            const double amp = 0.08 + 0.45 * g1 + 0.35 * g2;
            for (int i = 0; i < numSamples; ++i)
            {
                const float v = static_cast<float>(amp * std::sin(kTwoPi * fh * static_cast<double>(i) / kSr));
                vowel.addSample(0, i, v * 0.12f);
                vowel.addSample(1, i, v * 0.12f);
            }
        }

        // Transpose UP +7 semitones (~1.5x frequency):
        // - Without formant preservation (Complex / Formants=0%), F1 shifts 650 -> ~975 Hz & F2 shifts 1750 -> ~2625 Hz.
        // - With ComplexPro (Formants=100%), F1/F2 spectral envelope remains anchored near 650 Hz & 1750 Hz!
        SpectralEngine shiftedEng(false);
        SpectralEngine proPreserved(true);
        SpectralEngine proLowEnv(true);
        SpectralEngine proHighEnv(true);

        const auto resShifted = renderOfflineStretch(shiftedEng, vowel, kSr, 1.0, 7.0, 0.0f, 128.0f, StretchQualityMode::HighQualityOffline);
        const auto resPro = renderOfflineStretch(proPreserved, vowel, kSr, 1.0, 7.0, 100.0f, 128.0f, StretchQualityMode::HighQualityOffline);
        const auto resEnvDark = renderOfflineStretch(proLowEnv, vowel, kSr, 1.0, 0.0, 100.0f, 32.0f, StretchQualityMode::HighQualityOffline);
        const auto resEnvBright = renderOfflineStretch(proHighEnv, vowel, kSr, 1.0, 0.0, 100.0f, 224.0f, StretchQualityMode::HighQualityOffline);

        auto origBandRatio = [&](const juce::AudioBuffer<float>& b) {
            const double origF = measureBandEnergy(b.getReadPointer(0), b.getNumSamples(), kSr, 500.0, 820.0)
                               + measureBandEnergy(b.getReadPointer(0), b.getNumSamples(), kSr, 1500.0, 2000.0);
            const double shiftF = measureBandEnergy(b.getReadPointer(0), b.getNumSamples(), kSr, 920.0, 1300.0)
                                + measureBandEnergy(b.getReadPointer(0), b.getNumSamples(), kSr, 2350.0, 3100.0);
            return origF / std::max(1e-12, origF + shiftF);
        };

        const double ratioShifted = origBandRatio(resShifted.buffer);
        const double ratioPro = origBandRatio(resPro.buffer);

        // Verify Envelope dark (32) vs bright (224) measurably shifts broadband FFT spectral centroid
        auto measureCentroidHz = [&](const juce::AudioBuffer<float>& b) {
            constexpr int kOrder = 12; // 4096-pt FFT
            constexpr int kN = 1 << kOrder;
            juce::dsp::FFT fft(kOrder);
            std::vector<float> buf(static_cast<size_t>(kN) * 2, 0.0f);
            const int start = std::max(0, (b.getNumSamples() - kN) / 2);
            const float* src = b.getReadPointer(0);
            for (int i = 0; i < kN && start + i < b.getNumSamples(); ++i)
            {
                const float w = static_cast<float>(0.5 * (1.0 - std::cos(kTwoPi * i / static_cast<double>(kN - 1))));
                buf[static_cast<size_t>(i)] = src[start + i] * w;
            }
            fft.performRealOnlyForwardTransform(buf.data(), true);
            double num = 0.0, den = 0.0;
            const double binHz = kSr / static_cast<double>(kN);
            for (int k = 1; k <= kN / 2; ++k)
            {
                const double re = buf[static_cast<size_t>(k * 2)];
                const double im = buf[static_cast<size_t>(k * 2 + 1)];
                const double mag = std::sqrt(re * re + im * im);
                num += (static_cast<double>(k) * binHz) * mag;
                den += mag;
            }
            return (den > 1e-12) ? (num / den) : 0.0;
        };

        const double darkCentroid = measureCentroidHz(resEnvDark.buffer);
        const double brightCentroid = measureCentroidHz(resEnvBright.buffer);

        check(ratioPro > ratioShifted + 0.30 && brightCentroid > darkCentroid + 80.0,
              "SpectralEngine (ComplexPro): preserves vocal formant envelope (+7 st) & shifts spectral centroid via Envelope",
              "origRatioPro=" + std::to_string(ratioPro) + " origRatioShifted=" + std::to_string(ratioShifted)
                  + " darkHz=" + std::to_string(darkCentroid) + " brightHz=" + std::to_string(brightCentroid));
    }

    // 7. Mono L == R stereo coherence AND distinct stereo L/R image preservation
    {
        constexpr double kSr = 48000.0;
        auto monoStereo = makeSineBuffer(2, 24000, kSr, 440.0, 0.6f);
        float maxLRDiff = 0.0f;
        for (double r : { 0.5, 0.8, 1.25, 2.0 })
        {
            SpectralEngine eng(true);
            const auto res = renderOfflineStretch(eng, monoStereo, kSr, r, 0.0, 100.0f, 128.0f, StretchQualityMode::HighQualityOffline);
            const float* l = res.buffer.getReadPointer(0);
            const float* rCh = res.buffer.getReadPointer(1);
            for (int i = 0; i < res.buffer.getNumSamples(); ++i)
                maxLRDiff = std::max(maxLRDiff, std::abs(l[i] - rCh[i]));
        }
        check(maxLRDiff <= 1e-5f,
              "SpectralEngine (R3 OptionChannelsTogether): identical mono on L & R stays identical on output",
              "maxLRDiff=" + std::to_string(maxLRDiff));

        // Panned stereo (signal only on Left channel) preserves stereo separation cleanly
        juce::AudioBuffer<float> pannedLeft(2, 24000);
        pannedLeft.clear();
        for (int i = 0; i < 24000; ++i)
            pannedLeft.setSample(0, i, 0.6f * static_cast<float>(std::sin(kTwoPi * 330.0 * i / kSr)));
        SpectralEngine stEng(false);
        const auto stRes = renderOfflineStretch(stEng, pannedLeft, kSr, 1.3);
        const double lDb = measureInteriorRmsDb(stRes.buffer.getReadPointer(0), stRes.buffer.getNumSamples());
        const double rDb = measureInteriorRmsDb(stRes.buffer.getReadPointer(1), stRes.buffer.getNumSamples());
        check(lDb > -12.0 && (lDb - rDb) > 30.0,
              "SpectralEngine (R3): preserves L/R stereo separation (>30 dB isolation on hard-panned source)",
              "lDb=" + std::to_string(lDb) + " rDb=" + std::to_string(rDb));
    }

    // 8. Edge cases: silence, very short clip (32 samples), seek & live RT ratio sweep
    {
        constexpr double kSr = 48000.0;
        juce::AudioBuffer<float> silence(2, 8192);
        silence.clear();
        SpectralEngine eng(true);
        const auto silRes = renderOfflineStretch(eng, silence, kSr, 1.5);
        float maxSil = 0.0f;
        for (int i = 0; i < silRes.buffer.getNumSamples(); ++i)
            maxSil = std::max(maxSil, std::abs(silRes.buffer.getSample(0, i)));

        auto tiny = makeSineBuffer(2, 32, kSr, 440.0, 0.5f);
        const auto tinyRes = renderOfflineStretch(eng, tiny, kSr, 2.0);

        // Live RT ratio sweep (0.75x -> 1.5x)
        auto sweepSrc = makeSineBuffer(2, 24000, kSr, 440.0, 0.5f);
        eng.prepare(kSr, 256, 2, StretchQualityMode::RealTime);
        eng.seek(0);
        std::vector<float> outL(512), outR(512);
        float* outPtrs[2] = { outL.data(), outR.data() };
        bool sweepFinite = true;
        int totalSweepOut = 0;
        int pos = 0;
        for (int blk = 0; blk < 60 && pos + 256 <= sweepSrc.getNumSamples(); ++blk)
        {
            eng.setTimeRatio(0.75 + 0.75 * (static_cast<double>(blk) / 60.0));
            const float* inPtrs[2] = { sweepSrc.getReadPointer(0) + pos, sweepSrc.getReadPointer(1) + pos };
            int consumed = 0;
            const int got = eng.process(inPtrs, 256, outPtrs, 512, &consumed);
            pos += consumed;
            totalSweepOut += got;
            for (int i = 0; i < got; ++i)
                if (!std::isfinite(outL[static_cast<size_t>(i)]) || !std::isfinite(outR[static_cast<size_t>(i)]))
                    sweepFinite = false;
        }

        check(maxSil < 1e-6f && bufferAllFinite(tinyRes.buffer)
                  && std::abs(tinyRes.actualSamples - tinyRes.expectedSamples) <= 1
                  && sweepFinite && totalSweepOut > 0,
              "SpectralEngine (R3): handles silence, 32-sample tiny clip, seek & live RT ratio sweep cleanly");
    }
}

void runTonesAndTextureTests()
{
    constexpr double kSr = 48000.0;
    auto maxAbsDiff = [](const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) -> float
    {
        const int chs = std::min(a.getNumChannels(), b.getNumChannels());
        const int n = std::min(a.getNumSamples(), b.getNumSamples());
        float m = 0.0f;
        for (int ch = 0; ch < chs; ++ch)
            for (int i = 0; i < n; ++i)
                m = std::max(m, std::abs(a.getSample(ch, i) - b.getSample(ch, i)));
        return m;
    };

    // 1. Factory registration & Auto-mode parameter routing
    {
        auto tones = createStretchEngine(WarpMode::Tones);
        auto texture = createStretchEngine(WarpMode::Texture);

        // Verify Auto mode resolves solo tonal vocal -> TonesEngine, ambient pad -> TextureEngine
        juce::AudioBuffer<float> soloTone(2, static_cast<int>(kSr * 2.0));
        for (int i = 0; i < soloTone.getNumSamples(); ++i)
        {
            const double t = static_cast<double>(i) / kSr;
            const float v = static_cast<float>(0.65 * std::sin(kTwoPi * 220.0 * t)
                                             + 0.20 * std::sin(kTwoPi * 440.0 * t)
                                             + 0.08 * std::sin(kTwoPi * 660.0 * t));
            soloTone.setSample(0, i, v);
            soloTone.setSample(1, i, v);
        }
        const auto vocalSummary = TransientAnalyzer::analyze(soloTone, kSr);
        WarpParameters vocalParams;
        vocalParams.mode = WarpMode::Auto;
        vocalParams.resolvedAutoMode = vocalSummary.suggestedMode;
        vocalParams.tonesGrainSizeMs = 45.0f;
        auto autoVocalEng = createStretchEngineForParams(vocalParams);

        juce::AudioBuffer<float> ambientNoise(2, static_cast<int>(kSr * 2.0));
        uint32_t rng = 0x12345678u;
        for (int i = 0; i < ambientNoise.getNumSamples(); ++i)
        {
            rng = rng * 1664525u + 1013904223u;
            const float n = (static_cast<float>(rng >> 8) / 8388608.0f - 1.0f) * 0.25f;
            ambientNoise.setSample(0, i, n);
            ambientNoise.setSample(1, i, n);
        }
        const auto ambSummary = TransientAnalyzer::analyze(ambientNoise, kSr);
        WarpParameters ambParams;
        ambParams.mode = WarpMode::Auto;
        ambParams.resolvedAutoMode = ambSummary.suggestedMode;
        ambParams.textureGrainSizeMs = 90.0f;
        ambParams.textureFluctuation = 40.0f;
        auto autoAmbEng = createStretchEngineForParams(ambParams);

        check(tones && tones->getMode() == WarpMode::Tones
                  && texture && texture->getMode() == WarpMode::Texture
                  && autoVocalEng && autoVocalEng->getMode() == WarpMode::Tones
                  && autoAmbEng && autoAmbEng->getMode() == WarpMode::Texture,
              "IStretchEngine factory: registers Tones & Texture and routes Auto mode via TransientAnalyzer");
    }

    // 2. TonesEngine: YIN pitch tracker accuracy across bass, vocal, A4, high solo & unvoiced noise
    {
        const double testFreqs[] = { 82.41, 220.0, 440.0, 880.0 };
        bool yinOk = true;
        std::string yinDetail;
        for (double f : testFreqs)
        {
            TonesEngine eng;
            eng.setGrainSizeMs(30.0f);
            auto src = makeSineBuffer(2, static_cast<int>(kSr * 0.6), kSr, f, 0.7f);
            const auto res = renderOfflineStretch(eng, src, kSr, 1.25, 0.0, 100.0f, 128.0f, StretchQualityMode::HighQualityOffline);
            (void)res;
            const double detected = eng.getLastDetectedPitchHz();
            const double errCents = frequencyErrorCents(detected, f);
            if (!eng.isLastFrameVoiced() || errCents > 15.0)
            {
                yinOk = false;
                yinDetail += "f=" + std::to_string(f) + " det=" + std::to_string(detected) + " ";
            }
        }

        // Unvoiced white noise should not be falsely locked as strongly voiced
        TonesEngine noiseEng;
        juce::AudioBuffer<float> white(2, static_cast<int>(kSr * 0.4));
        uint32_t rng = 0xCAFEBABEu;
        for (int i = 0; i < white.getNumSamples(); ++i)
        {
            rng = rng * 1664525u + 1013904223u;
            const float v = (static_cast<float>(rng >> 8) / 8388608.0f - 1.0f) * 0.4f;
            white.setSample(0, i, v);
            white.setSample(1, i, v);
        }
        (void)renderOfflineStretch(noiseEng, white, kSr, 1.25);
        const bool unvoicedOk = !noiseEng.isLastFrameVoiced();

        check(yinOk && unvoicedOk,
              "TonesEngine (YIN): tracks bass/vocal/A4/solo (82-880 Hz) accurately & marks noise unvoiced",
              yinDetail + (unvoicedOk ? "" : "noise_voiced "));
    }

    // 3. TonesEngine: Bit-identical bypass at 1.0x across 44.1-192 kHz (mono & stereo)
    {
        const double rates[] = { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 };
        bool bypassOk = true;
        for (double sr : rates)
        {
            for (int ch = 1; ch <= 2; ++ch)
            {
                auto src = makeSineBuffer(ch, 4096, sr, 440.0, 0.7f);
                TonesEngine eng;
                const auto res = renderOfflineStretch(eng, src, sr, 1.0, 0.0, 100.0f, 128.0f, StretchQualityMode::RealTime);
                if (!res.bypassed || res.actualSamples != src.getNumSamples() || maxAbsDiff(src, res.buffer) != 0.0f)
                    bypassOk = false;
            }
        }
        check(bypassOk, "TonesEngine: unity ratio (1.0x, 0 st) is bit-identical bypass across 44.1-192 kHz");
    }

    // 4. TonesEngine: Offline duration within <= 1 sample across 0.25x-4.0x (RT & HQ)
    {
        const double ratios[] = { 0.25, 0.5, 0.8, 1.25, 2.0, 4.0 };
        auto src = makeSineBuffer(2, 24000, kSr, 220.0, 0.6f);
        bool durOk = true;
        std::string detail;
        for (auto q : { StretchQualityMode::RealTime, StretchQualityMode::HighQualityOffline })
        {
            for (double r : ratios)
            {
                TonesEngine eng;
                const auto res = renderOfflineStretch(eng, src, kSr, r, 0.0, 100.0f, 128.0f, q);
                const int64_t err = std::abs(res.actualSamples - res.expectedSamples);
                if (err > 1 || !bufferAllFinite(res.buffer))
                {
                    durOk = false;
                    detail += "r=" + std::to_string(r) + " err=" + std::to_string(err) + " ";
                }
            }
        }
        check(durOk, "TonesEngine: offline duration matches target ratio within <= 1 sample (0.25x-4.0x, RT & HQ)", detail);
    }

    // 5. TonesEngine: 440 Hz sinusoid remains within <= 1.0 cent across 0.5x-2.0x and Grain Size 15-80 ms
    {
        const double ratios[] = { 0.5, 0.8, 1.25, 2.0 };
        const float grainSizes[] = { 15.0f, 30.0f, 80.0f };
        auto src = makeSineBuffer(2, static_cast<int>(kSr * 1.2), kSr, 440.0, 0.7f);
        bool pitchOk = true;
        double worstCents = 0.0;
        std::string detail;

        for (float gs : grainSizes)
        {
            for (double r : ratios)
            {
                TonesEngine eng;
                eng.setGrainSizeMs(gs);
                const auto res = renderOfflineStretch(eng, src, kSr, r, 0.0, 100.0f, 128.0f, StretchQualityMode::HighQualityOffline);
                const double freq = measureSineFrequencyHz(res.buffer.getReadPointer(0), res.buffer.getNumSamples(), kSr);
                const double cents = frequencyErrorCents(freq, 440.0);
                worstCents = std::max(worstCents, cents);
                if (cents > 1.0)
                {
                    pitchOk = false;
                    detail += "gs=" + std::to_string(static_cast<int>(gs)) + " r=" + std::to_string(r)
                           + " cents=" + std::to_string(cents) + " ";
                }
            }
        }
        check(pitchOk, "TonesEngine: 440 Hz sinusoid stays within <= 1.0 cent across 0.5x-2.0x & Grain Size 15-80 ms",
              detail + "worstCents=" + std::to_string(worstCents));
    }

    // 6. TonesEngine: Independent pitch shifts (-12, -3, +3, +12 st @ 1.25x) hit exact duration & pitch
    {
        const double shifts[] = { -12.0, -3.0, 3.0, 12.0 };
        auto src = makeSineBuffer(2, static_cast<int>(kSr * 1.0), kSr, 440.0, 0.65f);
        bool ok = true;
        std::string detail;
        for (double st : shifts)
        {
            TonesEngine eng;
            const auto res = renderOfflineStretch(eng, src, kSr, 1.25, st, 100.0f, 128.0f, StretchQualityMode::HighQualityOffline);
            const double targetFreq = 440.0 * std::pow(2.0, st / 12.0);
            const double estFreq = measureSineFrequencyHz(res.buffer.getReadPointer(0), res.buffer.getNumSamples(), kSr);
            const double errCents = frequencyErrorCents(estFreq, targetFreq);
            const int64_t durErr = std::abs(res.actualSamples - res.expectedSamples);
            if (durErr > 1 || errCents > 2.5 || !bufferAllFinite(res.buffer))
            {
                ok = false;
                detail += "st=" + std::to_string(st) + " durErr=" + std::to_string(durErr)
                       + " errCents=" + std::to_string(errCents) + " ";
            }
        }
        check(ok, "TonesEngine: independent pitch shifts (-12/-3/+3/+12 st @ 1.25x) hit target pitch & duration", detail);
    }

    // 7. TonesEngine: Mono L==R identity, Stereo separation (>60 dB), silence, tiny clip, seek & RT sweep
    {
        // Mono L == R identity
        auto monoLR = makeSineBuffer(2, 24000, kSr, 330.0, 0.6f);
        TonesEngine eng;
        const auto monoRes = renderOfflineStretch(eng, monoLR, kSr, 1.35, 2.0);
        float maxLR = 0.0f;
        for (int i = 0; i < monoRes.buffer.getNumSamples(); ++i)
            maxLR = std::max(maxLR, std::abs(monoRes.buffer.getSample(0, i) - monoRes.buffer.getSample(1, i)));

        // Hard-panned stereo isolation (L only -> R remains silent)
        juce::AudioBuffer<float> hardL(2, 24000);
        hardL.clear();
        for (int i = 0; i < hardL.getNumSamples(); ++i)
            hardL.setSample(0, i, 0.7f * std::sin(static_cast<float>(kTwoPi * 330.0 * i / kSr)));
        const auto panRes = renderOfflineStretch(eng, hardL, kSr, 1.4);
        double rmsL = 0.0, rmsR = 0.0;
        for (int i = 0; i < panRes.buffer.getNumSamples(); ++i)
        {
            const double l = panRes.buffer.getSample(0, i);
            const double r = panRes.buffer.getSample(1, i);
            rmsL += l * l;
            rmsR += r * r;
        }
        const double isolationDb = 10.0 * std::log10((rmsL + 1e-18) / (rmsR + 1e-18));

        // Silence -> exact digital zero
        juce::AudioBuffer<float> silence(2, 8192);
        silence.clear();
        const auto silRes = renderOfflineStretch(eng, silence, kSr, 1.5);
        float maxSil = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < silRes.buffer.getNumSamples(); ++i)
                maxSil = std::max(maxSil, std::abs(silRes.buffer.getSample(ch, i)));

        // Tiny 32-sample clip
        auto tiny = makeSineBuffer(2, 32, kSr, 440.0, 0.5f);
        const auto tinyRes = renderOfflineStretch(eng, tiny, kSr, 2.0);

        // Seek repeatability + live RT sweep
        auto sweepSrc = makeSineBuffer(2, 24000, kSr, 261.63, 0.55f);
        eng.prepare(kSr, 256, 2, StretchQualityMode::RealTime);
        eng.seek(0);
        std::vector<float> outL(512), outR(512);
        float* outPtrs[2] = { outL.data(), outR.data() };
        bool sweepFinite = true;
        int totalOut = 0;
        int pos = 0;
        for (int blk = 0; blk < 60 && pos + 256 <= sweepSrc.getNumSamples(); ++blk)
        {
            eng.setTimeRatio(0.65 + 0.85 * (static_cast<double>(blk) / 60.0));
            eng.setGrainSizeMs(18.0f + 42.0f * (static_cast<float>(blk) / 60.0f));
            const float* inPtrs[2] = { sweepSrc.getReadPointer(0) + pos, sweepSrc.getReadPointer(1) + pos };
            int consumed = 0;
            const int got = eng.process(inPtrs, 256, outPtrs, 512, &consumed);
            pos += consumed;
            totalOut += got;
            for (int i = 0; i < got; ++i)
                if (!std::isfinite(outL[static_cast<size_t>(i)]) || !std::isfinite(outR[static_cast<size_t>(i)]))
                    sweepFinite = false;
        }

        check(maxLR == 0.0f && isolationDb > 60.0 && maxSil == 0.0f
                  && bufferAllFinite(tinyRes.buffer)
                  && std::abs(tinyRes.actualSamples - tinyRes.expectedSamples) <= 1
                  && sweepFinite && totalOut > 0,
              "TonesEngine: mono L==R exact, >60 dB stereo isolation, silence, tiny clip & live RT sweep");
    }

    // 8. TextureEngine: Bit-identical bypass at 1.0x across 44.1-192 kHz (mono & stereo)
    {
        const double rates[] = { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 };
        bool bypassOk = true;
        for (double sr : rates)
        {
            for (int ch = 1; ch <= 2; ++ch)
            {
                auto src = makeSineBuffer(ch, 4096, sr, 440.0, 0.6f);
                TextureEngine eng;
                const auto res = renderOfflineStretch(eng, src, sr, 1.0, 0.0, 100.0f, 128.0f, StretchQualityMode::RealTime);
                if (!res.bypassed || res.actualSamples != src.getNumSamples() || maxAbsDiff(src, res.buffer) != 0.0f)
                    bypassOk = false;
            }
        }
        check(bypassOk, "TextureEngine: unity ratio (1.0x, 0 st) is bit-identical bypass across 44.1-192 kHz");
    }

    // 9. TextureEngine: Offline duration within <= 1 sample across 0.25x-4.0x (RT & HQ)
    {
        const double ratios[] = { 0.25, 0.5, 0.8, 1.25, 2.0, 4.0 };
        auto src = makeSineBuffer(2, 24000, kSr, 220.0, 0.5f);
        bool durOk = true;
        std::string detail;
        for (auto q : { StretchQualityMode::RealTime, StretchQualityMode::HighQualityOffline })
        {
            for (double r : ratios)
            {
                TextureEngine eng;
                const auto res = renderOfflineStretch(eng, src, kSr, r, 0.0, 100.0f, 128.0f, q);
                const int64_t err = std::abs(res.actualSamples - res.expectedSamples);
                if (err > 1 || !bufferAllFinite(res.buffer))
                {
                    durOk = false;
                    detail += "r=" + std::to_string(r) + " err=" + std::to_string(err) + " ";
                }
            }
        }
        check(durOk, "TextureEngine: offline duration matches target ratio within <= 1 sample (0.25x-4.0x, RT & HQ)", detail);
    }

    // 10. TextureEngine: 440 Hz center frequency & decoupled pitch shifts (-12/-3/+3/+12 st @ 1.25x)
    {
        auto measurePeakFreqHz = [&](const juce::AudioBuffer<float>& buf) -> double
        {
            constexpr int kOrder = 13; // 8192-pt FFT (~5.86 Hz bin spacing + parabolic peak refinement)
            constexpr int kN = 1 << kOrder;
            juce::dsp::FFT fft(kOrder);
            std::vector<float> fftBuf(static_cast<size_t>(2 * kN), 0.0f);
            const int start = std::max(0, (buf.getNumSamples() - kN) / 2);
            const int len = std::min(kN, buf.getNumSamples() - start);
            for (int i = 0; i < len; ++i)
            {
                const float w = 0.5f * (1.0f - std::cos(static_cast<float>(kTwoPi * i / (len - 1))));
                fftBuf[static_cast<size_t>(i)] = buf.getSample(0, start + i) * w;
            }
            fft.performFrequencyOnlyForwardTransform(fftBuf.data(), true);
            int peakBin = 2;
            float peakMag = -1.0f;
            for (int b = 2; b < kN / 2 - 2; ++b)
            {
                if (fftBuf[static_cast<size_t>(b)] > peakMag)
                {
                    peakMag = fftBuf[static_cast<size_t>(b)];
                    peakBin = b;
                }
            }
            // Log-magnitude parabolic peak interpolation
            const double y0 = std::log(static_cast<double>(fftBuf[static_cast<size_t>(peakBin - 1)]) + 1e-12);
            const double y1 = std::log(static_cast<double>(fftBuf[static_cast<size_t>(peakBin)]) + 1e-12);
            const double y2 = std::log(static_cast<double>(fftBuf[static_cast<size_t>(peakBin + 1)]) + 1e-12);
            const double denom = 2.0 * (y0 - 2.0 * y1 + y2);
            const double delta = (std::abs(denom) > 1e-12) ? std::clamp((y0 - y2) / denom, -0.5, 0.5) : 0.0;
            return (static_cast<double>(peakBin) + delta) * kSr / static_cast<double>(kN);
        };

        auto src = makeSineBuffer(2, static_cast<int>(kSr * 1.0), kSr, 440.0, 0.65f);
        bool ok = true;
        std::string detail;
        // Strict <= 1.0 cent check on 440 Hz sinusoid across 0.5x-2.0x (Fluctuation = 0 %)
        for (double r : { 0.5, 0.8, 1.25, 2.0 })
        {
            TextureEngine eng;
            eng.setTextureParameters(80.0f, 0.0f);
            const auto res = renderOfflineStretch(eng, src, kSr, r, 0.0, 100.0f, 128.0f, StretchQualityMode::HighQualityOffline);
            const double estHz = measureSineFrequencyHz(res.buffer.getReadPointer(0), res.buffer.getNumSamples(), kSr);
            const double errCents = frequencyErrorCents(estHz, 440.0);
            if (errCents > 1.0 || std::abs(res.actualSamples - res.expectedSamples) > 1)
            {
                ok = false;
                detail += "r=" + std::to_string(r) + " estHz=" + std::to_string(estHz)
                       + " errCents=" + std::to_string(errCents) + " ";
            }
        }
        // Decoupled pitch shifts (-12/-3/+3/+12 st @ 1.25x)
        const double shifts[] = { -12.0, -3.0, 3.0, 12.0 };
        for (double st : shifts)
        {
            TextureEngine eng;
            eng.setTextureParameters(80.0f, 0.0f);
            const auto res = renderOfflineStretch(eng, src, kSr, 1.25, st, 100.0f, 128.0f, StretchQualityMode::HighQualityOffline);
            const double targetFreq = 440.0 * std::pow(2.0, st / 12.0);
            const double peakHz = measurePeakFreqHz(res.buffer);
            const double errCents = frequencyErrorCents(peakHz, targetFreq);
            if (errCents > 2.5 || std::abs(res.actualSamples - res.expectedSamples) > 1)
            {
                ok = false;
                detail += "st=" + std::to_string(st) + " peakHz=" + std::to_string(peakHz)
                       + " errCents=" + std::to_string(errCents) + " ";
            }
        }
        check(ok, "TextureEngine: 440 Hz stays within <= 1.0 cent (0.5x-2.0x) & hits -12/-3/+3/+12 st shifts", detail);
    }

    // 11. TextureEngine: Grain Size & Fluctuation shape ambient texture while keeping RMS stable
    {
        // Build stereo ambient noise pad
        juce::AudioBuffer<float> pad(2, static_cast<int>(kSr * 1.2));
        uint32_t rng = 0x55AA33CCu;
        float lp0 = 0.0f, lp1 = 0.0f;
        for (int i = 0; i < pad.getNumSamples(); ++i)
        {
            rng = rng * 1664525u + 1013904223u;
            const float n0 = (static_cast<float>(rng >> 8) / 8388608.0f - 1.0f) * 0.5f;
            rng = rng * 1664525u + 1013904223u;
            const float n1 = (static_cast<float>(rng >> 8) / 8388608.0f - 1.0f) * 0.5f;
            lp0 += 0.06f * (n0 - lp0);
            lp1 += 0.06f * (n1 - lp1);
            pad.setSample(0, i, lp0);
            pad.setSample(1, i, lp1);
        }

        TextureEngine engRegular;
        engRegular.setTextureParameters(50.0f, 0.0f);
        const auto resRegular = renderOfflineStretch(engRegular, pad, kSr, 1.8);

        TextureEngine engFluct;
        engFluct.setTextureParameters(120.0f, 80.0f);
        const auto resFluct = renderOfflineStretch(engFluct, pad, kSr, 1.8);

        auto rmsOf = [](const juce::AudioBuffer<float>& b)
        {
            double s = 0.0;
            const int n = b.getNumSamples();
            for (int i = 0; i < n; ++i)
                s += static_cast<double>(b.getSample(0, i)) * static_cast<double>(b.getSample(0, i));
            return std::sqrt(s / std::max(1, n));
        };
        const double rmsSrc = rmsOf(pad);
        const double rmsReg = rmsOf(resRegular.buffer);
        const double rmsFlu = rmsOf(resFluct.buffer);
        const float cloudDiff = maxAbsDiff(resRegular.buffer, resFluct.buffer);

        check(cloudDiff > 0.01f
                  && rmsReg > rmsSrc * 0.4 && rmsReg < rmsSrc * 2.0
                  && rmsFlu > rmsSrc * 0.4 && rmsFlu < rmsSrc * 2.0,
              "TextureEngine: Grain Size & Fluctuation modulate granular cloud while preserving steady ambient RMS",
              "diff=" + std::to_string(cloudDiff) + " rmsSrc=" + std::to_string(rmsSrc)
                  + " rmsReg=" + std::to_string(rmsReg) + " rmsFlu=" + std::to_string(rmsFlu));
    }

    // 12. TextureEngine: Mono L==R exact (even at Fluctuation=100%), >60 dB stereo isolation, seek repeatability & edges
    {
        auto monoLR = makeSineBuffer(2, 24000, kSr, 330.0, 0.6f);
        TextureEngine eng;
        eng.setTextureParameters(70.0f, 100.0f);
        const auto passA = renderOfflineStretch(eng, monoLR, kSr, 1.6, 3.0);
        const auto passB = renderOfflineStretch(eng, monoLR, kSr, 1.6, 3.0);

        float maxLR = 0.0f;
        for (int i = 0; i < passA.buffer.getNumSamples(); ++i)
            maxLR = std::max(maxLR, std::abs(passA.buffer.getSample(0, i) - passA.buffer.getSample(1, i)));
        const float repeatDiff = maxAbsDiff(passA.buffer, passB.buffer);

        // Hard-panned stereo isolation
        juce::AudioBuffer<float> hardL(2, 24000);
        hardL.clear();
        for (int i = 0; i < hardL.getNumSamples(); ++i)
            hardL.setSample(0, i, 0.6f * std::sin(static_cast<float>(kTwoPi * 330.0 * i / kSr)));
        const auto panRes = renderOfflineStretch(eng, hardL, kSr, 1.5);
        double rmsL = 0.0, rmsR = 0.0;
        for (int i = 0; i < panRes.buffer.getNumSamples(); ++i)
        {
            const double l = panRes.buffer.getSample(0, i);
            const double r = panRes.buffer.getSample(1, i);
            rmsL += l * l;
            rmsR += r * r;
        }
        const double isolationDb = 10.0 * std::log10((rmsL + 1e-18) / (rmsR + 1e-18));

        // Silence + tiny clip + live RT sweep
        juce::AudioBuffer<float> silence(2, 8192);
        silence.clear();
        const auto silRes = renderOfflineStretch(eng, silence, kSr, 1.5);
        float maxSil = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < silRes.buffer.getNumSamples(); ++i)
                maxSil = std::max(maxSil, std::abs(silRes.buffer.getSample(ch, i)));

        auto tiny = makeSineBuffer(2, 32, kSr, 440.0, 0.5f);
        const auto tinyRes = renderOfflineStretch(eng, tiny, kSr, 2.0);

        auto sweepSrc = makeSineBuffer(2, 24000, kSr, 220.0, 0.5f);
        eng.prepare(kSr, 256, 2, StretchQualityMode::RealTime);
        eng.seek(0);
        std::vector<float> outL(512), outR(512);
        float* outPtrs[2] = { outL.data(), outR.data() };
        bool sweepFinite = true;
        int totalOut = 0;
        int pos = 0;
        for (int blk = 0; blk < 60 && pos + 256 <= sweepSrc.getNumSamples(); ++blk)
        {
            eng.setTimeRatio(0.5 + 1.5 * (static_cast<double>(blk) / 60.0));
            eng.setTextureParameters(25.0f + 120.0f * (static_cast<float>(blk) / 60.0f),
                                     static_cast<float>(blk) * 1.5f);
            const float* inPtrs[2] = { sweepSrc.getReadPointer(0) + pos, sweepSrc.getReadPointer(1) + pos };
            int consumed = 0;
            const int got = eng.process(inPtrs, 256, outPtrs, 512, &consumed);
            pos += consumed;
            totalOut += got;
            for (int i = 0; i < got; ++i)
                if (!std::isfinite(outL[static_cast<size_t>(i)]) || !std::isfinite(outR[static_cast<size_t>(i)]))
                    sweepFinite = false;
        }

        check(maxLR == 0.0f && repeatDiff == 0.0f && isolationDb > 60.0 && maxSil == 0.0f
                  && bufferAllFinite(tinyRes.buffer)
                  && std::abs(tinyRes.actualSamples - tinyRes.expectedSamples) <= 1
                  && sweepFinite && totalOut > 0,
              "TextureEngine: mono L==R exact (Fluct=100%), deterministic repeat, >60 dB stereo, silence, tiny & RT sweep");
    }
}

void runPhase6IntegrationTests()
{
    constexpr double kSr = 48000.0;

    // 1. AudioQuantizer: straight, triplet (1/8T), Strength (50% vs 100%), Swing & locked bounds
    {
        // 4 beats at 120 BPM = 96000 samples (24000 samples/beat)
        const int64_t totalSamples = 96000;
        WarpMap map(totalSamples, kSr, 120.0);
        map.setBoundsLocked(true, false);

        // Off-grid transient at beat 1.07 (25680 samples) & beat 2.31 (~1/8T = 2.3333)
        std::vector<TransientCandidate> transients = {
            { static_cast<int64_t>(std::llround(1.07 * 24000.0)), 0.9f },
            { static_cast<int64_t>(std::llround(2.31 * 24000.0)), 0.85f }
        };

        // 1a. Straight 1/4 @ 50% strength
        WarpMap mapHalf = map;
        QuantizeOptions optHalf;
        optHalf.gridBeats = AudioQuantizer::kGridQuarter;
        optHalf.strengthPercent = 50.0f;
        optHalf.swingPercent = 0.0f;
        const auto resHalf = AudioQuantizer::quantizeWarpMap(mapHalf, transients, optHalf, true);
        const double beatHalf = mapHalf.sourceToBeat(static_cast<double>(transients[0].samplePosition));
        const bool halfOk = mapHalf.isValid() && resHalf.markersAdded == 2
                         && std::abs(beatHalf - 1.035) < 1e-4
                         && mapHalf[0].beatPosition == 0.0 && std::abs(mapHalf[mapHalf.size() - 1].beatPosition - 4.0) < 1e-6;

        // 1b. Triplet 1/8T @ 100% strength -> 2.31 snaps cleanly to 7/3 = 2.333333...
        WarpMap mapTrip = map;
        QuantizeOptions optTrip;
        optTrip.gridBeats = AudioQuantizer::kGridEighthTriplet;
        optTrip.strengthPercent = 100.0f;
        optTrip.swingPercent = 0.0f;
        (void)AudioQuantizer::quantizeWarpMap(mapTrip, transients, optTrip, true);
        const double beatTrip = mapTrip.sourceToBeat(static_cast<double>(transients[1].samplePosition));
        const bool tripOk = mapTrip.isValid() && std::abs(beatTrip - (7.0 / 3.0)) < 1e-4;

        // 1c. Swing 60% on 1/8 grid -> odd 1/8 slot at 1.5 shifts later cleanly
        WarpMap mapSwing(totalSamples, kSr, 120.0);
        mapSwing.setBoundsLocked(true, false);
        std::vector<TransientCandidate> swingTr = {
            { static_cast<int64_t>(std::llround(1.52 * 24000.0)), 0.9f }
        };
        QuantizeOptions optSwing;
        optSwing.gridBeats = AudioQuantizer::kGridEighth;
        optSwing.strengthPercent = 100.0f;
        optSwing.swingPercent = 60.0f;
        (void)AudioQuantizer::quantizeWarpMap(mapSwing, swingTr, optSwing, true);
        const double beatSwing = mapSwing.sourceToBeat(static_cast<double>(swingTr[0].samplePosition));
        const double expectedSwing = WarpMap::snapBeatToGrid(1.52, AudioQuantizer::kGridEighth, 60.0f);
        const bool swingOk = mapSwing.isValid() && std::abs(beatSwing - expectedSwing) < 1e-4 && beatSwing > 1.55;

        // Undo restores original 2-marker map
        const bool undoOk = mapHalf.canUndo() && mapHalf.undo() && mapHalf.size() == 2;

        check(halfOk && tripOk && swingOk && undoOk,
              "AudioQuantizer: straight, triplet (1/8T), Strength (50%/100%), Swing, locked bounds & Undo");
    }

    // 2. AudioQuantizer: Multi-track phase-locked drum group produces identical WarpMaps
    {
        const int totalSamples = static_cast<int>(kSr * 2.0); // 4 beats @ 120 BPM
        auto makeKitTrack = [&](const std::vector<double>& hitBeats, double freqHz)
        {
            juce::AudioBuffer<float> buf(2, totalSamples);
            buf.clear();
            for (double b : hitBeats)
            {
                const int s0 = static_cast<int>(std::llround(b * 24000.0));
                const int len = std::min(totalSamples - s0, 2400);
                for (int i = 0; i < len; ++i)
                {
                    const float env = std::exp(-static_cast<float>(i) / 420.0f);
                    const float v = 0.8f * env * std::sin(static_cast<float>(kTwoPi * freqHz * i / kSr));
                    buf.setSample(0, s0 + i, v);
                    buf.setSample(1, s0 + i, v);
                }
            }
            return buf;
        };

        auto kick = makeKitTrack({ 0.0, 2.04 }, 70.0);
        auto snare = makeKitTrack({ 1.03, 2.97 }, 210.0);
        auto overhead = makeKitTrack({ 0.0, 1.03, 2.04, 2.97 }, 950.0);

        std::vector<const juce::AudioBuffer<float>*> ptrs = { &kick, &snare, &overhead };
        TransientAnalyzerConfig acfg;
        acfg.sensitivity = 60.0f;
        QuantizeOptions qopts;
        qopts.gridBeats = AudioQuantizer::kGridQuarter;
        qopts.strengthPercent = 100.0f;

        std::vector<WarpMap> groupMaps;
        (void)AudioQuantizer::analyzeAndQuantizeDrumGroup(ptrs, kSr, acfg, &qopts, groupMaps, 120.0, true);

        bool phaseLocked = (groupMaps.size() == 3 && groupMaps[0].isValid() && groupMaps[0].size() >= 3);
        if (phaseLocked)
        {
            const uint64_t h0 = groupMaps[0].computeContentHash();
            phaseLocked = (groupMaps[1].computeContentHash() == h0)
                       && (groupMaps[2].computeContentHash() == h0)
                       && (groupMaps[0].getMarkers() == groupMaps[1].getMarkers())
                       && (groupMaps[0].getMarkers() == groupMaps[2].getMarkers());
        }
        check(phaseLocked, "AudioQuantizer: multi-track drum group produces bit-identical phase-locked WarpMaps");
    }

    // 3. ClipWarpPlayer: TrackTempoMode (DontFollow vs Follow vs Timestretch) on 120 -> 150 BPM change
    {
        // Build a 2-beat (1.0s @ 120 BPM) clip with two crisp impulses at local t = 0.0s (beat 0) and t = 0.5s (beat 1)
        const int srcLen = static_cast<int>(kSr * 1.2);
        auto srcBuf = std::make_shared<juce::AudioBuffer<float>>(2, srcLen);
        srcBuf->clear();
        auto stampPulse = [&](int pos)
        {
            for (int i = 0; i < 64 && pos + i < srcLen; ++i)
            {
                const float v = 0.9f * std::exp(-static_cast<float>(i) / 14.0f);
                srcBuf->setSample(0, pos + i, v);
                srcBuf->setSample(1, pos + i, v);
            }
        };
        stampPulse(0);
        stampPulse(24000); // 0.500 s = beat 1.0 @ 120 BPM

        auto renderModeAndFindPeaks = [&](TrackTempoMode mode) -> std::pair<double, double>
        {
            ClipWarpPlayer player;
            player.prepare(kSr, 256, StretchQualityMode::RealTime);

            ClipWarpConfig cfg;
            cfg.sourceBuffer = srcBuf;
            cfg.sourceSampleRate = kSr;
            cfg.sourceBpm = 120.0;
            cfg.startBeat = 2.0;          // At 120 BPM -> 1.000 s; at 150 BPM -> 0.800 s
            cfg.startTimeSeconds = 1.0;   // Anchored at 1.000 s for DontFollow
            cfg.lengthBeats = 2.5;
            cfg.loopLengthBeats = 2.5;
            cfg.looping = false;
            cfg.tempoMode = mode;
            cfg.warpEnabled = true;
            cfg.params.mode = WarpMode::Beats;
            cfg.params.beatsLoopMode = BeatsLoopMode::Off;
            cfg.warpMap.initializeLinear(srcLen, kSr, 120.0, 0.0, true);
            cfg.transientSamples = { 0, 24000 };
            cfg.configHash = 1001 + static_cast<uint64_t>(mode);
            player.publishConfig(cfg);

            TempoMap tm150(150.0); // Project raised from 120 -> 150 BPM (0.400 s per beat)
            const int totalOut = static_cast<int>(kSr * 2.0); // 0.0s .. 2.0s
            std::vector<float> outL(static_cast<size_t>(totalOut), 0.0f);
            std::vector<float> outR(static_cast<size_t>(totalOut), 0.0f);

            for (int pos = 0; pos < totalOut; pos += 256)
            {
                const int chunk = std::min(256, totalOut - pos);
                const double bStart = tm150.secondsToBeat(static_cast<double>(pos) / kSr);
                player.renderBlock(outL.data() + pos, outR.data() + pos, chunk, bStart, tm150, false);
            }

            // Locate first peak in [0.70s .. 1.10s] and second peak in [1.12s .. 1.60s]
            auto findPeakSec = [&](double sA, double sB) -> double
            {
                const int iA = std::clamp(static_cast<int>(sA * kSr), 0, totalOut - 1);
                const int iB = std::clamp(static_cast<int>(sB * kSr), iA + 1, totalOut);
                int bestI = iA;
                float bestV = -1.0f;
                for (int i = iA; i < iB; ++i)
                {
                    const float a = std::abs(outL[static_cast<size_t>(i)]);
                    if (a > bestV) { bestV = a; bestI = i; }
                }
                return static_cast<double>(bestI) / kSr;
            };
            return { findPeakSec(0.70, 1.10), findPeakSec(1.12, 1.60) };
        };

        const auto [df1, df2] = renderModeAndFindPeaks(TrackTempoMode::DontFollow);
        const auto [fl1, fl2] = renderModeAndFindPeaks(TrackTempoMode::Follow);
        const auto [ts1, ts2] = renderModeAndFindPeaks(TrackTempoMode::Timestretch);

        const bool dontFollowOk = std::abs(df1 - 1.000) < 0.005 && std::abs((df2 - df1) - 0.500) < 0.005;
        const bool followOk     = std::abs(fl1 - 0.800) < 0.005 && std::abs((fl2 - fl1) - 0.500) < 0.005;
        const bool stretchOk    = std::abs(ts1 - 0.800) < 0.005 && std::abs((ts2 - ts1) - 0.400) < 0.005;

        check(dontFollowOk && followOk && stretchOk,
              "ClipWarpPlayer: TrackTempoMode DontFollow (1.0s/0.5s), Follow (0.8s/0.5s) & Timestretch (0.8s/0.4s)",
              "DF=(" + std::to_string(df1) + "," + std::to_string(df2 - df1)
                  + ") FL=(" + std::to_string(fl1) + "," + std::to_string(fl2 - fl1)
                  + ") TS=(" + std::to_string(ts1) + "," + std::to_string(ts2 - ts1) + ")");
    }

    // 4. ClipWarpPlayer: Tempo ramp automation (100->140 BPM), loop wrap, seek, scrub, live params & RT->HQ crossfade
    {
        auto srcBuf = std::make_shared<juce::AudioBuffer<float>>(makeSineBuffer(2, 96000, kSr, 440.0, 0.5f));
        ClipWarpPlayer player;
        player.prepare(kSr, 256, StretchQualityMode::RealTime);

        ClipWarpConfig cfg;
        cfg.sourceBuffer = srcBuf;
        cfg.sourceSampleRate = kSr;
        cfg.sourceBpm = 120.0;
        cfg.startBeat = 0.0;
        cfg.lengthBeats = 16.0;
        cfg.loopLengthBeats = 4.0;
        cfg.looping = true;
        cfg.tempoMode = TrackTempoMode::Timestretch;
        cfg.warpEnabled = true;
        cfg.params.mode = WarpMode::Complex;
        cfg.warpMap.initializeLinear(96000, kSr, 120.0, 0.0, true);
        cfg.configHash = 0xDEADBEEF1234ULL;
        player.publishConfig(cfg);

        TempoMap rampMap;
        rampMap.setPoints({ { 0.0, 100.0, true }, { 8.0, 140.0, false } });

        std::vector<float> outL(256, 0.0f), outR(256, 0.0f);
        bool allFinite = true;
        double energy = 0.0;
        int reportedLat = 0;

        // Stream across ramp + clip loop boundary + lock-free param tweak + HQ cache handoff
        for (int blk = 0; blk < 120; ++blk)
        {
            std::fill(outL.begin(), outL.end(), 0.0f);
            std::fill(outR.begin(), outR.end(), 0.0f);
            double beat = rampMap.secondsToBeat(static_cast<double>(blk * 256) / kSr);
            bool wrapped = false;
            if (blk == 50)
            {
                // Live lock-free pitch shift update while streaming
                WarpParameters wp = cfg.params;
                wp.pitchSemitones = 3.0;
                player.updateParametersLockFree(wp, 120.0);
            }
            if (blk == 70)
            {
                // Playhead jump seek backward
                beat = 0.5;
                wrapped = true;
            }
            if (blk == 85)
            {
                // Publish pre-rendered HQ cache buffer -> triggers equal-power RT->HQ crossfade
                auto hqBuf = std::make_shared<juce::AudioBuffer<float>>(makeSineBuffer(2, 96000, kSr, 440.0, 0.5f));
                player.publishHqCacheBuffer(hqBuf, kSr, cfg.configHash);
            }

            player.renderBlock(outL.data(), outR.data(), 256, beat, rampMap, wrapped);
            if (blk == 20)
                reportedLat = player.getReportedEngineLatencySamples();

            for (int i = 0; i < 256; ++i)
            {
                if (!std::isfinite(outL[static_cast<size_t>(i)]) || !std::isfinite(outR[static_cast<size_t>(i)]))
                    allFinite = false;
                energy += static_cast<double>(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)];
            }
        }

        // Scrub window test
        std::fill(outL.begin(), outL.end(), 0.0f);
        std::fill(outR.begin(), outR.end(), 0.0f);
        const bool scrubProduced = player.renderScrubBlock(outL.data(), outR.data(), 256, 1.5, 256, 2048);
        float scrubPeak = 0.0f;
        for (float v : outL) scrubPeak = std::max(scrubPeak, std::abs(v));

        check(allFinite && energy > 1.0 && reportedLat > 0 && player.isUsingHqCache()
                  && scrubProduced && scrubPeak > 0.05f,
              "ClipWarpPlayer: tempo ramp, loop wrap, playhead seek, lock-free params, RT->HQ crossfade & scrub");
    }

    // 5. AudioEngine RT integration: warped audio playback with tempo automation & scrub
    {
        AudioEngine engine;
        engine.prepareOffline(kSr, 256);
        engine.mutateProject([](Project& p) {
            p.bpm = 135.0;
            p.tempoMap = { { 0.0, 120.0, true }, { 4.0, 145.0, false } };
            // Solo Track 5 (Perc Audio Loop) so we measure purely the warped audio clip path
            for (size_t i = 0; i < p.tracks.size(); ++i)
            {
                p.tracks[i].muted = (p.tracks[i].type != TrackType::Audio);
                if (p.tracks[i].type == TrackType::Audio && !p.tracks[i].arrangementClips.empty())
                    p.tracks[i].arrangementClips[0].warpParams.mode = WarpMode::Complex;
            }
        }, false);

        engine.setPlayheadBeat(0.0);
        engine.play();
        juce::AudioBuffer<float> block(2, 256);
        float* ptrs[2] = { block.getWritePointer(0), block.getWritePointer(1) };
        bool finite = true;
        double totalEnergy = 0.0;
        int maxLat = 0;
        for (int b = 0; b < 40; ++b)
        {
            block.clear();
            engine.renderBlock(nullptr, 0, ptrs, 2, 256, true);
            maxLat = std::max(maxLat, engine.getReportedWarpLatencySamples());
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < 256; ++i)
                {
                    const float s = block.getSample(ch, i);
                    if (!std::isfinite(s)) finite = false;
                    totalEnergy += static_cast<double>(s) * s;
                }
        }
        const double beatAfter = engine.getPlayheadBeat();
        engine.stop();

        // Scrub audition while stopped
        engine.scrubToBeat(0.02);
        block.clear();
        engine.renderBlock(nullptr, 0, ptrs, 2, 256, false);
        float scrubPeak = 0.0f;
        for (int i = 0; i < 256; ++i)
            scrubPeak = std::max(scrubPeak, std::abs(block.getSample(0, i)));

        check(finite && totalEnergy > 1e-3 && beatAfter > 0.4 && maxLat > 0 && scrubPeak > 1e-4f,
              "AudioEngine: renders warped audio under tempo automation, reports latency & scrubs when stopped");
    }

    // 6. ProjectSerializer v3 round-trip + v2 backwards compatibility
    {
        Project orig = Project::createEmptyProject();
        orig.tempoMap = { { 0.0, 118.0, true }, { 8.0, 132.0, false } };
        auto& tr = orig.tracks[0];
        tr.tempoMode = TrackTempoMode::Follow;
        tr.warpGroupId = 2;

        Clip c;
        c.id = "aud_v3_test";
        c.name = "Vocals_ČĆŠŽĐ";
        c.type = ClipType::Audio;
        c.startBeat = 4.0;
        c.startTimeSeconds = 2.033;
        c.sourceBpm = 118.5;
        c.warpEnabled = true;
        c.warpParams.mode = WarpMode::ComplexPro;
        c.warpParams.resolvedAutoMode = WarpMode::Tones;
        c.warpParams.pitchSemitones = 3.0;
        c.warpParams.pitchCents = -15.0;
        c.warpParams.beatsPreserve = BeatsPreserve::Sixteenth;
        c.warpParams.beatsLoopMode = BeatsLoopMode::BackAndForth;
        c.warpParams.beatsEnvelope = 72.0f;
        c.warpParams.tonesGrainSizeMs = 42.0f;
        c.warpParams.textureGrainSizeMs = 115.0f;
        c.warpParams.textureFluctuation = 64.0f;
        c.warpParams.formantsPercent = 85.0f;
        c.warpParams.formantEnvelope = 152.0f;
        c.warpParams.transientSensitivity = 68.0f;
        c.warpMap.initializeLinear(96000, 48000.0, 118.5, 0.0, true);
        c.warpMap.addMarker(24000, 1.05, false);
        c.warpMap.addMarker(48000, 2.0, false);
        tr.arrangementClips.push_back(c);

        const auto jsonV3 = ProjectSerializer::toJson(orig);
        Project loaded;
        juce::String err;
        const bool okV3 = ProjectSerializer::fromJson(jsonV3, loaded, &err);
        const bool matchV3 = okV3
            && loaded.formatVersion == kProjectFormatVersion
            && loaded.tempoMap.size() == 2 && loaded.tempoMap[0].linearRampToNext
            && loaded.tracks[0].tempoMode == TrackTempoMode::Follow
            && loaded.tracks[0].warpGroupId == 2
            && !loaded.tracks[0].arrangementClips.empty()
            && loaded.tracks[0].arrangementClips[0].warpParams.mode == WarpMode::ComplexPro
            && std::abs(loaded.tracks[0].arrangementClips[0].warpParams.pitchSemitones - 3.0) < 1e-6
            && std::abs(loaded.tracks[0].arrangementClips[0].warpParams.formantsPercent - 85.0f) < 1e-4f
            && std::abs(loaded.tracks[0].arrangementClips[0].warpParams.formantEnvelope - 152.0f) < 1e-4f
            && loaded.tracks[0].arrangementClips[0].warpMap.areBoundsLocked()
            && loaded.tracks[0].arrangementClips[0].warpMap.getMarkers() == c.warpMap.getMarkers();

        // Legacy v2 backwards compatibility check
        const juce::String legacyV2Json =
            "{\"format\":\"sluga-project\",\"version\":2,\"title\":\"Legacy V2\",\"bpm\":124.0,"
            "\"tracks\":[{\"id\":\"t1\",\"name\":\"Old Audio\",\"type\":1,\"arrangementClips\":["
            "{\"id\":\"c1\",\"name\":\"Loop\",\"type\":1,\"startBeat\":0.0,\"lengthBeats\":4.0}]}]}";
        Project legacyLoaded;
        const bool okV2 = ProjectSerializer::fromJson(legacyV2Json, legacyLoaded, &err)
                       && legacyLoaded.formatVersion == 2
                       && legacyLoaded.tracks.size() == 1
                       && legacyLoaded.tracks[0].tempoMode == TrackTempoMode::Timestretch
                       && legacyLoaded.tracks[0].arrangementClips.size() == 1
                       && legacyLoaded.tracks[0].arrangementClips[0].warpEnabled;

        check(matchV3 && okV2,
              "ProjectSerializer: v3 warp state round-trip exact & v2 backwards compatibility preserved");
    }
}

void runPhase7CacheAndQualityTests()
{
    const juce::File tempRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("sluga_phase7_tests_" + juce::String::toHexString(juce::Random::getSystemRandom().nextInt64()));
    tempRoot.createDirectory();

    struct TempDirCleanup
    {
        juce::File dir;
        ~TempDirCleanup() { dir.deleteRecursively(); }
    } cleanup { tempRoot };

    // Helper: create a clean 2-beat stereo drum/tonal clip at 48 kHz
    auto makeClipBuffer = [](double sr, double sec, double freqHz, bool addTransients) {
        const int n = static_cast<int>(std::llround(sr * sec));
        auto buf = std::make_shared<juce::AudioBuffer<float>>(2, n);
        buf->clear();
        for (int i = 0; i < n; ++i)
        {
            const double t = static_cast<double>(i) / sr;
            float v = 0.25f * static_cast<float>(std::sin(kTwoPi * freqHz * t));
            if (addTransients)
            {
                const double beatPhase = std::fmod(t, 0.5); // 120 BPM quarter notes
                if (beatPhase < 0.015)
                    v += 0.65f * static_cast<float>(std::exp(-beatPhase * 220.0) * std::sin(kTwoPi * 1800.0 * beatPhase));
            }
            buf->setSample(0, i, v);
            buf->setSample(1, i, v * 0.92f);
        }
        return buf;
    };

    // 1. StretchCacheKey determinism & sensitivity across all key dimensions
    {
        constexpr double kSr = 48000.0;
        auto bufA = makeClipBuffer(kSr, 1.0, 220.0, true);
        auto bufB = std::make_shared<juce::AudioBuffer<float>>();
        bufB->makeCopyOf(*bufA);
        bufB->setSample(0, 1234, bufB->getSample(0, 1234) + 0.05f);

        TempoMap tm120;
        tm120.setConstantBpm(120.0);
        TempoMap tm135;
        tm135.setConstantBpm(135.0);

        ClipWarpConfig base;
        base.sourceBuffer = bufA;
        base.sourceSampleRate = kSr;
        base.warpMap.initializeLinear(bufA->getNumSamples(), kSr, 120.0, 0.0, true);
        base.params.mode = WarpMode::ComplexPro;
        base.params.resolvedAutoMode = WarpMode::ComplexPro;
        base.params.pitchSemitones = 0.0;
        base.params.formantsPercent = 100.0f;
        base.tempoMode = TrackTempoMode::Timestretch;
        base.warpEnabled = true;
        base.startBeat = 0.0;
        base.lengthBeats = 2.0;
        base.loopLengthBeats = 2.0;
        base.sourceBpm = 120.0;

        const auto kBase1 = StretchCacheKey::compute(base, tm120, kSr);
        const auto kBase2 = StretchCacheKey::compute(base, tm120, kSr);

        ClipWarpConfig diffSrc = base;
        diffSrc.sourceBuffer = bufB;

        ClipWarpConfig diffMap = base;
        diffMap.warpMap.addMarker(24000, 1.12, false);

        ClipWarpConfig diffMode = base;
        diffMode.params.mode = WarpMode::Tones;
        diffMode.params.resolvedAutoMode = WarpMode::Tones;

        ClipWarpConfig diffPitch = base;
        diffPitch.params.pitchSemitones = 3.0;

        ClipWarpConfig diffFormant = base;
        diffFormant.params.formantsPercent = 50.0f;

        const auto kDiffSrc = StretchCacheKey::compute(diffSrc, tm120, kSr);
        const auto kDiffMap = StretchCacheKey::compute(diffMap, tm120, kSr);
        const auto kDiffMode = StretchCacheKey::compute(diffMode, tm120, kSr);
        const auto kDiffPitch = StretchCacheKey::compute(diffPitch, tm120, kSr);
        const auto kDiffFormant = StretchCacheKey::compute(diffFormant, tm120, kSr);
        const auto kDiffTempo = StretchCacheKey::compute(base, tm135, kSr);
        const auto kDiffSr = StretchCacheKey::compute(base, tm120, 96000.0);

        const bool ok = kBase1.isValid() && kBase1 == kBase2
            && kBase1.toHexString().length() == 32
            && kBase1 != kDiffSrc
            && kBase1 != kDiffMap
            && kBase1 != kDiffMode
            && kBase1 != kDiffPitch
            && kBase1 != kDiffFormant
            && kBase1 != kDiffTempo
            && kBase1 != kDiffSr;
        check(ok, "StretchCacheKey: deterministic 128-bit hash sensitive to source, WarpMap, mode, params, tempo & SR");
    }

    // 2. StretchCache background HQ render, atomic disk persistence, reload & corruption recovery
    {
        constexpr double kSr = 48000.0;
        const juce::File cacheDir = tempRoot.getChildFile("cache_persist");
        auto srcBuf = makeClipBuffer(kSr, 1.0, 440.0, false);

        TempoMap tm;
        tm.setConstantBpm(144.0); // 120 -> 144 BPM stretch

        ClipWarpConfig cfg;
        cfg.sourceBuffer = srcBuf;
        cfg.sourceSampleRate = kSr;
        cfg.warpMap.initializeLinear(srcBuf->getNumSamples(), kSr, 120.0, 0.0, true);
        cfg.params.mode = WarpMode::Complex;
        cfg.params.resolvedAutoMode = WarpMode::Complex;
        cfg.params.pitchSemitones = 2.0;
        cfg.tempoMode = TrackTempoMode::Timestretch;
        cfg.warpEnabled = true;
        cfg.startBeat = 0.0;
        cfg.lengthBeats = 2.0;
        cfg.loopLengthBeats = 2.0;
        cfg.sourceBpm = 120.0;
        cfg.configHash = 0x12345678ULL;

        std::shared_ptr<const juce::AudioBuffer<float>> firstBuf;
        StretchCacheKey renderedKey;
        {
            StretchCache cache1(cacheDir, 64ULL * 1024ULL * 1024ULL, 2);
            StretchCacheRequest req;
            req.ownerTag = "slot0";
            req.clipConfig = cfg;
            req.tempoMap = tm;
            req.outputSampleRate = kSr;
            req.playerConfigHash = cfg.configHash;
            req.onReady = [&](std::shared_ptr<const juce::AudioBuffer<float>> b, double, uint64_t, StretchCacheKey k) {
                firstBuf = std::move(b);
                renderedKey = k;
            };
            cache1.requestRender(req);
            const bool done = cache1.waitForAllJobs(10000);
            const auto st1 = cache1.getStats();
            check(done && firstBuf != nullptr && firstBuf->getNumSamples() > 30000
                  && st1.completedRenders == 1 && st1.diskFileCount == 1,
                  "StretchCache: background HQ render completes & persists .scache file to disk");
        }

        // Second fresh StretchCache instance must hit disk cache with bit-exact float audio
        {
            StretchCache cache2(cacheDir, 64ULL * 1024ULL * 1024ULL, 2);
            std::shared_ptr<const juce::AudioBuffer<float>> diskBuf;
            StretchCacheRequest req;
            req.ownerTag = "slot0";
            req.clipConfig = cfg;
            req.tempoMap = tm;
            req.outputSampleRate = kSr;
            req.playerConfigHash = cfg.configHash;
            req.onReady = [&](std::shared_ptr<const juce::AudioBuffer<float>> b, double, uint64_t, StretchCacheKey) {
                diskBuf = std::move(b);
            };
            cache2.requestRender(req);
            const bool done = cache2.waitForAllJobs(5000);
            const auto st2 = cache2.getStats();

            bool bitExact = done && diskBuf != nullptr && firstBuf != nullptr
                && diskBuf->getNumChannels() == firstBuf->getNumChannels()
                && diskBuf->getNumSamples() == firstBuf->getNumSamples();
            if (bitExact)
            {
                for (int ch = 0; ch < firstBuf->getNumChannels(); ++ch)
                {
                    const float* a = firstBuf->getReadPointer(ch);
                    const float* b = diskBuf->getReadPointer(ch);
                    for (int i = 0; i < firstBuf->getNumSamples(); ++i)
                    {
                        if (a[i] != b[i])
                        {
                            bitExact = false;
                            break;
                        }
                    }
                }
            }

            // Corrupt 1 byte of the disk file and verify lookupDisk rejects & deletes it
            const juce::File diskFile = cacheDir.getChildFile(renderedKey.toHexString() + ".scache");
            juce::MemoryBlock raw;
            diskFile.loadFileAsData(raw);
            if (raw.getSize() > 100)
            {
                auto* bytes = static_cast<uint8_t*>(raw.getData());
                bytes[raw.getSize() / 2] ^= 0x5Au;
                diskFile.replaceWithData(raw.getData(), raw.getSize());
            }
            double outSr = 0.0;
            const auto corruptLookup = cache2.lookupDisk(renderedKey, outSr);

            check(bitExact && st2.diskHits == 1 && st2.completedRenders == 0
                  && corruptLookup == nullptr && !diskFile.existsAsFile(),
                  "StretchCache: warm disk cache reload is bit-exact & corrupted files are rejected by checksum");
        }
    }

    // 3. StretchCache configurable max disk size & LRU eviction
    {
        constexpr double kSr = 48000.0;
        const juce::File cacheDir = tempRoot.getChildFile("cache_lru");
        // Each 0.25s stereo 48kHz 32-bit float file is ~96 KB; cap at 220 KB -> holds max 2 entries
        StretchCache cache(cacheDir, 220ULL * 1024ULL, 1);

        TempoMap tm;
        tm.setConstantBpm(120.0);

        std::vector<StretchCacheKey> keys;
        for (int idx = 0; idx < 4; ++idx)
        {
            auto buf = makeClipBuffer(kSr, 0.25, 220.0 + idx * 55.0, false);
            ClipWarpConfig cfg;
            cfg.sourceBuffer = buf;
            cfg.sourceSampleRate = kSr;
            cfg.warpMap.initializeLinear(buf->getNumSamples(), kSr, 120.0, 0.0, true);
            cfg.params.mode = WarpMode::RePitch;
            cfg.params.resolvedAutoMode = WarpMode::RePitch;
            cfg.tempoMode = TrackTempoMode::Timestretch;
            cfg.warpEnabled = true;
            cfg.startBeat = 0.0;
            cfg.lengthBeats = 0.5;
            cfg.loopLengthBeats = 0.5;
            cfg.sourceBpm = 120.0;

            StretchCacheRequest req;
            req.ownerTag = "lru_" + juce::String(idx);
            req.clipConfig = cfg;
            req.tempoMap = tm;
            req.outputSampleRate = kSr;
            const auto k = cache.requestRender(req);
            cache.waitForAllJobs(5000);
            keys.push_back(k);
            juce::Thread::sleep(25); // Distinct file timestamps for deterministic LRU order
        }

        const auto st = cache.getStats();
        const bool oldestEvicted = !cacheDir.getChildFile(keys[0].toHexString() + ".scache").existsAsFile();
        const bool newestKept = cacheDir.getChildFile(keys[3].toHexString() + ".scache").existsAsFile();
        check(st.diskBytesUsed <= st.maxDiskBytes && st.diskFileCount <= 2 && oldestEvicted && newestKept,
              "StretchCache: enforces maxDiskSizeBytes via LRU eviction",
              "diskUsed=" + std::to_string(st.diskBytesUsed) + ", max=" + std::to_string(st.maxDiskBytes));
    }

    // 4. AudioEngine end-to-end background HQ StretchCache crossfade + live edit invalidation
    {
        constexpr double kSr = 48000.0;
        AudioEngine engine(true);
        engine.setStretchCacheDirectory(tempRoot.getChildFile("engine_cache"));
        engine.prepareOffline(kSr, 256, StretchQualityMode::RealTime);

        Project proj = Project::createEmptyProject();
        proj.title = "Cache Crossfade Test";
        proj.sampleRate = kSr;
        proj.bitDepth = 24;
        proj.bpm = 140.0;
        proj.tempoMap = { { 0.0, 140.0, false } };
        proj.tracks.clear();

        Track tr;
        tr.id = "tr_hq";
        tr.name = "Warped Lead";
        tr.type = TrackType::Audio;
        tr.tempoMode = TrackTempoMode::Timestretch;

        Clip clip;
        clip.id = "clip_hq";
        clip.name = "Lead 120";
        clip.type = ClipType::Audio;
        clip.startBeat = 0.0;
        clip.lengthBeats = 4.0;
        clip.loopLengthBeats = 4.0;
        clip.warpEnabled = true;
        clip.sourceBpm = 120.0;
        clip.audio.buffer = makeClipBuffer(kSr, 2.0, 330.0, false);
        clip.audio.sampleRate = kSr;
        clip.warpParams.mode = WarpMode::ComplexPro;
        clip.warpParams.resolvedAutoMode = WarpMode::ComplexPro;
        clip.warpParams.pitchSemitones = 2.0;
        clip.warpMap.initializeLinear(clip.audio.buffer->getNumSamples(), kSr, 120.0, 0.0, true);
        tr.arrangementClips.push_back(clip);
        proj.tracks.push_back(tr);

        engine.setProject(proj, false, true);
        engine.setPlayheadBeat(0.0);
        engine.play();

        juce::AudioBuffer<float> blk(2, 256);
        float* ptrs[2] = { blk.getWritePointer(0), blk.getWritePointer(1) };

        // Render initial blocks (may start RT), then wait for background HQ cache and render crossfade blocks
        bool finiteAll = true;
        for (int b = 0; b < 8; ++b)
        {
            blk.clear();
            engine.renderBlock(nullptr, 0, ptrs, 2, 256, true);
        }
        const bool jobsDone = engine.getStretchCache().waitForAllJobs(10000);
        double maxStepDuringSwitch = 0.0;
        float prevL = 0.0f;
        for (int b = 0; b < 16; ++b)
        {
            blk.clear();
            engine.renderBlock(nullptr, 0, ptrs, 2, 256, true);
            for (int s = 0; s < 256; ++s)
            {
                const float l = blk.getSample(0, s);
                if (!std::isfinite(l) || !std::isfinite(blk.getSample(1, s)))
                    finiteAll = false;
                if (b > 0 || s > 0)
                    maxStepDuringSwitch = std::max(maxStepDuringSwitch, static_cast<double>(std::abs(l - prevL)));
                prevL = l;
            }
        }
        const bool usingHqAfterWarmup = engine.isClipUsingHqCache(0, false, 0);

        // Live slider edit must invalidate stale HQ cache cleanly, then re-render new HQ cache
        WarpParameters edited = clip.warpParams;
        edited.pitchSemitones = -3.0;
        engine.updateClipWarpParametersRealtime(0, false, 0, edited, 120.0);
        blk.clear();
        engine.renderBlock(nullptr, 0, ptrs, 2, 256, true);
        const bool droppedToRtOnEdit = !engine.isClipUsingHqCache(0, false, 0);

        const bool refreshDone = engine.getStretchCache().waitForAllJobs(10000);
        for (int b = 0; b < 6; ++b)
        {
            blk.clear();
            engine.renderBlock(nullptr, 0, ptrs, 2, 256, true);
        }
        const bool restoredHqAfterEdit = engine.isClipUsingHqCache(0, false, 0);

        check(jobsDone && refreshDone && finiteAll && usingHqAfterWarmup && droppedToRtOnEdit
              && restoredHqAfterEdit && maxStepDuringSwitch < 0.85,
              "AudioEngine + StretchCache: seamless RT->HQ crossfade, instant HQ->RT edit invalidation & background refresh");
    }

    // 5. ExportService always uses HighQualityOffline across Mixdown, Range & Stems + exact TempoMap duration
    {
        constexpr double kSr = 48000.0;
        AudioEngine engine(false);
        engine.prepareOffline(kSr, 512, StretchQualityMode::RealTime);

        Project proj = Project::createEmptyProject();
        proj.title = "HQ Export Test";
        proj.sampleRate = kSr;
        proj.bitDepth = 24;
        proj.bpm = 120.0;
        // Ramped tempo map from 120 BPM (beat 0) to 180 BPM (beat 4):
        // Exact analytical duration = 4 * 60 / (180 - 120) * ln(180/120) = 4 * ln(1.5) = 1.62186043 s
        proj.tempoMap = {
            { 0.0, 120.0, true },
            { 4.0, 180.0, false }
        };
        proj.loopStartBeat = 0.0;
        proj.loopEndBeat = 4.0;
        proj.tracks.clear();

        Track tr;
        tr.id = "tr_exp";
        tr.name = "Warped Stem";
        tr.type = TrackType::Audio;
        tr.tempoMode = TrackTempoMode::Timestretch;

        Clip clip;
        clip.id = "clip_exp";
        clip.name = "Loop";
        clip.type = ClipType::Audio;
        clip.startBeat = 0.0;
        clip.lengthBeats = 4.0;
        clip.loopLengthBeats = 4.0;
        clip.warpEnabled = true;
        clip.sourceBpm = 120.0;
        clip.audio.buffer = makeClipBuffer(kSr, 2.0, 261.63, true);
        clip.audio.sampleRate = kSr;
        clip.warpParams.mode = WarpMode::ComplexPro;
        clip.warpParams.resolvedAutoMode = WarpMode::ComplexPro;
        clip.warpParams.pitchSemitones = 3.0;
        clip.warpMap.initializeLinear(clip.audio.buffer->getNumSamples(), kSr, 120.0, 0.0, true);
        tr.arrangementClips.push_back(clip);
        proj.tracks.push_back(tr);

        engine.setProject(proj, false, true);

        PreferencesManager prefs(tempRoot.getChildFile("prefs.json"));
        ExportService exporter(engine, prefs);

        const juce::File mixWav = tempRoot.getChildFile("hq_mix.wav");
        ExportAudioOptions opts;
        opts.format = ExportAudioFormat::Wav;
        opts.scope = ExportScope::LoopOrRange;
        opts.destinationFileOrFolder = mixWav;
        opts.sampleRate = kSr;
        opts.bitDepth = 24;
        opts.tailSeconds = 0.0;
        opts.realTimeRender = false;

        std::atomic<bool> cancel { false };
        const auto resMix = exporter.runExportSync(opts, cancel);

        const juce::File stemsDir = tempRoot.getChildFile("stems_out");
        ExportAudioOptions stemOpts = opts;
        stemOpts.scope = ExportScope::StemsIndividualTracks;
        stemOpts.destinationFileOrFolder = stemsDir;
        const auto resStems = exporter.runExportSync(stemOpts, cancel);

        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(mixWav));
        const double expectedSec = 4.0 * std::log(1.5); // ~1.62186 s
        const int64_t expectedSamples = static_cast<int64_t>(std::llround(expectedSec * kSr));
        bool hasAudio = false;
        int64_t actualSamples = 0;
        if (reader)
        {
            actualSamples = reader->lengthInSamples;
            juce::AudioBuffer<float> readBuf(static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
            reader->read(&readBuf, 0, static_cast<int>(reader->lengthInSamples), 0, true, true);
            hasAudio = readBuf.getRMSLevel(0, 0, readBuf.getNumSamples()) > 0.02f;
        }

        check(resMix.ok && resMix.usedWarpQuality == StretchQualityMode::HighQualityOffline
              && resStems.ok && resStems.filesWritten == 1
              && resStems.usedWarpQuality == StretchQualityMode::HighQualityOffline
              && hasAudio && std::abs(actualSamples - expectedSamples) <= 2,
              "ExportService: forces HighQualityOffline across Mixdown/Range/Stems & matches TempoMap ramp duration",
              "actual=" + std::to_string(actualSamples) + ", expected=" + std::to_string(expectedSamples));
    }

    // 6. 10-Minute Zero-Drift Verification (600 s @ 48 kHz = 28,800,000 samples)
    {
        constexpr double kSr = 48000.0;
        constexpr double kTargetMinutes = 10.0;
        constexpr double kTotalSeconds = kTargetMinutes * 60.0; // 600.0 s
        constexpr int64_t kTotalSamples = static_cast<int64_t>(kTotalSeconds * kSr); // 28,800,000

        // 6A: Sample-anchored AudioEngine transport across 225,000 blocks of 128 samples (non-power-of-2 BPM = 137.0)
        AudioEngine driftEngine(false);
        Project empty = Project::createEmptyProject();
        empty.title = "Drift Check";
        empty.sampleRate = kSr;
        empty.bitDepth = 24;
        empty.bpm = 137.0;
        empty.tempoMap = { { 0.0, 137.0, false } };
        empty.loopEnabled = false;
        empty.metronomeEnabled = false;
        empty.tracks.clear();
        driftEngine.setProject(empty, false, true);
        driftEngine.prepareOffline(kSr, 128, StretchQualityMode::RealTime);
        driftEngine.setPlayheadBeat(0.0);
        driftEngine.play();

        std::array<float, 128> dummyL {}, dummyR {};
        float* dPtrs[2] = { dummyL.data(), dummyR.data() };
        constexpr int kTransportBlocks = static_cast<int>(kTotalSamples / 128);
        for (int b = 0; b < kTransportBlocks; ++b)
            driftEngine.renderBlock(nullptr, 0, dPtrs, 2, 128, true);

        const double expectedBeats = (kTotalSeconds / 60.0) * 137.0; // 1370.0 beats exact
        const double transportBeatErr = std::abs(driftEngine.getPlayheadBeat() - expectedBeats);

        // 6B: Continuous 10-minute warped ClipWarpPlayer playback (120 BPM transient loop -> 137 BPM)
        // Measure transient onset alignment at minute 10 vs exact beat grid (must stay <= 1.0 ms!)
        auto clickLoop = std::make_shared<juce::AudioBuffer<float>>(2, static_cast<int>(kSr * 0.5)); // 1 beat @ 120 BPM
        clickLoop->clear();
        for (int i = 0; i < 64; ++i)
        {
            const float env = std::exp(-static_cast<float>(i) / 14.0f);
            const float v = 0.9f * env * std::sin(static_cast<float>(kTwoPi * 2400.0 * i / kSr));
            clickLoop->setSample(0, i, v);
            clickLoop->setSample(1, i, v);
        }

        TempoMap tm137;
        tm137.setConstantBpm(137.0);

        ClipWarpConfig cfg;
        cfg.sourceBuffer = clickLoop;
        cfg.sourceSampleRate = kSr;
        cfg.warpMap.initializeLinear(clickLoop->getNumSamples(), kSr, 120.0, 0.0, true);
        cfg.params.mode = WarpMode::Beats;
        cfg.params.resolvedAutoMode = WarpMode::Beats;
        cfg.params.beatsPreserve = BeatsPreserve::Transients;
        cfg.params.beatsLoopMode = BeatsLoopMode::Off;
        cfg.tempoMode = TrackTempoMode::Timestretch;
        cfg.warpEnabled = true;
        cfg.startBeat = 0.0;
        cfg.lengthBeats = 1500.0;
        cfg.loopLengthBeats = 1.0;
        cfg.looping = true;
        cfg.sourceBpm = 120.0;
        cfg.transientSamples = { 0 };

        ClipWarpPlayer player;
        player.prepare(kSr, 512, StretchQualityMode::RealTime);
        player.publishConfig(cfg);

        constexpr int kBlock = 512;
        constexpr int kBlocks10Min = static_cast<int>(kTotalSamples / kBlock);
        // Capture last 1.0 second (48,000 samples around minute 10) to measure transient peak position
        constexpr int kTailCaptureBlocks = 96; // 49,152 samples (~1.024 s)
        const int captureStartBlock = kBlocks10Min - kTailCaptureBlocks;
        const int64_t captureStartSample = static_cast<int64_t>(captureStartBlock) * kBlock;
        std::vector<float> tailL(static_cast<size_t>(kTailCaptureBlocks * kBlock), 0.0f);
        std::array<float, kBlock> blkL {}, blkR {};

        for (int b = 0; b < kBlocks10Min; ++b)
        {
            blkL.fill(0.0f);
            blkR.fill(0.0f);
            const double sec = static_cast<double>(static_cast<int64_t>(b) * kBlock) / kSr;
            const double beat = tm137.secondsToBeat(sec);
            player.renderBlock(blkL.data(), blkR.data(), kBlock, beat, tm137, false);
            if (b >= captureStartBlock)
            {
                const size_t dstOff = static_cast<size_t>((b - captureStartBlock) * kBlock);
                std::copy(blkL.begin(), blkL.end(), tailL.begin() + static_cast<ptrdiff_t>(dstOff));
            }
        }

        // Check onset of beat 1369 (at ~599.562 s, right near the 10-minute mark!)
        const double targetBeatSec = tm137.beatToSeconds(1369.0);
        const int64_t expectedGlobalSample = static_cast<int64_t>(std::llround(targetBeatSec * kSr));
        const int localExpected = static_cast<int>(expectedGlobalSample - captureStartSample);

        // Search +/- 20 ms around expected beat 1369 for peak transient onset
        const int win = static_cast<int>(kSr * 0.020);
        int bestIdx = localExpected;
        float bestAbs = 0.0f;
        for (int idx = std::max(0, localExpected - win); idx < std::min(static_cast<int>(tailL.size()), localExpected + win); ++idx)
        {
            const float a = std::abs(tailL[static_cast<size_t>(idx)]);
            if (a > bestAbs)
            {
                bestAbs = a;
                bestIdx = idx;
            }
        }
        // Walk back from peak to first sample >= 20% peak (true attack onset)
        int onsetIdx = bestIdx;
        while (onsetIdx > std::max(0, bestIdx - 48) && std::abs(tailL[static_cast<size_t>(onsetIdx - 1)]) > bestAbs * 0.2f)
            --onsetIdx;

        const double driftMsAt10Min = std::abs(static_cast<double>(onsetIdx - localExpected)) * 1000.0 / kSr;
        check(transportBeatErr < 1e-6 && bestAbs > 0.2f && driftMsAt10Min <= 1.0,
              "10-Minute Continuous Playback (600s @ 48kHz / 137 BPM): zero cumulative transport & warp drift (<= 1.0 ms)",
              "transportBeatErr=" + std::to_string(transportBeatErr)
                  + ", onsetDriftMs=" + std::to_string(driftMsAt10Min)
                  + ", bestAbs=" + std::to_string(bestAbs)
                  + ", localExpected=" + std::to_string(localExpected));
    }

    // 7. WAV Evaluation Sample Generator sanity check (quick mode: 5 stems x orig + 0.5x/2x + -12/+12 st)
    {
        const juce::File sampleDir = tempRoot.getChildFile("quick_eval_samples");
        const bool genOk = generateWarpEvalSamples(sampleDir, true, false);
        const bool hasManifest = sampleDir.getChildFile("manifest.json").existsAsFile();
        const bool hasDrums2x = sampleDir.getChildFile("drums/stretch_2.00x.wav").existsAsFile();
        const bool hasVocalPitch = sampleDir.getChildFile("vocal/pitch_+12st.wav").existsAsFile();
        const bool hasMixHalf = sampleDir.getChildFile("full_mix/stretch_0.50x.wav").existsAsFile();

        check(genOk && hasManifest && hasDrums2x && hasVocalPitch && hasMixHalf,
              "WarpEvalSamples: generates valid 24-bit stereo WAV evaluation stems & manifest.json");
    }
}

void runCrashRegressionAndManualBendTests()
{
    constexpr double kSr = 48000.0;

    // 1. All 7 Warp Modes Crash-Resistance: oversized buffers (up to 8192), tiny clips, loop splits, post-flush reuse
    {
        auto drumLoop = std::make_shared<juce::AudioBuffer<float>>(2, static_cast<int>(kSr * 2.0));
        drumLoop->clear();
        for (int i = 0; i < 4; ++i)
            addKickHit(*drumLoop, i * 24000, kSr, 0.85f);

        TempoMap tm;
        tm.setConstantBpm(140.0);

        bool allFinite = true;
        const std::array<WarpMode, 7> allModes {
            WarpMode::Auto, WarpMode::Beats, WarpMode::Tones,
            WarpMode::Texture, WarpMode::RePitch, WarpMode::Complex, WarpMode::ComplexPro
        };
        const std::array<int, 5> blockSizes { 64, 128, 480, 2048, 8192 };

        for (WarpMode m : allModes)
        {
            ClipWarpPlayer player;
            player.prepare(kSr, 512, StretchQualityMode::RealTime);

            ClipWarpConfig cfg;
            cfg.sourceBuffer = drumLoop;
            cfg.sourceSampleRate = kSr;
            cfg.warpMap.initializeLinear(drumLoop->getNumSamples(), kSr, 120.0, 0.0, true);
            cfg.params.mode = m;
            cfg.params.resolvedAutoMode = WarpMode::Beats;
            cfg.params.pitchSemitones = 3.0f;
            cfg.tempoMode = TrackTempoMode::Timestretch;
            cfg.warpEnabled = true;
            cfg.startBeat = 0.0;
            cfg.lengthBeats = 16.0;
            cfg.loopLengthBeats = 4.0;
            cfg.looping = true;
            cfg.sourceBpm = 120.0;
            cfg.transientSamples = { 0, 24000, 48000, 72000 };
            player.publishConfig(cfg);

            // Render across loop boundary with odd & oversized hardware buffers (tests chunking & recursion cap)
            double beat = 3.92;
            for (int bs : blockSizes)
            {
                std::vector<float> outL(static_cast<size_t>(bs), 0.0f);
                std::vector<float> outR(static_cast<size_t>(bs), 0.0f);
                player.renderBlock(outL.data(), outR.data(), bs, beat, tm, false);
                for (int i = 0; i < bs; ++i)
                {
                    if (!std::isfinite(outL[static_cast<size_t>(i)]) || !std::isfinite(outR[static_cast<size_t>(i)]))
                        allFinite = false;
                }
                beat += (static_cast<double>(bs) / kSr) * (140.0 / 60.0);
            }
        }

        // Post-flush reuse in SpectralEngine must not throw or terminate
        SpectralEngine reuseEng(true);
        reuseEng.prepare(kSr, 512, 2, StretchQualityMode::RealTime);
        reuseEng.setTimeRatio(1.35);
        reuseEng.setPitchSemitones(-4.0);
        std::vector<float> inL(512, 0.25f), inR(512, 0.25f);
        std::vector<float> outL(1024, 0.0f), outR(1024, 0.0f);
        const float* inPtrs[2] = { inL.data(), inR.data() };
        float* outPtrs[2] = { outL.data(), outR.data() };
        reuseEng.process(inPtrs, 512, outPtrs, 1024);
        reuseEng.flush(outPtrs, 1024);
        // Feed again after flush -> must auto-reset safely!
        const int afterFlush = reuseEng.process(inPtrs, 512, outPtrs, 1024);
        for (int i = 0; i < afterFlush; ++i)
            if (!std::isfinite(outL[static_cast<size_t>(i)]) || !std::isfinite(outR[static_cast<size_t>(i)]))
                allFinite = false;

        // 1-sample tiny clip & NaN ratio resilience
        auto tinyClip = std::make_shared<juce::AudioBuffer<float>>(1, 1);
        tinyClip->setSample(0, 0, 0.5f);
        ClipWarpPlayer tinyPlayer;
        tinyPlayer.prepare(kSr, 256, StretchQualityMode::RealTime);
        ClipWarpConfig tinyCfg;
        tinyCfg.sourceBuffer = tinyClip;
        tinyCfg.sourceSampleRate = kSr;
        tinyCfg.warpMap.initializeLinear(1, kSr, 120.0, 0.0, true);
        tinyCfg.params.mode = WarpMode::ComplexPro;
        tinyCfg.warpEnabled = true;
        tinyCfg.lengthBeats = 4.0;
        tinyCfg.loopLengthBeats = 0.0001; // extreme tiny loop length
        tinyCfg.looping = true;
        tinyPlayer.publishConfig(tinyCfg);
        std::array<float, 256> tL {}, tR {};
        tinyPlayer.renderBlock(tL.data(), tR.data(), 256, 0.0, tm, false);
        for (int i = 0; i < 256; ++i)
            if (!std::isfinite(tL[static_cast<size_t>(i)]) || !std::isfinite(tR[static_cast<size_t>(i)]))
                allFinite = false;

        check(allFinite,
              "Crash-Regression: all 7 Warp Modes handle oversized buffers (up to 8192), tiny loops & post-flush reuse cleanly");
    }

    // 2. Manual Transient Creation (attack refinement), Preservation across Re-Analysis & JSON Persistence
    {
        juce::AudioBuffer<float> buf(2, static_cast<int>(kSr * 2.0));
        buf.clear();
        const int64_t exactKick = 36000; // 0.75 s
        addKickHit(buf, static_cast<int>(exactKick), kSr, 0.9f);

        // User double-clicks 6 ms late (288 samples off) -> must snap onto attack onset within <= 2 ms!
        const int64_t refined = TransientAnalyzer::refineManualTransientSample(buf, kSr, exactKick + 288, 10.0);
        const double errMs = std::abs(static_cast<double>(refined - exactKick)) * 1000.0 / kSr;

        // Verify manual transient survives Clip::initializeWarpFromAudio & Sensitivity re-analysis
        Clip c;
        c.type = ClipType::Audio;
        c.name = "ManualTransTest";
        c.audio.buffer = std::make_shared<juce::AudioBuffer<float>>(buf);
        c.audio.sampleRate = kSr;
        c.initializeWarpFromAudio(120.0);

        TransientCandidate manual;
        manual.samplePosition = 60000;
        manual.strength = 1.0f;
        manual.userCreated = true;
        c.analysisSummary.transients.push_back(manual);
        c.initializeWarpFromAudio(120.0); // re-runs TransientAnalyzer

        bool survivedReanalysis = false;
        for (const auto& t : c.analysisSummary.transients)
            if (t.userCreated && std::abs(t.samplePosition - 60000) < 32)
                survivedReanalysis = true;

        // JSON ProjectSerializer round-trip must preserve userCreated manual transients!
        Project proj;
        proj.title = "ManualTransPersist";
        Track tr;
        tr.name = "Audio 1";
        tr.type = TrackType::Audio;
        tr.arrangementClips.push_back(c);
        proj.tracks.push_back(tr);

        const juce::String json = ProjectSerializer::toJson(proj);
        Project loaded;
        juce::String err;
        const bool okLoad = ProjectSerializer::fromJson(json, loaded, &err);
        bool survivedJson = false;
        if (okLoad && !loaded.tracks.empty() && !loaded.tracks[0].arrangementClips.empty())
        {
            for (const auto& t : loaded.tracks[0].arrangementClips[0].analysisSummary.transients)
                if (t.userCreated && std::abs(t.samplePosition - 60000) < 32)
                    survivedJson = true;
        }

        check(errMs <= 2.5 && survivedReanalysis && okLoad && survivedJson,
              "Manual Transients: double-click snaps to attack onset, survives re-analysis & persists in .sluga JSON",
              "refineErrMs=" + std::to_string(errMs));
    }

    // 3. WarpEditor Interactive Manual Transient, Direct Bend Stretch (Auto-Pin Neighbors), Fast-Drag Stress & Undo/Redo
    {
        AudioEngine engine(true); // enable StretchCache to stress background render + live audio together!
        engine.prepareOffline(kSr, 256, StretchQualityMode::RealTime);

        auto stereoLoop = std::make_shared<juce::AudioBuffer<float>>(2, static_cast<int>(kSr * 2.0)); // 4 beats @ 120 BPM
        stereoLoop->clear();
        for (int b = 0; b < 4; ++b)
            addKickHit(*stereoLoop, b * 24000, kSr, 0.85f);

        engine.mutateProject([&](Project& p) {
            p.bpm = 120.0;
            p.tracks.clear();
            Track tr;
            tr.name = "Drums Audio";
            tr.type = TrackType::Audio;
            tr.tempoMode = TrackTempoMode::Timestretch;

            Clip clip;
            clip.type = ClipType::Audio;
            clip.name = "KickLoop";
            clip.startBeat = 0.0;
            clip.lengthBeats = 4.0;
            clip.loopLengthBeats = 4.0;
            clip.looping = true;
            clip.audio.buffer = stereoLoop;
            clip.audio.sampleRate = kSr;
            clip.initializeWarpFromAudio(120.0);
            tr.arrangementClips.push_back(clip);
            p.tracks.push_back(tr);
        }, false);

        WarpEditor editor(engine);
        editor.setSize(1100, 320);
        editor.setTargetClip({ 0, false, 0 });
        editor.syncFromEngine(engine.getProjectCopy(), engine.getTelemetry());

        // 3a. Create a manual transient at beat 1.5 (sample 36000) where there is no kick
        const bool createdManual = editor.createManualTransientAtSample(36000, false, true);
        const auto afterCreate = engine.getProjectCopy();
        const auto& c1 = afterCreate.tracks[0].arrangementClips[0];
        size_t manualIdx = 0;
        bool foundManual = false;
        for (size_t i = 0; i < c1.analysisSummary.transients.size(); ++i)
        {
            if (c1.analysisSummary.transients[i].userCreated
                && std::abs(c1.analysisSummary.transients[i].samplePosition - 36000) < 32)
            {
                foundManual = true;
                manualIdx = i;
                break;
            }
        }

        // 3b. Direct Transient Bend Stretch with Auto-Pin Neighbors!
        auto markerOpt = editor.prepareTransientForBendStretch(manualIdx, true);
        bool bendPinnedOuterOk = false;
        bool dragStressFinite = true;
        if (markerOpt.has_value())
        {
            const size_t mIdx = *markerOpt;
            // Rapid 120-step drag gesture + live audio rendering + mode cycling (tests zero-crash / zero-UAF!)
            juce::AudioBuffer<float> mixBuf(2, 256);
            float* mixPtrs[2] = { mixBuf.getWritePointer(0), mixBuf.getWritePointer(1) };
            engine.play();
            const std::array<WarpMode, 6> cycleModes {
                WarpMode::Beats, WarpMode::Tones, WarpMode::Texture,
                WarpMode::RePitch, WarpMode::Complex, WarpMode::ComplexPro
            };
            for (int step = 0; step < 120; ++step)
            {
                const double targetBeat = 1.5 + 0.25 * (static_cast<double>(step + 1) / 120.0); // 1.5 -> 1.75
                const WarpMode modeForStep = cycleModes[static_cast<size_t>(step / 20) % cycleModes.size()];
                engine.mutateClipWarpFast(0, false, 0, [&](Clip& c) {
                    c.warpMap.moveMarkerBeat(mIdx, targetBeat, 0.0, false);
                    c.warpParams.mode = modeForStep;
                }, step == 119, false);

                engine.renderBlock(nullptr, 0, mixPtrs, 2, 256, false);
                if (!bufferAllFinite(mixBuf))
                    dragStressFinite = false;
            }
            engine.stop();

            const auto afterBend = engine.getProjectCopy();
            const auto& cb = afterBend.tracks[0].arrangementClips[0];
            // Left segment [24000..36000] stretched (1.0 -> 1.75 => ratio ~1.5x); right [36000..48000] compressed (~0.5x);
            // Outer segments [0..24000] and [48000..96000] stayed pinned at ~1.0x!
            const double outerLeftRatio = cb.warpMap.localTimeRatioAtSource(12000.0, 120.0);
            const double innerLeftRatio = cb.warpMap.localTimeRatioAtSource(30000.0, 120.0);
            const double innerRightRatio = cb.warpMap.localTimeRatioAtSource(42000.0, 120.0);
            const double outerRightRatio = cb.warpMap.localTimeRatioAtSource(60000.0, 120.0);
            bendPinnedOuterOk = (std::abs(outerLeftRatio - 1.0) < 0.03)
                             && (innerLeftRatio > 1.35)
                             && (innerRightRatio < 0.65)
                             && (std::abs(outerRightRatio - 1.0) < 0.03);
        }

        // 3c. Undo/Redo must preserve audio clip buffer (no silent/null buffer crash after Ctrl+Z!)
        const bool didUndo = engine.undo();
        const auto afterUndo = engine.getProjectCopy();
        const bool audioSurvivedUndo = didUndo
            && !afterUndo.tracks.empty()
            && !afterUndo.tracks[0].arrangementClips.empty()
            && afterUndo.tracks[0].arrangementClips[0].audio.isValid();
        const bool didRedo = engine.redo();
        const auto afterRedo = engine.getProjectCopy();
        const bool audioSurvivedRedo = didRedo
            && !afterRedo.tracks.empty()
            && !afterRedo.tracks[0].arrangementClips.empty()
            && afterRedo.tracks[0].arrangementClips[0].audio.isValid();

        // 3d. Remove manual transient cleanly
        editor.syncFromEngine(afterRedo, engine.getTelemetry());
        const bool removedManual = editor.removeManualTransientAtIndex(manualIdx);

        check(createdManual && foundManual && markerOpt.has_value()
                  && bendPinnedOuterOk && dragStressFinite
                  && audioSurvivedUndo && audioSurvivedRedo && removedManual,
              "WarpEditor Bend & Stress: manual transient, Auto-Pin Bend, 120-step live drag + mode cycling & Audio Undo/Redo",
              "created=" + std::to_string(createdManual)
                  + " found=" + std::to_string(foundManual)
                  + " marker=" + std::to_string(markerOpt.has_value())
                  + " bendPin=" + std::to_string(bendPinnedOuterOk)
                  + " finite=" + std::to_string(dragStressFinite)
                  + " undo=" + std::to_string(audioSurvivedUndo)
                  + " redo=" + std::to_string(audioSurvivedRedo)
                  + " removed=" + std::to_string(removedManual));
    }
}

} // namespace

namespace sluga
{
int runWarpTests()
{
    gFailures = 0;
    std::cout << "=== Running Sluga DAW Warp Unit Tests (Phases 2, 3, 4, 5, 6, 7 & Regression/Bend) ===\n";
    runTempoMapTests();
    runWarpMapTests();
    runRePitchEngineTests();
    runTransientAnalyzerTests();
    runBeatsEngineTests();
    runSpectralEngineTests();
    runTonesAndTextureTests();
    runPhase6IntegrationTests();
    runPhase7CacheAndQualityTests();
    runCrashRegressionAndManualBendTests();
    std::cout << "=== Finished: " << (gFailures == 0 ? "ALL WARP TESTS PASSED" : (std::to_string(gFailures) + " FAILED")) << " ===\n";
    return gFailures == 0 ? 0 : 1;
}
} // namespace sluga
