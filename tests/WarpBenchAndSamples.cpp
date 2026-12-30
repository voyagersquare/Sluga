#include "WarpBenchAndSamples.h"

#include "warp/BeatsEngine.h"
#include "warp/ClipWarpPlayer.h"
#include "warp/IStretchEngine.h"
#include "warp/StretchCache.h"
#include "warp/TempoMap.h"
#include "warp/TransientAnalyzer.h"
#include "warp/WarpMap.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <sstream>

namespace sluga
{

namespace
{

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 6.28318530717958647692;

// Deterministic SplitMix64 noise helper for repeatable synthesized test stems
struct FastRng
{
    uint64_t state = 0x51a9a2026ULL;

    double nextUniform() noexcept
    {
        uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        z ^= (z >> 31);
        return static_cast<double>(z >> 11) * (1.0 / 9007199254740992.0);
    }

    float nextBipolar() noexcept { return static_cast<float>(nextUniform() * 2.0 - 1.0); }
};

struct SimpleBiquad
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0;
    double a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;

    void setBandpass(double sr, double freqHz, double q) noexcept
    {
        const double w0 = kTwoPi * std::clamp(freqHz, 30.0, sr * 0.45) / sr;
        const double cs = std::cos(w0);
        const double sn = std::sin(w0);
        const double alpha = sn / (2.0 * std::max(0.2, q));
        const double a0 = 1.0 + alpha;
        b0 = alpha / a0;
        b1 = 0.0;
        b2 = -alpha / a0;
        a1 = (-2.0 * cs) / a0;
        a2 = (1.0 - alpha) / a0;
    }

    void setLowpass(double sr, double freqHz, double q = 0.707) noexcept
    {
        const double w0 = kTwoPi * std::clamp(freqHz, 30.0, sr * 0.45) / sr;
        const double cs = std::cos(w0);
        const double sn = std::sin(w0);
        const double alpha = sn / (2.0 * std::max(0.2, q));
        const double a0 = 1.0 + alpha;
        b0 = (0.5 * (1.0 - cs)) / a0;
        b1 = (1.0 - cs) / a0;
        b2 = (0.5 * (1.0 - cs)) / a0;
        a1 = (-2.0 * cs) / a0;
        a2 = (1.0 - alpha) / a0;
    }

    float process(float x) noexcept
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return static_cast<float>(y);
    }
};

float midiToHz(double midiNote) noexcept
{
    return static_cast<float>(440.0 * std::pow(2.0, (midiNote - 69.0) / 12.0));
}

// 1. Drums: punchy 120 BPM 2-bar stereo groove with sharp transients (kick, snare, hats, room)
juce::AudioBuffer<float> synthesizeDrumsStem(double sr, double seconds)
{
    const int n = static_cast<int>(std::llround(sr * seconds));
    juce::AudioBuffer<float> buf(2, n);
    buf.clear();
    float* L = buf.getWritePointer(0);
    float* R = buf.getWritePointer(1);

    FastRng rng { 0x111122223333ULL };
    const double stepSec = 60.0 / 120.0 / 4.0; // 16th note at 120 BPM = 0.125 s
    const int totalSteps = static_cast<int>(std::floor(seconds / stepSec));

    for (int step = 0; step < totalSteps; ++step)
    {
        const int s16 = step % 16;
        const int start = static_cast<int>(std::llround(step * stepSec * sr));

        // Kick on 0, 6, 8, 10 (syncopated groove)
        if (s16 == 0 || s16 == 6 || s16 == 8 || s16 == 10)
        {
            const int len = std::min(n - start, static_cast<int>(sr * 0.24));
            double ph = 0.0;
            for (int i = 0; i < len; ++i)
            {
                const double t = static_cast<double>(i) / sr;
                const double f = 48.0 + 135.0 * std::exp(-t * 42.0);
                ph += kTwoPi * f / sr;
                const float env = static_cast<float>(std::exp(-t * 11.5));
                const float click = static_cast<float>(std::exp(-t * 550.0)) * 0.55f;
                const float v = (static_cast<float>(std::sin(ph)) * env + click) * 0.72f;
                L[start + i] += v;
                R[start + i] += v;
            }
        }

        // Snare on 4, 12 + ghost on 15
        if (s16 == 4 || s16 == 12 || s16 == 15)
        {
            const float amp = (s16 == 15) ? 0.28f : 0.65f;
            const int len = std::min(n - start, static_cast<int>(sr * 0.19));
            SimpleBiquad bpL, bpR;
            bpL.setBandpass(sr, 2600.0, 1.2);
            bpR.setBandpass(sr, 2900.0, 1.2);
            for (int i = 0; i < len; ++i)
            {
                const double t = static_cast<double>(i) / sr;
                const float body = static_cast<float>(std::sin(kTwoPi * 192.0 * t) * std::exp(-t * 28.0)) * 0.55f;
                const float nEnv = static_cast<float>(std::exp(-t * 18.0));
                const float wireL = bpL.process(rng.nextBipolar()) * nEnv * 1.15f;
                const float wireR = bpR.process(rng.nextBipolar()) * nEnv * 1.15f;
                L[start + i] += (body + wireL) * amp;
                R[start + i] += (body + wireR) * amp;
            }
        }

        // Hi-Hat on every 16th (open accent on 14)
        {
            const bool openHat = (s16 == 14);
            const float amp = (s16 % 2 == 0) ? 0.24f : 0.14f;
            const int len = std::min(n - start, static_cast<int>(sr * (openHat ? 0.18 : 0.055)));
            SimpleBiquad hp;
            hp.setBandpass(sr, 8200.0, 1.1);
            for (int i = 0; i < len; ++i)
            {
                const double t = static_cast<double>(i) / sr;
                const float env = static_cast<float>(std::exp(-t * (openHat ? 14.0 : 62.0)));
                const float hat = hp.process(rng.nextBipolar()) * env * amp;
                L[start + i] += hat * 1.12f;
                R[start + i] += hat * 0.88f;
            }
        }
    }

    // Soft peak safety
    for (int ch = 0; ch < 2; ++ch)
    {
        float* p = buf.getWritePointer(ch);
        for (int i = 0; i < n; ++i)
            p[i] = std::tanh(p[i] * 0.92f);
    }
    return buf;
}

// 2. Vocal: monophonic formant-sculpted voice melody with vibrato, moving vowels & consonant attacks
juce::AudioBuffer<float> synthesizeVocalStem(double sr, double seconds)
{
    const int n = static_cast<int>(std::llround(sr * seconds));
    juce::AudioBuffer<float> buf(2, n);
    buf.clear();
    float* L = buf.getWritePointer(0);
    float* R = buf.getWritePointer(1);

    struct PhraseNote { double startSec; double durSec; double midi; double f1; double f2; double f3; };
    const std::array<PhraseNote, 6> phrase {{
        { 0.05, 0.62, 60.0, 730.0, 1090.0, 2440.0 }, // C4 /a/
        { 0.72, 0.56, 63.0, 530.0, 1840.0, 2480.0 }, // Eb4 /e/
        { 1.32, 0.62, 67.0, 270.0, 2290.0, 3010.0 }, // G4 /i/
        { 2.02, 0.64, 65.0, 570.0,  840.0, 2410.0 }, // F4 /o/
        { 2.72, 0.54, 63.0, 730.0, 1090.0, 2440.0 }, // Eb4 /a/
        { 3.30, 0.62, 60.0, 440.0, 1020.0, 2240.0 }  // C4 /u/
    }};

    FastRng rng { 0x444455556666ULL };
    SimpleBiquad form1, form2, form3, breathBp;
    breathBp.setBandpass(sr, 4200.0, 1.8);
    double phase = 0.0;
    double curF0 = midiToHz(60.0);

    for (const auto& note : phrase)
    {
        const int s0 = std::clamp(static_cast<int>(std::llround(note.startSec * sr)), 0, n);
        const int len = std::min(n - s0, static_cast<int>(std::llround(note.durSec * sr)));
        const double targetF0 = midiToHz(note.midi);
        form1.setBandpass(sr, note.f1, 6.5);
        form2.setBandpass(sr, note.f2, 8.5);
        form3.setBandpass(sr, note.f3, 10.0);

        for (int i = 0; i < len; ++i)
        {
            const double t = static_cast<double>(i) / sr;
            curF0 += (targetF0 - curF0) * (1.0 - std::exp(-1.0 / (0.018 * sr)));
            const double vibDepth = std::min(1.0, t / 0.16) * 0.012; // gentle 1.2% vibrato
            const double instF0 = curF0 * (1.0 + vibDepth * std::sin(kTwoPi * 5.4 * t));
            phase += instF0 / sr;
            if (phase >= 1.0)
                phase -= std::floor(phase);

            // Band-limited saw-like glottal excitation (sum of first 16 harmonics)
            float glottal = 0.0f;
            const int maxH = std::min(18, static_cast<int>((sr * 0.42) / std::max(50.0, instF0)));
            for (int h = 1; h <= maxH; ++h)
            {
                const float roll = 1.0f / std::pow(static_cast<float>(h), 1.12f);
                glottal += roll * static_cast<float>(std::sin(kTwoPi * static_cast<double>(h) * phase));
            }
            glottal *= 0.42f;

            // Subtle consonant aspiration at onset + vocal breath
            const float cons = breathBp.process(rng.nextBipolar())
                             * (0.06f + 0.35f * static_cast<float>(std::exp(-t * 48.0)));
            const float exc = glottal + cons;

            const float voiced = form1.process(exc) * 2.1f
                               + form2.process(exc) * 1.4f
                               + form3.process(exc) * 0.65f;

            const float attack = std::min(1.0f, static_cast<float>(t / 0.030));
            const float relStart = static_cast<float>(note.durSec - 0.065);
            const float release = (t > relStart)
                ? std::clamp(static_cast<float>((note.durSec - t) / 0.065), 0.0f, 1.0f)
                : 1.0f;
            const float v = std::tanh(voiced * attack * release * 0.68f);

            // Subtle stereo vocal presence (slightly wider on high formants)
            L[s0 + i] += v * 0.96f;
            R[s0 + i] += v * 0.96f;
        }
    }
    return buf;
}

// 3. Bass: warm monophonic electric/sub bassline with harmonics & fingered attack
juce::AudioBuffer<float> synthesizeBassStem(double sr, double seconds)
{
    const int n = static_cast<int>(std::llround(sr * seconds));
    juce::AudioBuffer<float> buf(2, n);
    buf.clear();
    float* L = buf.getWritePointer(0);
    float* R = buf.getWritePointer(1);

    struct BassNote { double startSec; double durSec; double midi; };
    const std::array<BassNote, 8> notes {{
        { 0.00, 0.48, 36.0 }, // C2 (65.4 Hz)
        { 0.50, 0.46, 36.0 },
        { 1.00, 0.48, 39.0 }, // Eb2
        { 1.50, 0.48, 43.0 }, // G2
        { 2.00, 0.48, 44.0 }, // Ab2
        { 2.50, 0.46, 41.0 }, // F2
        { 3.00, 0.48, 43.0 }, // G2
        { 3.50, 0.48, 38.0 }  // D2
    }};

    SimpleBiquad lpf;
    double ph = 0.0;
    for (const auto& note : notes)
    {
        const int s0 = std::clamp(static_cast<int>(std::llround(note.startSec * sr)), 0, n);
        const int len = std::min(n - s0, static_cast<int>(std::llround(note.durSec * sr)));
        const double f0 = midiToHz(note.midi);

        for (int i = 0; i < len; ++i)
        {
            const double t = static_cast<double>(i) / sr;
            ph += kTwoPi * f0 / sr;
            const float raw = 0.72f * static_cast<float>(std::sin(ph))
                            + 0.34f * static_cast<float>(std::sin(2.0 * ph))
                            + 0.16f * static_cast<float>(std::sin(3.0 * ph))
                            + 0.08f * static_cast<float>(std::sin(4.0 * ph));
            const double cutoff = 280.0 + 1100.0 * std::exp(-t * 14.0);
            lpf.setLowpass(sr, cutoff, 0.85);
            const float env = std::min(1.0f, static_cast<float>(t / 0.008))
                            * static_cast<float>(std::exp(-t * 2.2))
                            * ((t > note.durSec - 0.03)
                                   ? std::clamp(static_cast<float>((note.durSec - t) / 0.03), 0.0f, 1.0f)
                                   : 1.0f);
            const float v = std::tanh(lpf.process(raw) * env * 0.88f);
            L[s0 + i] += v;
            R[s0 + i] += v;
        }
    }
    return buf;
}

// 4. Piano: polyphonic stereo chord progression with hammer transient & rich partials
juce::AudioBuffer<float> synthesizePianoStem(double sr, double seconds)
{
    const int n = static_cast<int>(std::llround(sr * seconds));
    juce::AudioBuffer<float> buf(2, n);
    buf.clear();
    float* L = buf.getWritePointer(0);
    float* R = buf.getWritePointer(1);

    struct Chord { double startSec; double durSec; std::array<int, 4> notes; };
    const std::array<Chord, 4> chords {{
        { 0.00, 0.98, { 48, 55, 63, 70 } }, // Cm7
        { 1.00, 0.98, { 44, 51, 60, 67 } }, // Abmaj7
        { 2.00, 0.98, { 41, 48, 56, 63 } }, // Fm7
        { 3.00, 0.98, { 43, 50, 59, 65 } }  // G7
    }};

    for (const auto& ch : chords)
    {
        const int s0 = std::clamp(static_cast<int>(std::llround(ch.startSec * sr)), 0, n);
        const int len = std::min(n - s0, static_cast<int>(std::llround(ch.durSec * sr)));

        for (size_t ni = 0; ni < ch.notes.size(); ++ni)
        {
            const double f0 = midiToHz(ch.notes[ni]);
            // Natural piano stereo spread (lower strings left, higher strings right)
            const float pan = std::clamp(static_cast<float>(ch.notes[ni] - 40) / 36.0f, 0.15f, 0.85f);
            const float gL = std::cos(pan * static_cast<float>(kPi * 0.5));
            const float gR = std::sin(pan * static_cast<float>(kPi * 0.5));

            for (int i = 0; i < len; ++i)
            {
                const double t = static_cast<double>(i) / sr;
                const float atk = std::min(1.0f, static_cast<float>(t / 0.004));
                const float rel = (t > ch.durSec - 0.05)
                    ? std::clamp(static_cast<float>((ch.durSec - t) / 0.05), 0.0f, 1.0f)
                    : 1.0f;
                float s = 0.0f;
                // 6 partials with gentle string inharmonicity & faster upper-partial decay
                for (int h = 1; h <= 6; ++h)
                {
                    const double B = 0.00025;
                    const double fh = f0 * static_cast<double>(h) * std::sqrt(1.0 + B * h * h);
                    const float hAmp = (1.0f / std::pow(static_cast<float>(h), 1.35f))
                                     * static_cast<float>(std::exp(-t * (1.8 + 1.4 * h)));
                    s += hAmp * static_cast<float>(std::sin(kTwoPi * fh * t));
                }
                const float v = s * atk * rel * 0.28f;
                L[s0 + i] += v * gL;
                R[s0 + i] += v * gR;
            }
        }
    }
    return buf;
}

// 5. Full Mix: balanced stereo mix combining drums + bass + piano + vocal + stereo width
juce::AudioBuffer<float> synthesizeFullMixStem(const juce::AudioBuffer<float>& drums,
                                               const juce::AudioBuffer<float>& vocal,
                                               const juce::AudioBuffer<float>& bass,
                                               const juce::AudioBuffer<float>& piano)
{
    const int n = drums.getNumSamples();
    juce::AudioBuffer<float> mix(2, n);
    mix.clear();
    for (int ch = 0; ch < 2; ++ch)
    {
        mix.addFrom(ch, 0, drums, ch, 0, n, 0.42f);
        mix.addFrom(ch, 0, bass,  ch, 0, n, 0.34f);
        mix.addFrom(ch, 0, piano, ch, 0, n, 0.36f);
        mix.addFrom(ch, 0, vocal, ch, 0, n, 0.40f);
    }
    // Gentle master glue limiting below -1 dBFS
    float peak = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
    {
        const float* p = mix.getReadPointer(ch);
        for (int i = 0; i < n; ++i)
            peak = std::max(peak, std::abs(p[i]));
    }
    if (peak > 0.85f)
        mix.applyGain(0.85f / peak);
    return mix;
}

bool write24BitWav(const juce::File& file, const juce::AudioBuffer<float>& buf, double sr)
{
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    auto out = file.createOutputStream();
    if (!out || !out->openedOk())
        return false;
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> base(out.release());
    auto writer = wav.createWriterFor(
        base,
        juce::AudioFormatWriterOptions()
            .withSampleRate(sr)
            .withNumChannels(buf.getNumChannels())
            .withBitsPerSample(24));
    if (!writer)
        return false;
    return writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

void measurePeakAndRmsDb(const juce::AudioBuffer<float>& buf, double& peakDbOut, double& rmsDbOut)
{
    double peak = 0.0;
    double sq = 0.0;
    int64_t count = 0;
    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
    {
        const float* p = buf.getReadPointer(ch);
        for (int i = 0; i < buf.getNumSamples(); ++i)
        {
            const double v = std::abs(static_cast<double>(p[i]));
            peak = std::max(peak, v);
            sq += v * v;
            ++count;
        }
    }
    peakDbOut = (peak > 1e-9) ? (20.0 * std::log10(peak)) : -120.0;
    const double rms = (count > 0) ? std::sqrt(sq / static_cast<double>(count)) : 0.0;
    rmsDbOut = (rms > 1e-9) ? (20.0 * std::log10(rms)) : -120.0;
}

juce::AudioBuffer<float> renderOfflineStretch(const juce::AudioBuffer<float>& src,
                                              double sr,
                                              WarpMode mode,
                                              double timeRatio,
                                              double pitchSemitones,
                                              const std::vector<int64_t>& transients)
{
    WarpParameters wp;
    wp.mode = mode;
    wp.resolvedAutoMode = mode;
    wp.pitchSemitones = pitchSemitones;
    wp.beatsPreserve = BeatsPreserve::Transients;
    wp.beatsLoopMode = BeatsLoopMode::BackAndForth;
    wp.beatsEnvelope = 100.0f;
    wp.tonesGrainSizeMs = 30.0f;
    wp.textureGrainSizeMs = 65.0f;
    wp.textureFluctuation = 20.0f;
    wp.formantsPercent = 100.0f;
    wp.formantEnvelope = 128.0f;

    auto engine = createStretchEngine(mode);
    engine->prepare(sr, 512, 2, StretchQualityMode::HighQualityOffline);
    applyWarpParameters(*engine, wp, 120.0);
    if (mode == WarpMode::Beats)
    {
        auto& beats = static_cast<BeatsEngine&>(*engine);
        if (!transients.empty())
            beats.setTransientMarkers(transients);
    }

    engine->setTimeRatio(timeRatio);
    engine->setPitchSemitones(pitchSemitones);

    const int srcLen = src.getNumSamples();
    const int expectedOut = std::max(1, static_cast<int>(std::llround(static_cast<double>(srcLen) * timeRatio)));
    juce::AudioBuffer<float> out(2, expectedOut);
    out.clear();

    constexpr int kChunk = 512;
    std::vector<float> tmpL(kChunk, 0.0f);
    std::vector<float> tmpR(kChunk, 0.0f);
    int inCursor = 0;
    int outCursor = 0;

    while (inCursor < srcLen && outCursor < expectedOut)
    {
        const int inCount = std::min(kChunk, srcLen - inCursor);
        const float* inPtrs[2] = { src.getReadPointer(0) + inCursor, src.getReadPointer(1) + inCursor };
        int consumed = 0;
        const int maxOut = std::min(kChunk, expectedOut - outCursor);
        float* outPtrs[2] = { tmpL.data(), tmpR.data() };
        const int got = engine->process(inPtrs, inCount, outPtrs, maxOut, &consumed);
        if (got > 0)
        {
            out.copyFrom(0, outCursor, tmpL.data(), got);
            out.copyFrom(1, outCursor, tmpR.data(), got);
            outCursor += got;
        }
        inCursor += consumed;
        if (consumed == 0 && got == 0)
            break;
    }

    int flushGuard = 0;
    while (outCursor < expectedOut && flushGuard < 2048)
    {
        ++flushGuard;
        const int maxOut = std::min(kChunk, expectedOut - outCursor);
        float* outPtrs[2] = { tmpL.data(), tmpR.data() };
        const int got = engine->flush(outPtrs, maxOut);
        if (got <= 0)
            break;
        out.copyFrom(0, outCursor, tmpL.data(), got);
        out.copyFrom(1, outCursor, tmpR.data(), got);
        outCursor += got;
    }

    return out;
}

ModeBenchmarkRow benchmark16Clips(const std::string& label,
                                  const std::vector<WarpMode>& clipModes,
                                  const std::shared_ptr<const juce::AudioBuffer<float>>& sourceBuf,
                                  const std::vector<int64_t>& transients,
                                  bool usePrewarmedHqCache)
{
    constexpr int kNumClips = 16;
    constexpr double kSr = 48000.0;
    constexpr int kBlockSize = 128;
    constexpr int kWarmupBlocks = 64;
    constexpr int kMeasuredBlocks = 400; // ~1.067 s of audio per mode across 16 stereo clips

    TempoMap tempoMap;
    tempoMap.setConstantBpm(140.0); // Stretched vs 120 BPM source (~0.857x active stretch)

    std::vector<std::unique_ptr<ClipWarpPlayer>> players;
    players.reserve(kNumClips);

    // Pre-render one shared dry HQ buffer if benchmarking HQ-cached playback
    std::shared_ptr<const juce::AudioBuffer<float>> sharedHqBuf;
    if (usePrewarmedHqCache)
    {
        ClipWarpConfig hqCfg;
        hqCfg.sourceBuffer = sourceBuf;
        hqCfg.sourceSampleRate = kSr;
        hqCfg.warpMap.initializeLinear(sourceBuf->getNumSamples(), kSr, 120.0, 0.0, true);
        hqCfg.params.mode = WarpMode::ComplexPro;
        hqCfg.params.resolvedAutoMode = WarpMode::ComplexPro;
        hqCfg.params.pitchSemitones = 2.0;
        hqCfg.tempoMode = TrackTempoMode::Timestretch;
        hqCfg.warpEnabled = true;
        hqCfg.startBeat = 0.0;
        hqCfg.lengthBeats = 8.0;
        hqCfg.loopLengthBeats = 8.0;
        hqCfg.looping = true;
        hqCfg.sourceBpm = 120.0;
        sharedHqBuf = StretchCache::renderHqBufferSync(hqCfg, tempoMap, kSr);
    }

    for (int i = 0; i < kNumClips; ++i)
    {
        auto p = std::make_unique<ClipWarpPlayer>();
        p->prepare(kSr, kBlockSize, StretchQualityMode::RealTime);

        ClipWarpConfig cfg;
        cfg.sourceBuffer = sourceBuf;
        cfg.sourceSampleRate = kSr;
        cfg.warpMap.initializeLinear(sourceBuf->getNumSamples(), kSr, 120.0, 0.0, true);
        const WarpMode m = clipModes[static_cast<size_t>(i) % clipModes.size()];
        cfg.params.mode = m;
        cfg.params.resolvedAutoMode = m;
        cfg.params.pitchSemitones = (m == WarpMode::RePitch) ? 0.0 : ((i % 3 == 0) ? 2.0 : ((i % 3 == 1) ? -2.0 : 0.0));
        cfg.params.beatsPreserve = BeatsPreserve::Transients;
        cfg.params.beatsLoopMode = BeatsLoopMode::BackAndForth;
        cfg.params.beatsEnvelope = 100.0f;
        cfg.params.tonesGrainSizeMs = 30.0f;
        cfg.params.textureGrainSizeMs = 60.0f;
        cfg.params.textureFluctuation = 25.0f;
        cfg.params.formantsPercent = 100.0f;
        cfg.tempoMode = TrackTempoMode::Timestretch;
        cfg.warpEnabled = true;
        cfg.startBeat = 0.0;
        cfg.lengthBeats = 1000.0;
        cfg.loopLengthBeats = 8.0;
        cfg.looping = true;
        cfg.sourceBpm = 120.0;
        cfg.transientSamples = transients;
        cfg.configHash = 0xCAFE0000ULL + static_cast<uint64_t>(i + 1);
        p->publishConfig(cfg);
        if (usePrewarmedHqCache && sharedHqBuf)
            p->publishHqCacheBuffer(sharedHqBuf, kSr, cfg.configHash);
        players.push_back(std::move(p));
    }

    std::array<float, kBlockSize> outL {};
    std::array<float, kBlockSize> outR {};
    const double blockSec = static_cast<double>(kBlockSize) / kSr;
    int64_t samplePos = 0;

    // Warmup so instruction caches, engine startup transients & crossfades settle
    for (int b = 0; b < kWarmupBlocks; ++b)
    {
        outL.fill(0.0f);
        outR.fill(0.0f);
        const double beat = tempoMap.secondsToBeat(static_cast<double>(samplePos) / kSr);
        for (auto& p : players)
            p->renderBlock(outL.data(), outR.data(), kBlockSize, beat, tempoMap, false);
        samplePos += kBlockSize;
    }

    std::vector<double> blockTimesMs;
    blockTimesMs.reserve(kMeasuredBlocks);
    bool allFinite = true;

    for (int b = 0; b < kMeasuredBlocks; ++b)
    {
        outL.fill(0.0f);
        outR.fill(0.0f);
        const double beat = tempoMap.secondsToBeat(static_cast<double>(samplePos) / kSr);

        const auto t0 = std::chrono::steady_clock::now();
        for (auto& p : players)
            p->renderBlock(outL.data(), outR.data(), kBlockSize, beat, tempoMap, false);
        const auto t1 = std::chrono::steady_clock::now();

        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        blockTimesMs.push_back(ms);

        for (int s = 0; s < kBlockSize; ++s)
        {
            if (!std::isfinite(outL[static_cast<size_t>(s)]) || !std::isfinite(outR[static_cast<size_t>(s)]))
                allFinite = false;
        }
        samplePos += kBlockSize;
    }

    const double sumMs = std::accumulate(blockTimesMs.begin(), blockTimesMs.end(), 0.0);
    const double meanMs = sumMs / static_cast<double>(blockTimesMs.size());
    std::sort(blockTimesMs.begin(), blockTimesMs.end());
    const double p95Ms = blockTimesMs[static_cast<size_t>(0.95 * static_cast<double>(blockTimesMs.size() - 1))];
    const double budgetMs = blockSec * 1000.0;

    ModeBenchmarkRow row;
    row.modeName = label;
    row.numStereoClips = kNumClips;
    row.sampleRate = kSr;
    row.blockSize = kBlockSize;
    row.budgetMs = budgetMs;
    row.meanBlockMs = meanMs;
    row.p95BlockMs = p95Ms;
    row.cpuPercentSingleCore = (meanMs / budgetMs) * 100.0;
    row.realtimeSpeedFactor = (meanMs > 1e-9) ? (budgetMs / meanMs) : 0.0;
    row.allFinite = allFinite;
    return row;
}

} // namespace

std::string detectHostCpuModel()
{
#if JUCE_LINUX
    std::ifstream cpuinfo("/proc/cpuinfo");
    std::string line;
    while (std::getline(cpuinfo, line))
    {
        if (line.rfind("model name", 0) == 0)
        {
            const auto pos = line.find(':');
            if (pos != std::string::npos)
            {
                std::string model = line.substr(pos + 1);
                const auto first = model.find_first_not_of(" \t");
                if (first != std::string::npos)
                    return model.substr(first);
            }
        }
    }
#endif
    const auto juceModel = juce::SystemStats::getCpuModel().trim();
    if (juceModel.isNotEmpty())
        return juceModel.toStdString();
    const auto juceVendor = juce::SystemStats::getCpuVendor().trim();
    return juceVendor.isNotEmpty() ? juceVendor.toStdString() : "Unknown x64 CPU";
}

BenchmarkReport runWarpCpuBenchmark(bool printStdout)
{
    BenchmarkReport report;
    report.cpuModel = detectHostCpuModel();
    report.logicalCores = std::max(1, juce::SystemStats::getNumCpus());
    report.cpuSpeedMhz = juce::SystemStats::getCpuSpeedInMegahertz();

    constexpr double kSr = 48000.0;
    auto drums = synthesizeDrumsStem(kSr, 4.0);
    auto vocal = synthesizeVocalStem(kSr, 4.0);
    auto bass = synthesizeBassStem(kSr, 4.0);
    auto piano = synthesizePianoStem(kSr, 4.0);
    auto mix = std::make_shared<const juce::AudioBuffer<float>>(synthesizeFullMixStem(drums, vocal, bass, piano));

    TransientAnalyzerConfig acfg;
    acfg.sensitivity = 55.0f;
    const auto analysis = TransientAnalyzer::analyze(*mix, kSr, acfg);
    std::vector<int64_t> transients;
    transients.reserve(analysis.transients.size());
    for (const auto& t : analysis.transients)
        transients.push_back(t.samplePosition);

    report.rows.push_back(benchmark16Clips("RePitch (RT)", { WarpMode::RePitch }, mix, transients, false));
    report.rows.push_back(benchmark16Clips("Beats (RT)", { WarpMode::Beats }, mix, transients, false));
    report.rows.push_back(benchmark16Clips("Tones (RT)", { WarpMode::Tones }, mix, transients, false));
    report.rows.push_back(benchmark16Clips("Texture (RT)", { WarpMode::Texture }, mix, transients, false));
    report.rows.push_back(benchmark16Clips("Complex R3 (RT)", { WarpMode::Complex }, mix, transients, false));
    report.rows.push_back(benchmark16Clips("ComplexPro R3 (RT)", { WarpMode::ComplexPro }, mix, transients, false));
    report.rows.push_back(benchmark16Clips(
        "Mixed Session (16 RT)",
        {
            WarpMode::Beats, WarpMode::Beats, WarpMode::Beats, WarpMode::Beats,
            WarpMode::Tones, WarpMode::Tones, WarpMode::Tones, WarpMode::Tones,
            WarpMode::Texture, WarpMode::Texture, WarpMode::RePitch, WarpMode::RePitch,
            WarpMode::Complex, WarpMode::Complex, WarpMode::ComplexPro, WarpMode::ComplexPro
        },
        mix, transients, false));
    report.rows.push_back(benchmark16Clips("HQ StretchCache (16 Cached)", { WarpMode::ComplexPro }, mix, transients, true));

    if (printStdout)
    {
        std::cout << "\n=== Sluga DAW Warp CPU Benchmark (16 Stereo Clips @ 48 kHz / 128-sample Buffer) ===\n";
        std::cout << "Host CPU     : " << report.cpuModel << "\n";
        std::cout << "Logical CPUs : " << report.logicalCores;
        if (report.cpuSpeedMhz > 0)
            std::cout << " (" << report.cpuSpeedMhz << " MHz)";
        std::cout << "\nRT Budget    : 2.667 ms / block (single audio thread, 16 stereo clips @ 120->140 BPM)\n\n";

        std::cout << std::left << std::setw(28) << "Mode (16 stereo clips)"
                  << std::right << std::setw(12) << "Mean (ms)"
                  << std::setw(12) << "P95 (ms)"
                  << std::setw(14) << "1-Core CPU %"
                  << std::setw(12) << "Headroom"
                  << "\n";
        std::cout << std::string(78, '-') << "\n";

        for (const auto& r : report.rows)
        {
            std::cout << std::left << std::setw(28) << r.modeName
                      << std::right << std::fixed << std::setprecision(3)
                      << std::setw(12) << r.meanBlockMs
                      << std::setw(12) << r.p95BlockMs
                      << std::setprecision(1) << std::setw(13) << r.cpuPercentSingleCore << "%"
                      << std::setprecision(2) << std::setw(10) << r.realtimeSpeedFactor << "x\n";
        }
        std::cout << "\n";
    }

    return report;
}

bool generateWarpEvalSamples(const juce::File& outputDir, bool quickMode, bool printStdout)
{
    if (outputDir == juce::File())
        return false;
    if (!outputDir.isDirectory() && outputDir.createDirectory().failed())
        return false;

    constexpr double kSr = 48000.0;
    const double stemSeconds = quickMode ? 1.0 : 4.0;

    const auto drums = synthesizeDrumsStem(kSr, stemSeconds);
    const auto vocal = synthesizeVocalStem(kSr, stemSeconds);
    const auto bass = synthesizeBassStem(kSr, stemSeconds);
    const auto piano = synthesizePianoStem(kSr, stemSeconds);
    const auto fullMix = synthesizeFullMixStem(drums, vocal, bass, piano);

    struct MaterialSpec
    {
        std::string name;
        const juce::AudioBuffer<float>* buffer;
        WarpMode mode;
    };

    const std::vector<MaterialSpec> materials = {
        { "drums",    &drums,   WarpMode::Beats },
        { "vocal",    &vocal,   WarpMode::ComplexPro },
        { "bass",     &bass,    WarpMode::Tones },
        { "piano",    &piano,   WarpMode::Complex },
        { "full_mix", &fullMix, WarpMode::ComplexPro }
    };

    const std::vector<double> ratios = quickMode
        ? std::vector<double> { 0.5, 2.0 }
        : std::vector<double> { 0.5, 0.8, 1.25, 2.0 };
    const std::vector<double> pitches = quickMode
        ? std::vector<double> { -12.0, 12.0 }
        : std::vector<double> { -12.0, -3.0, 3.0, 12.0 };

    juce::Array<juce::var> manifestEntries;
    int totalWritten = 0;

    for (const auto& mat : materials)
    {
        const juce::File matDir = outputDir.getChildFile(mat.name);
        if (!matDir.isDirectory() && matDir.createDirectory().failed())
            return false;

        // Analyze transients for Beats mode
        std::vector<int64_t> transients;
        if (mat.mode == WarpMode::Beats)
        {
            TransientAnalyzerConfig acfg;
            acfg.sensitivity = 55.0f;
            const auto summary = TransientAnalyzer::analyze(*mat.buffer, kSr, acfg);
            for (const auto& t : summary.transients)
                transients.push_back(t.samplePosition);
        }

        // Write original dry source WAV
        const juce::File origFile = matDir.getChildFile("orig.wav");
        if (!write24BitWav(origFile, *mat.buffer, kSr))
            return false;
        ++totalWritten;

        auto modeLabel = [](WarpMode m) -> const char* {
            switch (m)
            {
                case WarpMode::Beats:      return "Beats";
                case WarpMode::Tones:      return "Tones";
                case WarpMode::Texture:    return "Texture";
                case WarpMode::RePitch:    return "Re-Pitch";
                case WarpMode::Complex:    return "Complex";
                case WarpMode::ComplexPro: return "Complex Pro";
                case WarpMode::Auto:       return "Auto";
            }
            return "Complex";
        };

        auto recordEntry = [&](const juce::String& relPath,
                               const juce::String& transform,
                               double ratio,
                               double pitchSt,
                               const juce::AudioBuffer<float>& rendered)
        {
            double peakDb = -120.0, rmsDb = -120.0;
            measurePeakAndRmsDb(rendered, peakDb, rmsDb);
            auto* obj = new juce::DynamicObject();
            obj->setProperty("file", relPath);
            obj->setProperty("material", juce::String(mat.name));
            obj->setProperty("mode", juce::String(modeLabel(mat.mode)));
            obj->setProperty("transform", transform);
            obj->setProperty("timeRatio", ratio);
            obj->setProperty("pitchSemitones", pitchSt);
            obj->setProperty("sampleRate", kSr);
            obj->setProperty("numSamples", rendered.getNumSamples());
            obj->setProperty("peakDb", peakDb);
            obj->setProperty("rmsDb", rmsDb);
            manifestEntries.add(juce::var(obj));
        };

        recordEntry(juce::String(mat.name) + "/orig.wav", "original", 1.0, 0.0, *mat.buffer);

        // Stretch variants: 0.5x, 0.8x, 1.25x, 2.0x
        for (double r : ratios)
        {
            std::ostringstream oss;
            oss << "stretch_" << std::fixed << std::setprecision(2) << r << "x.wav";
            const auto fname = oss.str();
            auto rendered = renderOfflineStretch(*mat.buffer, kSr, mat.mode, r, 0.0, transients);
            if (!write24BitWav(matDir.getChildFile(fname), rendered, kSr))
                return false;
            ++totalWritten;
            recordEntry(juce::String(mat.name) + "/" + fname, "time_stretch", r, 0.0, rendered);
        }

        // Pitch variants: -12, -3, +3, +12 semitones
        for (double st : pitches)
        {
            const juce::String sign = (st > 0.0) ? "+" : "";
            const juce::String fname = "pitch_" + sign + juce::String(static_cast<int>(std::llround(st))) + "st.wav";
            auto rendered = renderOfflineStretch(*mat.buffer, kSr, mat.mode, 1.0, st, transients);
            if (!write24BitWav(matDir.getChildFile(fname), rendered, kSr))
                return false;
            ++totalWritten;
            recordEntry(juce::String(mat.name) + "/" + fname, "pitch_shift", 1.0, st, rendered);
        }
    }

    auto* root = new juce::DynamicObject();
    root->setProperty("generator", "Sluga DAW Phase 7 Warp Evaluation Suite");
    root->setProperty("algorithmVersion", static_cast<int>(kStretchAlgorithmVersion));
    root->setProperty("sampleRate", kSr);
    root->setProperty("bitDepth", 24);
    root->setProperty("totalFiles", totalWritten);
    root->setProperty("entries", manifestEntries);

    const juce::File manifestFile = outputDir.getChildFile("manifest.json");
    if (!manifestFile.replaceWithText(juce::JSON::toString(juce::var(root), false)))
        return false;

    if (printStdout)
    {
        std::cout << "Generated " << totalWritten << " WAV evaluation files in: "
                  << outputDir.getFullPathName().toStdString() << "\n"
                  << "Manifest written to: " << manifestFile.getFullPathName().toStdString() << "\n";
    }
    return true;
}

} // namespace sluga
