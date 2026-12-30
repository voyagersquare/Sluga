#include "warp/IStretchEngine.h"
#include "warp/RePitchEngine.h"
#include "warp/TempoMap.h"
#include "warp/WarpMap.h"
#include "warp/WarpTypes.h"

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

} // namespace

namespace sluga
{
int runWarpTests()
{
    gFailures = 0;
    std::cout << "=== Running Sluga DAW Warp Phase 2 Unit Tests (TempoMap, WarpMap, IStretchEngine, RePitch) ===\n";
    runTempoMapTests();
    runWarpMapTests();
    runRePitchEngineTests();
    std::cout << "=== Finished: " << (gFailures == 0 ? "ALL WARP PHASE 2 TESTS PASSED" : (std::to_string(gFailures) + " FAILED")) << " ===\n";
    return gFailures == 0 ? 0 : 1;
}
} // namespace sluga
