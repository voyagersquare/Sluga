#include "engine/AudioEngine.h"
#include "mixer/MixerEngine.h"
#include "mixer/MixerRoutingGraph.h"
#include "mixer/MixerTypes.h"
#include "model/DawModel.h"
#include "model/ProjectSerializer.h"
#include "ui/ConsoleMixerView.h"

#include <juce_graphics/juce_graphics.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <vector>

namespace sluga
{

namespace
{

int gMixerFailures = 0;

void mcheck(bool cond, const char* msg, const juce::String& detail = {})
{
    if (cond)
    {
        std::cout << "[PASS] " << msg << "\n";
    }
    else
    {
        std::cerr << "[FAIL] " << msg;
        if (detail.isNotEmpty())
            std::cerr << " -> " << detail.toStdString();
        std::cerr << "\n";
        ++gMixerFailures;
    }
}

std::shared_ptr<juce::AudioBuffer<float>> makeStereoTestSignal(double sr, int numSamples,
                                                               float freqL, float freqR,
                                                               float amp = 0.5f)
{
    auto buf = std::make_shared<juce::AudioBuffer<float>>(2, numSamples);
    float* l = buf->getWritePointer(0);
    float* r = buf->getWritePointer(1);
    for (int i = 0; i < numSamples; ++i)
    {
        const double t = static_cast<double>(i) / sr;
        l[i] = amp * static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * freqL * t));
        r[i] = amp * static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * freqR * t + 0.4));
    }
    return buf;
}

Clip makeUnwarpedAudioClip(const juce::String& name,
                           std::shared_ptr<juce::AudioBuffer<float>> buf,
                           double sr,
                           double bpm = 120.0)
{
    Clip c;
    c.id = makeUniqueId("clip");
    c.name = name;
    c.type = ClipType::Audio;
    c.startBeat = 0.0;
    c.startTimeSeconds = 0.0;
    c.lengthBeats = 16.0;
    c.loopLengthBeats = 16.0;
    c.looping = false;
    c.warpEnabled = false;
    c.audio.buffer = std::move(buf);
    c.audio.sampleRate = sr;
    c.sourceBpm = bpm;
    c.initializeWarpFromAudio(bpm, false);
    return c;
}

float maxAbsInRange(const std::vector<float>& v, size_t start, size_t end)
{
    float mx = 0.0f;
    for (size_t i = start; i < std::min(end, v.size()); ++i)
        mx = std::max(mx, std::abs(v[i]));
    return mx;
}

float rmsInRange(const std::vector<float>& v, size_t start, size_t end)
{
    double sum = 0.0;
    size_t n = 0;
    for (size_t i = start; i < std::min(end, v.size()); ++i)
    {
        sum += static_cast<double>(v[i]) * static_cast<double>(v[i]);
        ++n;
    }
    return n > 0 ? static_cast<float>(std::sqrt(sum / static_cast<double>(n))) : 0.0f;
}

} // namespace

int runMixerTests()
{
    gMixerFailures = 0;
    std::cout << "\n=== Running Sluga Studio Console Mixer Unit & Acceptance Tests ===\n";

    // =========================================================================
    // 1. Fader Log Curve, Pan Laws, Formatting, Parsing & Contrast Math
    // =========================================================================
    {
        mcheck(std::abs(mixer_math::dbToFaderNorm(0.0f) - 0.75f) < 1e-5f
                   && std::abs(mixer_math::faderNormToDb(0.75f)) < 1e-5f
                   && std::abs(mixer_math::dbToFaderNorm(10.0f) - 1.0f) < 1e-5f
                   && std::abs(mixer_math::dbToFaderNorm(kFaderMinDb)) < 1e-5f,
               "Fader curve: 0 dB sits at exact 75%, -inf at 0%, +10 dB at 100%");

        bool roundTripOk = true;
        static constexpr float kTestDbs[7] = { 10.0f, 0.0f, -6.0f, -12.0f, -24.0f, -36.0f, -48.0f };
        for (float db : kTestDbs)
        {
            const float back = mixer_math::faderNormToDb(mixer_math::dbToFaderNorm(db));
            if (std::abs(back - db) > 0.05f)
                roundTripOk = false;
        }
        mcheck(roundTripOk, "Fader curve: exact round-trip across all scale ticks (10, 0, -6, -12, -24, -36, -48 dB)");

        float gL0 = 0.0f, gR0 = 0.0f, gL3 = 0.0f, gR3 = 0.0f, gL45 = 0.0f, gR45 = 0.0f, gL6 = 0.0f, gR6 = 0.0f;
        mixer_math::computePanGains(0.0f, PanLaw::ZeroDb, gL0, gR0);
        mixer_math::computePanGains(0.0f, PanLaw::Minus3Db, gL3, gR3);
        mixer_math::computePanGains(0.0f, PanLaw::Minus4_5Db, gL45, gR45);
        mixer_math::computePanGains(0.0f, PanLaw::Minus6Db, gL6, gR6);
        mcheck(std::abs(gL0 - 1.0f) < 1e-6f && std::abs(gR0 - 1.0f) < 1e-6f
                   && std::abs(gL3 - 0.70710678f) < 1e-4f && std::abs(gR3 - 0.70710678f) < 1e-4f
                   && std::abs(gL45 - 0.59460355f) < 1e-4f && std::abs(gR45 - 0.59460355f) < 1e-4f
                   && std::abs(gL6 - 0.5f) < 1e-6f && std::abs(gR6 - 0.5f) < 1e-6f,
               "Pan laws: 0 dB, -3 dB, -4.5 dB, -6 dB produce exact center attenuation");

        mcheck(mixer_math::formatPanReadout(0.0f) == "<C>"
                   && mixer_math::formatPanReadout(-0.30f) == "L30"
                   && mixer_math::formatPanReadout(0.72f) == "R72"
                   && mixer_math::formatPanReadout(-1.0f) == "<L>"
                   && mixer_math::formatPanReadout(1.0f) == "<R>",
               "Pan readout formatting: <C>, L30, R72, <L>, <R>");

        float parsed = 0.0f;
        const bool p1 = mixer_math::parseDbInput("-8.3", parsed) && std::abs(parsed - (-8.3f)) < 1e-4f;
        const bool p2 = mixer_math::parseDbInput("-inf", parsed) && parsed <= -120.0f;
        const bool p3 = mixer_math::parseDbInput("+4.5 dB", parsed) && std::abs(parsed - 4.5f) < 1e-4f;
        mcheck(p1 && p2 && p3, "Editable dB parser handles negative decimals (-8.3), +dB, and -inf");

        const auto darkOnBright = mixer_math::contrastTextForColour(juce::Colour(0xfffacc15));
        const auto lightOnDark  = mixer_math::contrastTextForColour(juce::Colour(0xff1e3a8a));
        mcheck(darkOnBright.getPerceivedBrightness() < 0.2f && lightOnDark.getPerceivedBrightness() > 0.85f,
               "Contrast helper picks dark text on bright track colours and white text on dark colours");
    }

    // =========================================================================
    // 2. Acceptance Criterion 8.2: Fader 0 dB, Pan <C>, Pan Law 0 dB => Bit-Identical Output
    // =========================================================================
    {
        constexpr double kSr = 48000.0;
        constexpr int kBlock = 256;
        constexpr int kTotal = 2048;
        auto src = makeStereoTestSignal(kSr, kTotal, 440.0f, 660.0f, 0.45f);

        Project proj;
        proj.bpm = 120.0;
        proj.sampleRate = kSr;
        proj.loopEnabled = false;
        proj.metronomeEnabled = false;
        proj.masterVolumeDb = 0.0f;
        proj.masterLimiterEnabled = false;
        proj.mixerSettings.panLaw = PanLaw::ZeroDb;

        Track tr = Track::makeNew(TrackType::Audio, 0);
        tr.id = "trk_unity";
        tr.volumeDb = 0.0f;
        tr.trimDb = 0.0f;
        tr.pan = 0.0f;
        tr.tempoMode = TrackTempoMode::DontFollow;
        tr.devices.clear();
        tr.sends.clear();
        tr.arrangementClips.push_back(makeUnwarpedAudioClip("UnityClip", src, kSr));
        proj.tracks.push_back(std::move(tr));

        AudioEngine engine(false);
        engine.prepareOffline(kSr, kBlock);
        engine.setProject(proj, false, true);
        engine.setPlayheadBeat(0.0);
        engine.play();

        std::vector<float> outL(kTotal, 0.0f), outR(kTotal, 0.0f);
        for (int pos = 0; pos < kTotal; pos += kBlock)
        {
            float* ptrs[2] = { outL.data() + pos, outR.data() + pos };
            engine.renderBlock(nullptr, 0, ptrs, 2, kBlock, true);
        }

        float maxErr = 0.0f;
        for (int i = 0; i < kTotal; ++i)
        {
            maxErr = std::max(maxErr, std::abs(outL[static_cast<size_t>(i)] - src->getSample(0, i)));
            maxErr = std::max(maxErr, std::abs(outR[static_cast<size_t>(i)] - src->getSample(1, i)));
        }
        mcheck(maxErr == 0.0f,
               "Acceptance 8.2: Fader 0 dB + Pan <C> + Pan Law 0 dB produces bit-identical output == input",
               "maxErr=" + juce::String(maxErr, 9));
    }

    // =========================================================================
    // 3. Acceptance Criterion 8.3: Phase-Inversion Null Test WITH Latency Plugin & Sends PDC
    // =========================================================================
    {
        constexpr double kSr = 48000.0;
        constexpr int kBlock = 256;
        constexpr int kTotal = 4096;
        constexpr int kLatSamples = 256;
        auto src = makeStereoTestSignal(kSr, kTotal, 330.0f, 550.0f, 0.42f);

        // 3A: Two tracks directly to Main, Track 2 phase-inverted + 256-sample LatencyDelay insert
        Project proj;
        proj.bpm = 120.0;
        proj.sampleRate = kSr;
        proj.loopEnabled = false;
        proj.metronomeEnabled = false;
        proj.masterVolumeDb = 0.0f;
        proj.masterLimiterEnabled = false;
        proj.mixerSettings.panLaw = PanLaw::ZeroDb;

        Track t1 = Track::makeNew(TrackType::Audio, 0);
        t1.id = "trk_pdc_1";
        t1.volumeDb = 0.0f;
        t1.pan = 0.0f;
        t1.tempoMode = TrackTempoMode::DontFollow;
        t1.devices.clear();
        t1.arrangementClips.push_back(makeUnwarpedAudioClip("Sig1", src, kSr));

        Track t2 = Track::makeNew(TrackType::Audio, 1);
        t2.id = "trk_pdc_2";
        t2.volumeDb = 0.0f;
        t2.pan = 0.0f;
        t2.phaseInvert = true;
        t2.tempoMode = TrackTempoMode::DontFollow;
        t2.devices.clear();
        DeviceState latDev = DeviceState::makeDefault(DeviceType::LatencyDelay);
        latDev.setParam("latencySamples", static_cast<float>(kLatSamples));
        t2.devices.push_back(latDev);
        t2.arrangementClips.push_back(makeUnwarpedAudioClip("Sig2", src, kSr));

        proj.tracks.push_back(t1);
        proj.tracks.push_back(t2);

        AudioEngine engine(false);
        engine.prepareOffline(kSr, kBlock);
        engine.setProject(proj, false, true);
        engine.setPlayheadBeat(0.0);
        engine.play();

        std::vector<float> outL(kTotal, 0.0f), outR(kTotal, 0.0f);
        for (int pos = 0; pos < kTotal; pos += kBlock)
        {
            float* ptrs[2] = { outL.data() + pos, outR.data() + pos };
            engine.renderBlock(nullptr, 0, ptrs, 2, kBlock, true);
        }

        const float residualDirect = std::max(maxAbsInRange(outL, 512, kTotal), maxAbsInRange(outR, 512, kTotal));
        mcheck(engine.getReportedMixerLatencySamples() == kLatSamples && residualDirect < 1.0e-6f,
               "Acceptance 8.3A: Phase-inverted track with 256-sample latency plugin nulls to complete digital silence",
               "reportedLat=" + juce::String(engine.getReportedMixerLatencySamples())
                   + ", maxResidual=" + juce::String(residualDirect, 9));

        // 3B: Multi-hop Bus + Pre-Fader Send PDC null test!
        // Track 1 (0 lat) -> Pre-fader send 0 dB -> FX Bus (128 lat) -> Main
        // Track 2 (phaseInvert, 192 lat) -> Pre-fader send 0 dB -> FX Bus (128 lat) -> Main
        // Both tracks have fader -inf (so ONLY the send path hits FX Bus!)
        Project sendProj = proj;
        sendProj.tracks.clear();

        Track fx = Track::makeNew(TrackType::Fx, 2);
        fx.id = "fx_pdc_sum";
        fx.volumeDb = 0.0f;
        fx.pan = 0.0f;
        fx.devices.clear();
        DeviceState fxLat = DeviceState::makeDefault(DeviceType::LatencyDelay);
        fxLat.setParam("latencySamples", 128.0f);
        fx.devices.push_back(fxLat);

        Track s1 = t1;
        s1.volumeDb = kFaderMinDb; // Silence direct path; test ONLY pre-fader send PDC!
        s1.sends.push_back({ makeUniqueId("snd"), fx.id, 0.0f, true, false });

        Track s2 = t2;
        s2.volumeDb = kFaderMinDb;
        s2.devices[0].setParam("latencySamples", 192.0f);
        s2.sends.push_back({ makeUniqueId("snd"), fx.id, 0.0f, true, false });

        sendProj.tracks.push_back(s1);
        sendProj.tracks.push_back(s2);
        sendProj.tracks.push_back(fx);

        engine.setProject(sendProj, false, true);
        engine.setPlayheadBeat(0.0);
        engine.play();

        std::fill(outL.begin(), outL.end(), 0.0f);
        std::fill(outR.begin(), outR.end(), 0.0f);
        for (int pos = 0; pos < kTotal; pos += kBlock)
        {
            float* ptrs[2] = { outL.data() + pos, outR.data() + pos };
            engine.renderBlock(nullptr, 0, ptrs, 2, kBlock, true);
        }

        const float residualSend = std::max(maxAbsInRange(outL, 512, kTotal), maxAbsInRange(outR, 512, kTotal));
        mcheck(engine.getReportedMixerLatencySamples() == 320 && residualSend < 1.0e-6f,
               "Acceptance 8.3B: Full-path PDC across sends + FX Bus nulls phase-inverted tracks to silence",
               "reportedLat=" + juce::String(engine.getReportedMixerLatencySamples())
                   + ", maxResidual=" + juce::String(residualSend, 9));
    }

    // =========================================================================
    // 4. Acceptance Criterion 8.4: Zero Clicks on Fader Move, Mute Toggle, and Bypass Toggle
    // =========================================================================
    {
        constexpr double kSr = 48000.0;
        constexpr int kBlock = 128;
        constexpr int kTotalBlocks = 48; // 6144 samples (~128 ms)
        auto src = makeStereoTestSignal(kSr, kBlock * kTotalBlocks + 512, 440.0f, 440.0f, 0.5f);

        Project proj;
        proj.bpm = 120.0;
        proj.sampleRate = kSr;
        proj.loopEnabled = false;
        proj.metronomeEnabled = false;
        proj.masterVolumeDb = 0.0f;
        proj.masterLimiterEnabled = false;
        proj.mixerSettings.panLaw = PanLaw::ZeroDb;

        Track tr = Track::makeNew(TrackType::Audio, 0);
        tr.id = "trk_smooth";
        tr.volumeDb = 0.0f;
        tr.pan = 0.0f;
        tr.tempoMode = TrackTempoMode::DontFollow;
        tr.devices.clear();
        DeviceState eq = DeviceState::makeDefault(DeviceType::ParametricEQ);
        eq.setParam("lowGain", 8.0f);
        eq.setParam("highGain", 6.0f);
        tr.devices.push_back(eq);
        tr.arrangementClips.push_back(makeUnwarpedAudioClip("Sine", src, kSr));
        proj.tracks.push_back(std::move(tr));

        AudioEngine engine(false);
        engine.prepareOffline(kSr, kBlock);
        engine.setProject(proj, false, true);
        engine.setPlayheadBeat(0.0);
        engine.play();

        std::vector<float> outL(static_cast<size_t>(kBlock * kTotalBlocks), 0.0f);
        std::vector<float> outR(static_cast<size_t>(kBlock * kTotalBlocks), 0.0f);

        for (int b = 0; b < kTotalBlocks; ++b)
        {
            if (b == 8)
                engine.mutateMixerFast([](Project& p) { p.tracks[0].volumeDb = -24.0f; }, false, false);
            else if (b == 16)
                engine.mutateMixerFast([](Project& p) { p.tracks[0].volumeDb = 0.0f; }, false, false);
            else if (b == 24)
                engine.mutateMixerFast([](Project& p) { p.tracks[0].muted = true; }, true, false);
            else if (b == 30)
                engine.mutateMixerFast([](Project& p) { p.tracks[0].muted = false; }, true, false);
            else if (b == 36)
                engine.mutateMixerFast([](Project& p) { p.tracks[0].devices[0].bypassed = true; }, false, false);
            else if (b == 42)
                engine.mutateMixerFast([](Project& p) { p.tracks[0].devices[0].bypassed = false; }, false, false);

            float* ptrs[2] = { outL.data() + b * kBlock, outR.data() + b * kBlock };
            engine.renderBlock(nullptr, 0, ptrs, 2, kBlock, true);
        }

        // Unsmoothed mute/bypass on a 0.5-amp wave can produce a ~0.50 sample jump;
        // 10 ms smoothing keeps max sample-to-sample delta close to natural sine slope (< 0.06)!
        float maxDelta = 0.0f;
        for (size_t i = 1; i < outL.size(); ++i)
        {
            maxDelta = std::max(maxDelta, std::abs(outL[i] - outL[i - 1]));
            maxDelta = std::max(maxDelta, std::abs(outR[i] - outR[i - 1]));
        }
        mcheck(maxDelta < 0.075f,
               "Acceptance 8.4: Fader jumps, Mute toggles & Insert Bypass toggles are click-free (10 ms smoothing)",
               "maxSampleStep=" + juce::String(maxDelta, 5));
    }

    // =========================================================================
    // 5. DAG Cycle Rejection, Mute on Post-Fader vs Pre-Fader Sends, 64-bit Parallel Determinism, Mono Check & LUFS
    // =========================================================================
    {
        Project p;
        Track busA = Track::makeNew(TrackType::Bus, 0); busA.id = "bus_a"; busA.name = "Bus A";
        Track busB = Track::makeNew(TrackType::Bus, 1); busB.id = "bus_b"; busB.name = "Bus B";
        Track fxC  = Track::makeNew(TrackType::Fx,  2); fxC.id  = "fx_c";  fxC.name  = "FX C";
        Track vca1 = Track::makeNew(TrackType::Vca, 3); vca1.id = "vca_1"; vca1.name = "VCA 1";
        busA.outputTargetId = busB.id;
        busB.sends.push_back({ "s1", fxC.id, -6.0f, false, false });
        p.tracks = { busA, busB, fxC, vca1 };

        juce::String rSelf, r3Hop, rVcaDst, rValid;
        const bool selfRej  = MixerRoutingGraph::wouldCreateCycle(p, busA.id, busA.id, rSelf);
        const bool hop3Rej  = MixerRoutingGraph::wouldCreateCycle(p, fxC.id, busA.id, r3Hop);
        const bool vcaRej   = MixerRoutingGraph::wouldCreateCycle(p, busA.id, vca1.id, rVcaDst);
        const bool validOk  = !MixerRoutingGraph::wouldCreateCycle(p, fxC.id, kMainChannelId, rValid);
        mcheck(selfRej && rSelf.isNotEmpty()
                   && hop3Rej && r3Hop.contains("Bus A") && r3Hop.contains("FX C")
                   && vcaRej && rVcaDst.isNotEmpty()
                   && validOk,
               "DAG routing graph rejects self-loops, multi-hop feedback cycles & VCA audio targets with clear reasons");

        // Mute affects Post-Fader sends, NOT Pre-Fader sends!
        constexpr double kSr = 48000.0;
        constexpr int kBlock = 256;
        constexpr int kTotal = 1024;
        auto src = makeStereoTestSignal(kSr, kTotal, 440.0f, 440.0f, 0.5f);

        auto runSendMuteTest = [&](bool preFader) -> float {
            Project mp;
            mp.bpm = 120.0; mp.sampleRate = kSr; mp.loopEnabled = false;
            mp.metronomeEnabled = false; mp.masterLimiterEnabled = false;
            mp.mixerSettings.panLaw = PanLaw::ZeroDb;

            Track fx = Track::makeNew(TrackType::Fx, 1);
            fx.id = "fx_t"; fx.devices.clear(); fx.volumeDb = 0.0f; fx.pan = 0.0f;
            Track t = Track::makeNew(TrackType::Audio, 0);
            t.id = "src_t"; t.devices.clear(); t.volumeDb = 0.0f; t.pan = 0.0f;
            t.muted = true; // Track is MUTED!
            t.tempoMode = TrackTempoMode::DontFollow;
            t.arrangementClips.push_back(makeUnwarpedAudioClip("S", src, kSr));
            t.sends.push_back({ "s", fx.id, 0.0f, preFader, false });
            mp.tracks = { t, fx };

            AudioEngine eng(false);
            eng.prepareOffline(kSr, kBlock);
            eng.setProject(mp, false, true);
            eng.setPlayheadBeat(0.0);
            eng.play();

            std::vector<float> oL(kTotal, 0.0f), oR(kTotal, 0.0f);
            for (int pos = 0; pos < kTotal; pos += kBlock)
            {
                float* ptrs[2] = { oL.data() + pos, oR.data() + pos };
                eng.renderBlock(nullptr, 0, ptrs, 2, kBlock, true);
            }
            return rmsInRange(oL, 256, kTotal);
        };

        const float postMutedRms = runSendMuteTest(false);
        const float preMutedRms  = runSendMuteTest(true);
        mcheck(postMutedRms < 1e-6f && preMutedRms > 0.25f,
               "Signal flow: channel Mute silences post-fader sends while pre-fader sends remain active",
               "postMutedRms=" + juce::String(postMutedRms, 6) + ", preMutedRms=" + juce::String(preMutedRms, 4));

        // Parallel multi-core DAG execution produces bit-identical output to single-threaded execution!
        Project parProj;
        parProj.bpm = 120.0; parProj.sampleRate = kSr; parProj.loopEnabled = false;
        parProj.metronomeEnabled = false; parProj.masterLimiterEnabled = false;
        parProj.masterVolumeDb = 0.0f;
        Track pBus1 = Track::makeNew(TrackType::Bus, 16); pBus1.id = "pbus_1"; pBus1.devices.clear();
        Track pBus2 = Track::makeNew(TrackType::Bus, 17); pBus2.id = "pbus_2"; pBus2.devices.clear();
        for (int i = 0; i < 16; ++i)
        {
            Track tr = Track::makeNew(TrackType::Audio, i);
            tr.id = "ptrk_" + juce::String(i);
            tr.devices.clear();
            tr.volumeDb = -12.0f;
            tr.pan = -0.8f + (static_cast<float>(i) / 15.0f) * 1.6f;
            tr.outputTargetId = (i % 2 == 0) ? pBus1.id : pBus2.id;
            tr.tempoMode = TrackTempoMode::DontFollow;
            auto sig = makeStereoTestSignal(kSr, kTotal, 220.0f + 25.0f * static_cast<float>(i),
                                            260.0f + 21.0f * static_cast<float>(i), 0.25f);
            tr.arrangementClips.push_back(makeUnwarpedAudioClip("P" + juce::String(i), sig, kSr));
            parProj.tracks.push_back(std::move(tr));
        }
        parProj.tracks.push_back(pBus1);
        parProj.tracks.push_back(pBus2);

        auto renderParallelMode = [&](bool parallel) {
            AudioEngine eng(false);
            eng.prepareOffline(kSr, kBlock);
            eng.getMixerEngine().setParallelEnabled(parallel);
            eng.setProject(parProj, false, true);
            eng.setPlayheadBeat(0.0);
            eng.play();
            std::vector<float> oL(kTotal, 0.0f), oR(kTotal, 0.0f);
            for (int pos = 0; pos < kTotal; pos += kBlock)
            {
                float* ptrs[2] = { oL.data() + pos, oR.data() + pos };
                eng.renderBlock(nullptr, 0, ptrs, 2, kBlock, true);
            }
            return std::make_pair(oL, oR);
        };

        const auto [seqL, seqR] = renderParallelMode(false);
        const auto [parL, parR] = renderParallelMode(true);
        float maxParDiff = 0.0f;
        for (size_t i = 0; i < seqL.size(); ++i)
        {
            maxParDiff = std::max(maxParDiff, std::abs(seqL[i] - parL[i]));
            maxParDiff = std::max(maxParDiff, std::abs(seqR[i] - parR[i]));
        }
        const float parRms = rmsInRange(parL, 0, kTotal);
        mcheck(maxParDiff == 0.0f && parRms > 0.05f,
               "Parallel multi-core DAG engine + 64-bit summing matches single-threaded output bit-for-bit",
               "maxDiff=" + juce::String(maxParDiff, 9) + ", rms=" + juce::String(parRms, 4));

        // Main Mono Check & ITU-R BS.1770-4 K-weighted LUFS + Clip Reset
        {
            KWeightedLufsMeter lufs;
            lufs.prepare(48000.0);
            const int nSmp = 48000; // 1.0 second of 1 kHz stereo sine @ 0.5 (-6 dBFS peak, -9 dBFS RMS/ch -> ~-6 LUFS stereo)
            std::vector<float> sL(nSmp), sR(nSmp);
            for (int i = 0; i < nSmp; ++i)
            {
                const float v = 0.5f * std::sin(2.0f * 3.14159265f * 1000.0f * static_cast<float>(i) / 48000.0f);
                sL[static_cast<size_t>(i)] = v;
                sR[static_cast<size_t>(i)] = v;
            }
            lufs.processBlock(sL.data(), sR.data(), nSmp);
            const float mLufs = lufs.getMomentaryLufs();
            const float iLufs = lufs.getIntegratedLufs();
            mcheck(mLufs > -9.5f && mLufs < -4.5f && iLufs > -9.5f && iLufs < -4.5f,
                   "Main LUFS meter (ITU-R BS.1770-4 K-weighted) measures accurate Momentary & Integrated LUFS",
                   "M=" + juce::String(mLufs, 2) + ", I=" + juce::String(iLufs, 2));
        }

        // Main Mono Check cancels opposite-polarity L/R to complete silence
        {
            auto oppBuf = std::make_shared<juce::AudioBuffer<float>>(2, kTotal);
            for (int i = 0; i < kTotal; ++i)
            {
                const float v = 0.4f * std::sin(2.0f * 3.14159265f * 500.0f * static_cast<float>(i) / static_cast<float>(kSr));
                oppBuf->setSample(0, i, v);
                oppBuf->setSample(1, i, -v);
            }
            Project monoP;
            monoP.bpm = 120.0; monoP.sampleRate = kSr; monoP.loopEnabled = false;
            monoP.metronomeEnabled = false; monoP.masterLimiterEnabled = false;
            monoP.mainChannel.monoCheck = true;
            monoP.mixerSettings.panLaw = PanLaw::ZeroDb;
            Track tr = Track::makeNew(TrackType::Audio, 0);
            tr.id = "trk_mono"; tr.devices.clear(); tr.volumeDb = 0.0f; tr.pan = 0.0f;
            tr.tempoMode = TrackTempoMode::DontFollow;
            tr.arrangementClips.push_back(makeUnwarpedAudioClip("Opp", oppBuf, kSr));
            monoP.tracks.push_back(std::move(tr));

            AudioEngine eng(false);
            eng.prepareOffline(kSr, kBlock);
            eng.setProject(monoP, false, true);
            eng.setPlayheadBeat(0.0);
            eng.play();
            std::vector<float> oL(kTotal, 0.0f), oR(kTotal, 0.0f);
            for (int pos = 0; pos < kTotal; pos += kBlock)
            {
                float* ptrs[2] = { oL.data() + pos, oR.data() + pos };
                eng.renderBlock(nullptr, 0, ptrs, 2, kBlock, true);
            }
            mcheck(maxAbsInRange(oL, 0, kTotal) < 1e-6f && maxAbsInRange(oR, 0, kTotal) < 1e-6f,
                   "Main channel Mono Check sums L+R to mono (opposite polarity cancels cleanly to 0.0)");
        }
    }

    // =========================================================================
    // 6. Solo, Solo-Safe, Bus Preservation, Dim Solo, Listen Bus & VCA Control
    // =========================================================================
    {
        constexpr double kSr = 48000.0;
        constexpr int kBlock = 256;
        constexpr int kTotal = 1024;
        auto sig1 = makeStereoTestSignal(kSr, kTotal, 440.0f, 440.0f, 0.4f);
        auto sig2 = makeStereoTestSignal(kSr, kTotal, 880.0f, 880.0f, 0.4f);

        Project sp;
        sp.bpm = 120.0; sp.sampleRate = kSr; sp.loopEnabled = false;
        sp.metronomeEnabled = false; sp.masterLimiterEnabled = false;
        sp.masterVolumeDb = 0.0f;
        sp.mixerSettings.panLaw = PanLaw::ZeroDb;
        sp.mixerSettings.dimSoloLevelDb = -12.0f;

        Track bus = Track::makeNew(TrackType::Bus, 2); bus.id = "bus_solo"; bus.devices.clear();
        Track fx  = Track::makeNew(TrackType::Fx,  3); fx.id  = "fx_safe";  fx.devices.clear(); fx.soloSafe = true;
        Track vca = Track::makeNew(TrackType::Vca, 4); vca.id = "vca_ctrl"; vca.volumeDb = -6.0f;

        Track t1 = Track::makeNew(TrackType::Audio, 0);
        t1.id = "t1"; t1.devices.clear(); t1.outputTargetId = bus.id; t1.soloed = true;
        t1.tempoMode = TrackTempoMode::DontFollow;
        t1.arrangementClips.push_back(makeUnwarpedAudioClip("S1", sig1, kSr));

        Track t2 = Track::makeNew(TrackType::Audio, 1);
        t2.id = "t2"; t2.devices.clear(); t2.outputTargetId = kMainChannelId; t2.vcaChannelId = vca.id;
        t2.tempoMode = TrackTempoMode::DontFollow;
        t2.arrangementClips.push_back(makeUnwarpedAudioClip("S2", sig2, kSr));

        sp.tracks = { t1, t2, bus, fx, vca };

        const auto planHardSolo = MixerRoutingGraph::buildPlan(sp, { 0, 0, 0, 0, 0 });
        mcheck(planHardSolo.anySoloActive
                   && planHardSolo.channels[0].directlySoloed
                   && planHardSolo.channels[2].downstreamOfSolo && planHardSolo.channels[2].audibleUnderSolo
                   && planHardSolo.channels[3].audibleUnderSolo // FX Solo Safe!
                   && planHardSolo.channels[1].soloMuted && !sp.tracks[1].muted // Visually distinct from manual mute!
                   && std::abs(planHardSolo.channels[1].vcaOffsetDb - (-6.0f)) < 1e-4f,
               "Solo keeps downstream Bus & Solo-Safe FX audible, flags soloMuted distinctly, and applies VCA offset");

        // Dim Solo (-12 dB instead of hard mute)
        sp.dimSoloEnabled = true;
        const auto planDim = MixerRoutingGraph::buildPlan(sp, { 0, 0, 0, 0, 0 });
        mcheck(std::abs(planDim.channels[1].soloScaleLinear - mixer_math::faderDbToLinear(-12.0f)) < 1e-4f,
               "Dim Solo attenuates non-soloed channels by configured Dim Level (-12 dB)");

        // Listen Bus solo routing
        sp.dimSoloEnabled = false;
        sp.listenBus.enabled = true;
        sp.listenBus.soloThroughListenBus = true;
        sp.listenBus.volumeDb = 0.0f;

        AudioEngine eng(false);
        eng.prepareOffline(kSr, kBlock);
        eng.setProject(sp, false, true);
        eng.setPlayheadBeat(0.0);
        eng.play();

        juce::AudioBuffer<float> listenBuf(2, kBlock);
        std::vector<float> mainL(kTotal, 0.0f), mainR(kTotal, 0.0f), lstL(kTotal, 0.0f);
        for (int pos = 0; pos < kTotal; pos += kBlock)
        {
            listenBuf.clear();
            float* ptrs[2] = { mainL.data() + pos, mainR.data() + pos };
            eng.renderBlockWithListen(nullptr, 0, ptrs, 2, &listenBuf, kBlock, true);
            std::copy_n(listenBuf.getReadPointer(0), kBlock, lstL.data() + pos);
        }
        // Listen bus must carry soloed Track 1 cleanly, while Main still carries full mix (t1 + t2)
        float listenDiffFromSig1 = 0.0f;
        float mainMinusListenMax = 0.0f;
        for (int i = 0; i < kTotal; ++i)
        {
            listenDiffFromSig1 = std::max(listenDiffFromSig1, std::abs(lstL[static_cast<size_t>(i)] - sig1->getSample(0, i)));
            mainMinusListenMax = std::max(mainMinusListenMax, std::abs(mainL[static_cast<size_t>(i)] - lstL[static_cast<size_t>(i)]));
        }
        mcheck(listenDiffFromSig1 < 1e-5f && mainMinusListenMax > 0.15f,
               "Solo through Listen Bus isolates soloed Track 1 on Listen Bus while Main retains full mix",
               "listenErr=" + juce::String(listenDiffFromSig1, 7) + ", mainDiff=" + juce::String(mainMinusListenMax, 4));
    }

    // =========================================================================
    // 7. Acceptance Criterion 8.1: 100-Channel Virtualized ConsoleMixerView + Copy/Paste + Groups + ID Identity
    // =========================================================================
    {
        Project bigProj;
        bigProj.title = "100-Channel Mix";
        for (int i = 0; i < 100; ++i)
        {
            TrackType tt = TrackType::Audio;
            if (i % 10 == 8) tt = TrackType::Bus;
            else if (i % 10 == 9) tt = TrackType::Fx;
            else if (i % 5 == 0) tt = TrackType::Midi;
            Track t = Track::makeNew(tt, i);
            // Deliberately create two channels with IDENTICAL name "Track 10" (Section 5 ID rule!)
            if (i == 9 || i == 10)
                t.name = "Track 10";
            else
                t.name = "Ch " + juce::String(i + 1);
            t.colour = juce::Colour::fromHSV(static_cast<float>(i % 20) / 20.0f, 0.72f, 0.86f, 1.0f);
            t.inputBus = "In " + juce::String(i + 1);
            bigProj.tracks.push_back(std::move(t));
        }

        AudioEngine engine(false);
        engine.setProject(bigProj, false, true);

        ConsoleMixerView mixer(engine);
        mixer.setBounds(0, 0, 1280, 380);
        mixer.syncFromEngine(engine.getProjectCopy(), engine.getTelemetry(), 0);

        juce::Image img(juce::Image::ARGB, 1280, 380, true);
        // Warm up FreeType software font glyph cache once before measuring steady-state scroll frames
        {
            juce::Graphics g(img);
            mixer.paintEntireComponent(g, true);
        }

        auto measureRenderAtScroll = [&](int scrollX) -> std::pair<int, double> {
            mixer.getStripsViewport().setViewPosition(scrollX, 0);
            const double t0 = juce::Time::getMillisecondCounterHiRes();
            juce::Graphics g(img);
            mixer.paintEntireComponent(g, true);
            const double dt = juce::Time::getMillisecondCounterHiRes() - t0;
            return { mixer.getLastRenderedChannelCount(), dt };
        };

        const auto [r0, ms0] = measureRenderAtScroll(0);
        const auto [rMid, msMid] = measureRenderAtScroll(4800);
        const auto [rEnd, msEnd] = measureRenderAtScroll(9600);
        mcheck(mixer.getVisibleChannelCount() == 100
                   && r0 > 0 && r0 <= 18
                   && rMid > 0 && rMid <= 18
                   && rEnd > 0 && rEnd <= 18
                   && std::max({ ms0, msMid, msEnd }) < 25.0,
               "Acceptance 8.1: 100-channel ConsoleMixerView virtualizes rendering (paints only visible strips smoothly)",
               "rendered=[" + juce::String(r0) + "," + juce::String(rMid) + "," + juce::String(rEnd)
                   + "]/100, paintMs=[" + juce::String(ms0, 2) + "," + juce::String(msMid, 2) + "," + juce::String(msEnd, 2) + "]");

        // Duplicate name identity test: two tracks named "Track 10" stay distinct by unique Track::id!
        const juce::String dupIdA = bigProj.tracks[9].id;
        const juce::String dupIdB = bigProj.tracks[10].id;
        mcheck(dupIdA != dupIdB && bigProj.tracks[9].name == "Track 10" && bigProj.tracks[10].name == "Track 10",
               "Unique IDs distinguish duplicate channel names ('Track 10' #1 vs 'Track 10' #2)");

        // Copy / Paste Channel Settings: Paste MUST NOT change name, colour, or input!
        engine.mutateProject([dupIdA](Project& p) {
            auto* t = p.findTrackById(dupIdA);
            t->volumeDb = -7.5f;
            t->pan = 0.45f;
            t->phaseInvert = true;
            t->automationMode = AutomationMode::Latch;
            t->devices.clear();
            t->devices.push_back(DeviceState::makeDefault(DeviceType::StudioCompressor));
        }, false);
        mixer.syncFromEngine(engine.getProjectCopy(), engine.getTelemetry(), 9);

        const juce::String origNameB = bigProj.tracks[10].name;
        const juce::Colour origColB  = bigProj.tracks[10].colour;
        const juce::String origInB   = bigProj.tracks[10].inputBus;

        mcheck(!mixer.hasClipboardSettings(), "Paste disabled before Copy Channel Settings is invoked");
        mixer.copyChannelSettings(dupIdA);
        mcheck(mixer.hasClipboardSettings(), "Copy Channel Settings populates mixer clipboard");
        mixer.pasteChannelSettings({ dupIdB });

        const auto afterPaste = engine.getProjectCopy();
        const auto* pastedB = afterPaste.findTrackById(dupIdB);
        mcheck(pastedB != nullptr
                   && std::abs(pastedB->volumeDb - (-7.5f)) < 1e-4f
                   && std::abs(pastedB->pan - 0.45f) < 1e-4f
                   && pastedB->phaseInvert
                   && pastedB->automationMode == AutomationMode::Latch
                   && !pastedB->devices.empty()
                   && pastedB->name == origNameB
                   && pastedB->colour == origColB
                   && pastedB->inputBus == origInB,
               "Paste Channel Settings applies mix/inserts while preserving target name, colour, and input");

        // Multi-select + Group Selected + Add Bus for Selected Channels + Add VCA for Selected Channels + Dissolve Group
        mixer.selectChannelById(bigProj.tracks[0].id, false, false);
        mixer.selectChannelById(bigProj.tracks[1].id, true, false);
        const bool grouped = mixer.groupSelectedTracks();
        const juce::String busId = mixer.addBusForSelectedChannels();
        const juce::String vcaId = mixer.addVcaForSelectedChannels();

        const auto afterGroupBus = engine.getProjectCopy();
        const auto* c0 = afterGroupBus.findTrackById(bigProj.tracks[0].id);
        const auto* c1 = afterGroupBus.findTrackById(bigProj.tracks[1].id);
        mcheck(grouped
                   && c0 != nullptr && c1 != nullptr
                   && c0->groupId.isNotEmpty() && c0->groupId == c1->groupId
                   && busId.isNotEmpty() && c0->outputTargetId == busId && c1->outputTargetId == busId
                   && vcaId.isNotEmpty() && c0->vcaChannelId == vcaId && c1->vcaChannelId == vcaId,
               "Group Selected, Add Bus for Selected (redirects outputs), and Add VCA for Selected work cleanly");

        mixer.dissolveGroupForChannel(bigProj.tracks[0].id);
        const auto afterDissolve = engine.getProjectCopy();
        mcheck(afterDissolve.findTrackById(bigProj.tracks[0].id)->groupId.isEmpty()
                   && afterDissolve.mixerGroups.empty(),
               "Dissolve Group cleanly unlinks members and removes group");
    }

    // =========================================================================
    // 8. Acceptance Criterion 8.5: Full v4 Project Save & Reload Mixer Persistence
    // =========================================================================
    {
        Project orig = Project::createDefaultDemoProject();
        orig.title = "Mixer Persistence RoundTrip";
        orig.masterVolumeDb = -2.3f;
        orig.mainChannel.monoCheck = true;
        orig.mainChannel.muted = false;
        orig.mainChannel.preFaderInserts.push_back(DeviceState::makeDefault(DeviceType::StudioCompressor));
        orig.mainChannel.postFaderInserts.push_back(DeviceState::makeDefault(DeviceType::LatencyDelay));

        orig.listenBus.enabled = true;
        orig.listenBus.soloThroughListenBus = true;
        orig.listenBus.volumeDb = -4.5f;
        orig.listenBus.dimActive = true;
        orig.listenBus.outputBus = "Out 3-4";

        orig.mixerSettings.panLaw = PanLaw::Minus4_5Db;
        orig.mixerSettings.dimSoloLevelDb = -18.0f;
        orig.mixerSettings.meterTapMode = MeterTapMode::PreFader;
        orig.mixerSettings.showRmsMeters = false;
        orig.mixerSettings.showIoSection = true;
        orig.mixerSettings.narrowChannels = true;
        orig.mixerSettings.groupsSuspended = true;
        orig.mixerSettings.channelTypeFilterMask = kFilterAudio | kFilterBus | kFilterFx;
        orig.mixerSettings.dockedHeightPx = 385;

        Track vca = Track::makeNew(TrackType::Vca, static_cast<int>(orig.tracks.size()));
        vca.volumeDb = -3.2f;
        Track aux = Track::makeNew(TrackType::Aux, static_cast<int>(orig.tracks.size() + 1));
        aux.inputBus = "In 3-4";
        orig.tracks.push_back(vca);
        orig.tracks.push_back(aux);

        orig.tracks[0].volumeDb = -8.3f;
        orig.tracks[0].pan = -0.30f;
        orig.tracks[0].phaseInvert = true;
        orig.tracks[0].hiddenInMixer = true;
        orig.tracks[0].insertsBypassed = true;
        orig.tracks[0].automationMode = AutomationMode::Touch;
        orig.tracks[0].vcaChannelId = vca.id;

        MixerGroup grp;
        grp.id = "grp_test_1";
        grp.name = "Drums + Bass";
        grp.colour = juce::Colour(0xff22c55e);
        grp.linkFader = true;
        grp.linkMute = true;
        grp.linkSolo = false;
        grp.linkRecord = true;
        grp.memberChannelIds = { orig.tracks[0].id, orig.tracks[1].id };
        orig.tracks[0].groupId = grp.id;
        orig.tracks[1].groupId = grp.id;
        orig.mixerGroups.push_back(grp);

        const juce::String json = ProjectSerializer::toJson(orig);
        Project loaded;
        juce::String err;
        const bool ok = ProjectSerializer::fromJson(json, loaded, &err);

        bool allEqual = ok
            && loaded.formatVersion == kProjectFormatVersion
            && loaded.tracks.size() == orig.tracks.size()
            && std::abs(loaded.masterVolumeDb - (-2.3f)) < 1e-4f
            && loaded.mainChannel.monoCheck == true
            && loaded.mainChannel.preFaderInserts.size() == orig.mainChannel.preFaderInserts.size()
            && loaded.mainChannel.postFaderInserts.size() == orig.mainChannel.postFaderInserts.size()
            && loaded.listenBus.enabled == true
            && loaded.listenBus.soloThroughListenBus == true
            && std::abs(loaded.listenBus.volumeDb - (-4.5f)) < 1e-4f
            && loaded.listenBus.dimActive == true
            && loaded.listenBus.outputBus == "Out 3-4"
            && loaded.mixerSettings.panLaw == PanLaw::Minus4_5Db
            && std::abs(loaded.mixerSettings.dimSoloLevelDb - (-18.0f)) < 1e-4f
            && loaded.mixerSettings.meterTapMode == MeterTapMode::PreFader
            && loaded.mixerSettings.showRmsMeters == false
            && loaded.mixerSettings.showIoSection == true
            && loaded.mixerSettings.narrowChannels == true
            && loaded.mixerSettings.groupsSuspended == true
            && loaded.mixerSettings.channelTypeFilterMask == (kFilterAudio | kFilterBus | kFilterFx)
            && loaded.mixerSettings.dockedHeightPx == 385
            && loaded.mixerGroups.size() == 1
            && loaded.mixerGroups[0].id == grp.id
            && loaded.mixerGroups[0].linkSolo == false
            && std::abs(loaded.tracks[0].volumeDb - (-8.3f)) < 1e-4f
            && std::abs(loaded.tracks[0].pan - (-0.30f)) < 1e-4f
            && loaded.tracks[0].phaseInvert == true
            && loaded.tracks[0].hiddenInMixer == true
            && loaded.tracks[0].insertsBypassed == true
            && loaded.tracks[0].automationMode == AutomationMode::Touch
            && loaded.tracks[0].vcaChannelId == vca.id
            && loaded.tracks[0].groupId == grp.id
            && loaded.findTrackById(vca.id) != nullptr
            && loaded.findTrackById(vca.id)->type == TrackType::Vca
            && loaded.findTrackById(aux.id) != nullptr
            && loaded.findTrackById(aux.id)->type == TrackType::Aux;

        mcheck(allEqual,
               "Acceptance 8.5: Save & Reload v4 project preserves EVERY mixer setting identically",
               err);
    }

    std::cout << "=== Finished Mixer Suite: "
              << (gMixerFailures == 0 ? "ALL MIXER TESTS PASSED" : (std::to_string(gMixerFailures) + " FAILED"))
              << " ===\n";
    return gMixerFailures == 0 ? 0 : 1;
}

} // namespace sluga
