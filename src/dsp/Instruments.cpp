#include "dsp/Instruments.h"

#include <algorithm>
#include <cmath>

namespace sluga
{

namespace
{
constexpr double kTwoPi = 6.28318530717958647692;
constexpr double kPi = 3.14159265358979323846;

inline float polyBlep(double t, double dt)
{
    if (t < dt)
    {
        t /= dt;
        return static_cast<float>(t + t - t * t - 1.0);
    }
    if (t > 1.0 - dt)
    {
        t = (t - 1.0) / dt;
        return static_cast<float>(t * t + t + t + 1.0);
    }
    return 0.0f;
}

inline double midiToFreq(int note)
{
    return 440.0 * std::pow(2.0, (static_cast<double>(note) - 69.0) / 12.0);
}
} // namespace

// =============================================================================
// SlugaPolySynth
// =============================================================================
void SlugaPolySynth::prepare(double sr, int /*maxBlockSize*/)
{
    sampleRate = std::max(8000.0, sr);
    reset();
}

void SlugaPolySynth::reset()
{
    lfoPhase = 0.0;
    for (auto& v : voices)
        v = Voice {};
}

void SlugaPolySynth::noteOn(int midiNote, float velocity)
{
    const int clampedNote = std::clamp(midiNote, 0, 127);
    const float clampedVel = std::clamp(velocity, 0.05f, 1.0f);

    // Retrigger existing voice for same pitch if active, else pick idle or oldest
    Voice* target = nullptr;
    for (auto& v : voices)
    {
        if (v.active && v.midiNote == clampedNote)
        {
            target = &v;
            break;
        }
    }
    if (!target)
    {
        for (auto& v : voices)
        {
            if (!v.active)
            {
                target = &v;
                break;
            }
        }
    }
    if (!target)
    {
        target = &voices[0];
        for (auto& v : voices)
            if (v.age < target->age)
                target = &v;
    }

    target->active = true;
    target->midiNote = clampedNote;
    target->velocity = clampedVel;
    target->age = ++voiceAgeCounter;
    target->ampStage = EnvStage::Attack;
    target->filtStage = EnvStage::Attack;
    target->ic1L = target->ic2L = target->ic1R = target->ic2R = 0.0f;
    // Slight phase spread for lush supersaw
    for (size_t i = 0; i < target->superPhases.size(); ++i)
        target->superPhases[i] = static_cast<double>(i) * 0.19;
}

void SlugaPolySynth::noteOff(int midiNote)
{
    for (auto& v : voices)
    {
        if (v.active && v.midiNote == midiNote && v.ampStage != EnvStage::Release)
        {
            v.ampStage = EnvStage::Release;
            v.filtStage = EnvStage::Release;
        }
    }
}

void SlugaPolySynth::allNotesOff()
{
    for (auto& v : voices)
    {
        if (v.active)
        {
            v.ampStage = EnvStage::Release;
            v.filtStage = EnvStage::Release;
        }
    }
}

float SlugaPolySynth::renderOsc(int waveType, double& phase, double inc)
{
    float out = 0.0f;
    switch (waveType)
    {
        case 0: // Sine
            out = static_cast<float>(std::sin(phase * kTwoPi));
            break;
        case 1: // PolyBLEP Saw
            out = static_cast<float>(2.0 * phase - 1.0) - polyBlep(phase, inc);
            break;
        case 2: // PolyBLEP Square
            out = (phase < 0.5 ? 1.0f : -1.0f) + polyBlep(phase, inc) - polyBlep(std::fmod(phase + 0.5, 1.0), inc);
            break;
        case 3: // Triangle
            out = static_cast<float>(4.0 * std::abs(phase - 0.5) - 1.0);
            break;
        default:
            out = static_cast<float>(2.0 * phase - 1.0) - polyBlep(phase, inc);
            break;
    }

    phase += inc;
    if (phase >= 1.0)
        phase -= 1.0;
    return out;
}

float SlugaPolySynth::renderSuperSaw(Voice& v, double baseInc, float detune, bool rightChannel)
{
    static constexpr double kDetuneOffsets[5] = { -1.0, -0.45, 0.0, 0.45, 1.0 };
    static constexpr float kLeftWeights[5]    = { 0.85f, 0.70f, 1.0f, 0.35f, 0.25f };
    static constexpr float kRightWeights[5]   = { 0.25f, 0.35f, 1.0f, 0.70f, 0.85f };

    float sum = 0.0f;
    for (size_t i = 0; i < 5; ++i)
    {
        const double ratio = 1.0 + kDetuneOffsets[i] * detune * 0.025;
        const double inc = std::clamp(baseInc * ratio, 1e-6, 0.45);
        if (!rightChannel)
        {
            double& ph = v.superPhases[i];
            const float s = static_cast<float>(2.0 * ph - 1.0) - polyBlep(ph, inc);
            sum += s * kLeftWeights[i];
            ph += inc;
            if (ph >= 1.0)
                ph -= 1.0;
        }
        else
        {
            const double ph = v.superPhases[i];
            const float s = static_cast<float>(2.0 * ph - 1.0) - polyBlep(ph, inc);
            sum += s * kRightWeights[i];
        }
    }
    return sum * 0.30f;
}

void SlugaPolySynth::process(juce::AudioBuffer<float>& buffer, const DeviceState& state)
{
    if (state.bypassed)
        return;

    const int numSamples = buffer.getNumSamples();
    const int numCh = buffer.getNumChannels();
    if (numSamples <= 0 || numCh <= 0)
        return;

    const int osc1Wave = std::clamp(static_cast<int>(std::round(state.getParam("osc1Wave", 1.0f))), 0, 4);
    const int osc2Wave = std::clamp(static_cast<int>(std::round(state.getParam("osc2Wave", 2.0f))), 0, 3);
    const float oscMix = std::clamp(state.getParam("oscMix", 0.35f), 0.0f, 1.0f);
    const float detune = std::clamp(state.getParam("detune", 0.14f), 0.0f, 1.0f);
    const float subLevel = std::clamp(state.getParam("subLevel", 0.25f), 0.0f, 1.0f);

    const float baseCutoff = std::clamp(state.getParam("cutoff", 3200.0f), 80.0f, 18000.0f);
    const float resonance = std::clamp(state.getParam("resonance", 0.22f), 0.0f, 0.92f);
    const float filterEnvAmt = std::clamp(state.getParam("filterEnv", 0.35f), 0.0f, 1.0f);

    const float attackSec = std::clamp(state.getParam("attack", 0.012f), 0.002f, 3.0f);
    const float decaySec = std::clamp(state.getParam("decay", 0.28f), 0.01f, 4.0f);
    const float sustainLvl = std::clamp(state.getParam("sustain", 0.65f), 0.0f, 1.0f);
    const float releaseSec = std::clamp(state.getParam("release", 0.32f), 0.01f, 5.0f);

    const float lfoRate = std::clamp(state.getParam("lfoRate", 2.2f), 0.05f, 18.0f);
    const float lfoDepth = std::clamp(state.getParam("lfoDepth", 0.08f), 0.0f, 1.0f);
    const float masterGain = std::clamp(state.getParam("gain", 0.72f), 0.0f, 1.5f) * 0.26f;

    const float attackStep = 1.0f / static_cast<float>(attackSec * sampleRate);
    const float decayCoeff = std::exp(-4.5f / static_cast<float>(decaySec * sampleRate));
    const float releaseCoeff = std::exp(-4.5f / static_cast<float>(releaseSec * sampleRate));
    const float filtDecayCoeff = std::exp(-5.0f / static_cast<float>(std::max(0.03f, decaySec * 0.75f) * sampleRate));
    const double lfoInc = lfoRate / sampleRate;
    const float kRes = 2.0f - 1.88f * resonance;

    float* outL = buffer.getWritePointer(0);
    float* outR = numCh > 1 ? buffer.getWritePointer(1) : outL;

    auto advanceEnv = [&](EnvStage& stage, float& env, float sustain, float dCoeff) {
        switch (stage)
        {
            case EnvStage::Attack:
                env += attackStep;
                if (env >= 1.0f)
                {
                    env = 1.0f;
                    stage = EnvStage::Decay;
                }
                break;
            case EnvStage::Decay:
                env = sustain + (env - sustain) * dCoeff;
                if (std::abs(env - sustain) < 1e-4f)
                {
                    env = sustain;
                    stage = EnvStage::Sustain;
                }
                break;
            case EnvStage::Sustain:
                env = sustain;
                break;
            case EnvStage::Release:
                env *= releaseCoeff;
                if (env < 1e-4f)
                {
                    env = 0.0f;
                    stage = EnvStage::Idle;
                }
                break;
            case EnvStage::Idle:
                env = 0.0f;
                break;
        }
    };

    for (int s = 0; s < numSamples; ++s)
    {
        const float lfoVal = static_cast<float>(std::sin(lfoPhase * kTwoPi));
        lfoPhase += lfoInc;
        if (lfoPhase >= 1.0)
            lfoPhase -= 1.0;

        float mixL = 0.0f;
        float mixR = 0.0f;

        for (auto& v : voices)
        {
            if (!v.active)
                continue;

            advanceEnv(v.ampStage, v.ampEnv, sustainLvl, decayCoeff);
            advanceEnv(v.filtStage, v.filtEnv, 0.0f, filtDecayCoeff);

            if (v.ampStage == EnvStage::Idle)
            {
                v.active = false;
                continue;
            }

            const double freq = midiToFreq(v.midiNote);
            const double inc1 = std::clamp(freq / sampleRate, 1e-6, 0.45);
            const double inc2 = std::clamp((freq * (1.0 + detune * 0.012)) / sampleRate, 1e-6, 0.45);
            const double subInc = std::clamp((freq * 0.5) / sampleRate, 1e-6, 0.45);

            float sigL = 0.0f;
            float sigR = 0.0f;
            if (osc1Wave == 4)
            {
                sigL = renderSuperSaw(v, inc1, detune, false);
                sigR = renderSuperSaw(v, inc1, detune, true);
            }
            else
            {
                const float o1 = renderOsc(osc1Wave, v.phase1, inc1);
                sigL = o1;
                sigR = o1;
            }

            const float o2 = renderOsc(osc2Wave, v.phase2, inc2);
            const float sub = static_cast<float>(std::sin(v.subPhase * kTwoPi)) * subLevel;
            v.subPhase += subInc;
            if (v.subPhase >= 1.0)
                v.subPhase -= 1.0;

            sigL = sigL * (1.0f - oscMix * 0.5f) + o2 * (oscMix * 0.65f) + sub * 0.55f;
            sigR = sigR * (1.0f - oscMix * 0.5f) + o2 * (oscMix * 0.65f) + sub * 0.55f;

            // TPT 2-pole SVF lowpass
            const float envMod = v.filtEnv * filterEnvAmt * 6500.0f;
            const float lfoMod = lfoVal * lfoDepth * baseCutoff * 0.45f;
            const float fc = std::clamp(baseCutoff + envMod + lfoMod + (v.velocity - 0.5f) * 900.0f,
                                        60.0f, static_cast<float>(sampleRate * 0.42));
            const float g = std::tan(static_cast<float>(kPi) * fc / static_cast<float>(sampleRate));
            const float a1 = 1.0f / (1.0f + g * (g + kRes));
            const float a2 = g * a1;
            const float a3 = g * a2;

            // Left filter
            const float v3L = sigL - v.ic2L;
            const float v1L = a1 * v.ic1L + a2 * v3L;
            const float v2L = v.ic2L + a2 * v.ic1L + a3 * v3L;
            v.ic1L = 2.0f * v1L - v.ic1L;
            v.ic2L = 2.0f * v2L - v.ic2L;

            // Right filter
            const float v3R = sigR - v.ic2R;
            const float v1R = a1 * v.ic1R + a2 * v3R;
            const float v2R = v.ic2R + a2 * v.ic1R + a3 * v3R;
            v.ic1R = 2.0f * v1R - v.ic1R;
            v.ic2R = 2.0f * v2R - v.ic2R;

            const float amp = v.ampEnv * v.velocity;
            mixL += v2L * amp;
            mixR += v2R * amp;
        }

        outL[s] += mixL * masterGain;
        if (numCh > 1)
            outR[s] += mixR * masterGain;
    }
}

const std::vector<SynthPresetInfo>& SlugaPolySynth::getFactoryPresets()
{
    static const std::vector<SynthPresetInfo> kPresets = {
        { "Warm Rhodes Pad", {
            { "osc1Wave", 4.0f }, { "osc2Wave", 3.0f }, { "oscMix", 0.50f }, { "detune", 0.28f },
            { "subLevel", 0.15f }, { "cutoff", 1650.0f }, { "resonance", 0.16f }, { "filterEnv", 0.22f },
            { "attack", 0.16f }, { "decay", 0.45f }, { "sustain", 0.78f }, { "release", 0.65f },
            { "lfoRate", 0.7f }, { "lfoDepth", 0.14f }, { "gain", 0.60f }
        }},
        { "Analog Saw Lead", {
            { "osc1Wave", 4.0f }, { "osc2Wave", 1.0f }, { "oscMix", 0.45f }, { "detune", 0.22f },
            { "subLevel", 0.20f }, { "cutoff", 4800.0f }, { "resonance", 0.32f }, { "filterEnv", 0.45f },
            { "attack", 0.008f }, { "decay", 0.22f }, { "sustain", 0.72f }, { "release", 0.24f },
            { "lfoRate", 5.2f }, { "lfoDepth", 0.06f }, { "gain", 0.72f }
        }},
        { "Deep Sub Bass", {
            { "osc1Wave", 1.0f }, { "osc2Wave", 0.0f }, { "oscMix", 0.45f }, { "detune", 0.06f },
            { "subLevel", 0.70f }, { "cutoff", 620.0f }, { "resonance", 0.28f }, { "filterEnv", 0.42f },
            { "attack", 0.005f }, { "decay", 0.24f }, { "sustain", 0.55f }, { "release", 0.14f },
            { "lfoRate", 1.0f }, { "lfoDepth", 0.02f }, { "gain", 0.80f }
        }},
        { "Fender Pluck", {
            { "osc1Wave", 3.0f }, { "osc2Wave", 1.0f }, { "oscMix", 0.35f }, { "detune", 0.08f },
            { "subLevel", 0.05f }, { "cutoff", 2600.0f }, { "resonance", 0.18f }, { "filterEnv", 0.58f },
            { "attack", 0.004f }, { "decay", 0.32f }, { "sustain", 0.22f }, { "release", 0.28f },
            { "lfoRate", 3.0f }, { "lfoDepth", 0.03f }, { "gain", 0.70f }
        }},
        { "Ambient Glass", {
            { "osc1Wave", 0.0f }, { "osc2Wave", 3.0f }, { "oscMix", 0.55f }, { "detune", 0.38f },
            { "subLevel", 0.10f }, { "cutoff", 3400.0f }, { "resonance", 0.36f }, { "filterEnv", 0.30f },
            { "attack", 0.32f }, { "decay", 0.65f }, { "sustain", 0.70f }, { "release", 1.15f },
            { "lfoRate", 0.45f }, { "lfoDepth", 0.22f }, { "gain", 0.58f }
        }},
        { "Acid 303 Bass", {
            { "osc1Wave", 1.0f }, { "osc2Wave", 2.0f }, { "oscMix", 0.25f }, { "detune", 0.02f },
            { "subLevel", 0.30f }, { "cutoff", 420.0f }, { "resonance", 0.76f }, { "filterEnv", 0.88f },
            { "attack", 0.003f }, { "decay", 0.18f }, { "sustain", 0.25f }, { "release", 0.09f },
            { "lfoRate", 2.0f }, { "lfoDepth", 0.05f }, { "gain", 0.76f }
        }}
    };
    return kPresets;
}

void SlugaPolySynth::applyPreset(DeviceState& state, int presetIndex)
{
    const auto& presets = getFactoryPresets();
    if (presets.empty())
        return;
    const int idx = std::clamp(presetIndex, 0, static_cast<int>(presets.size()) - 1);
    state.presetIndex = idx;
    for (const auto& [k, v] : presets[static_cast<size_t>(idx)].params)
        state.params[k] = v;
}

// =============================================================================
// ImpactDrumRack
// =============================================================================
void ImpactDrumRack::prepare(double sr, int /*maxBlockSize*/)
{
    sampleRate = std::max(8000.0, sr);
    reset();
}

void ImpactDrumRack::reset()
{
    for (auto& v : voices)
        v = DrumVoice {};
}

juce::StringArray ImpactDrumRack::getKitNames()
{
    return { "Studio Acoustic", "808 Sub Trap", "909 Club House", "Punchy Rock" };
}

int ImpactDrumRack::midiNoteToPad(int midiNote) const
{
    const auto& pitches = StepPattern::getRowMidiPitches();
    for (int i = 0; i < kNumPads; ++i)
        if (pitches[static_cast<size_t>(i)] == midiNote)
            return i;

    // Fallback mapping for white-key/C1..C2 triggers
    if (midiNote >= 36 && midiNote < 36 + kNumPads)
        return midiNote - 36;
    if (midiNote >= 48 && midiNote < 48 + kNumPads)
        return midiNote - 48;
    return -1;
}

void ImpactDrumRack::setCustomPadSample(int padIndex, std::shared_ptr<juce::AudioBuffer<float>> sample, double sr)
{
    if (padIndex >= 0 && padIndex < kNumPads)
    {
        customSamples[static_cast<size_t>(padIndex)].buffer = std::move(sample);
        customSamples[static_cast<size_t>(padIndex)].sourceRate = sr > 0.0 ? sr : sampleRate;
    }
}

void ImpactDrumRack::clearCustomPadSample(int padIndex)
{
    if (padIndex >= 0 && padIndex < kNumPads)
        customSamples[static_cast<size_t>(padIndex)].buffer.reset();
}

float ImpactDrumRack::nextNoise(uint32_t& state)
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return (static_cast<float>(state & 0x00ffffffu) / 8388608.0f) - 1.0f;
}

void ImpactDrumRack::noteOn(int midiNote, float velocity)
{
    const int pad = midiNoteToPad(midiNote);
    if (pad < 0)
        return;

    // Closed hat chokes Open hat
    if (pad == 3)
    {
        for (auto& v : voices)
            if (v.active && v.padIndex == 4)
                v.active = false;
    }

    auto& v = voices[static_cast<size_t>(nextVoiceCursor % static_cast<int>(voices.size()))];
    nextVoiceCursor = (nextVoiceCursor + 1) % static_cast<int>(voices.size());

    v = DrumVoice {};
    v.active = true;
    v.padIndex = pad;
    v.velocity = std::clamp(velocity, 0.1f, 1.0f);
    v.rngState = 0x9e3779b9u ^ static_cast<uint32_t>(nextVoiceCursor * 2654435761u + pad * 97u);

    const auto& custom = customSamples[static_cast<size_t>(pad)];
    if (custom.buffer != nullptr && custom.buffer->getNumSamples() > 0)
    {
        v.usingSample = true;
        v.sampleReadPos = 0.0;
        v.sampleStep = custom.sourceRate / sampleRate;
        v.totalSamples = custom.buffer->getNumSamples();
        return;
    }

    static constexpr float kDurationsSec[kNumPads] = {
        0.48f, // Kick
        0.26f, // Snare
        0.24f, // Clap
        0.09f, // Closed Hat
        0.42f, // Open Hat
        0.36f, // Low Tom
        0.10f, // Rimshot
        1.25f  // Crash
    };
    v.totalSamples = static_cast<int>(kDurationsSec[pad] * sampleRate);
}

void ImpactDrumRack::allNotesOff()
{
    for (auto& v : voices)
        v.active = false;
}

void ImpactDrumRack::process(juce::AudioBuffer<float>& buffer, const DeviceState& state)
{
    if (state.bypassed)
        return;

    const int numSamples = buffer.getNumSamples();
    const int numCh = buffer.getNumChannels();
    if (numSamples <= 0 || numCh <= 0)
        return;

    const int kit = std::clamp(static_cast<int>(std::round(state.getParam("kit", 0.0f))), 0, 3);
    const float punch = std::clamp(state.getParam("punch", 0.65f), 0.0f, 1.0f);
    const float tone = std::clamp(state.getParam("tone", 0.55f), 0.0f, 1.0f);
    const float decayScale = 0.5f + std::clamp(state.getParam("decay", 0.55f), 0.0f, 1.0f);
    const float drive = std::clamp(state.getParam("drive", 0.15f), 0.0f, 1.0f);
    const float masterGain = std::clamp(state.getParam("gain", 0.85f), 0.0f, 1.5f) * 0.65f;

    float* outL = buffer.getWritePointer(0);
    float* outR = numCh > 1 ? buffer.getWritePointer(1) : outL;

    for (int s = 0; s < numSamples; ++s)
    {
        float sumL = 0.0f;
        float sumR = 0.0f;

        for (auto& v : voices)
        {
            if (!v.active)
                continue;

            if (v.usingSample)
            {
                const auto& custom = customSamples[static_cast<size_t>(v.padIndex)];
                if (!custom.buffer || v.sampleReadPos >= custom.buffer->getNumSamples() - 1)
                {
                    v.active = false;
                    continue;
                }
                const int i0 = static_cast<int>(v.sampleReadPos);
                const float frac = static_cast<float>(v.sampleReadPos - i0);
                const float sL = custom.buffer->getSample(0, i0) * (1.0f - frac)
                               + custom.buffer->getSample(0, i0 + 1) * frac;
                const int rCh = custom.buffer->getNumChannels() > 1 ? 1 : 0;
                const float sR = custom.buffer->getSample(rCh, i0) * (1.0f - frac)
                               + custom.buffer->getSample(rCh, i0 + 1) * frac;
                sumL += sL * v.velocity;
                sumR += sR * v.velocity;
                v.sampleReadPos += v.sampleStep;
                continue;
            }

            if (v.samplePos >= v.totalSamples)
            {
                v.active = false;
                continue;
            }

            const float t = static_cast<float>(v.samplePos) / static_cast<float>(sampleRate);
            float sample = 0.0f;
            float pan = 0.0f;

            switch (v.padIndex)
            {
                case 0: // Kick
                {
                    const float baseF = (kit == 1) ? 43.0f : (kit == 2 ? 52.0f : 48.0f);
                    const float sweepF = (kit == 1) ? 140.0f : (160.0f + punch * 90.0f);
                    const float pitchDecay = (kit == 1) ? 28.0f : 42.0f;
                    const float freq = baseF + sweepF * std::exp(-t * pitchDecay);
                    v.phase1 += freq / sampleRate;
                    const float bodyDecay = (kit == 1 ? 3.2f : 7.5f) / decayScale;
                    const float amp = std::exp(-t * bodyDecay);
                    const float click = nextNoise(v.rngState) * std::exp(-t * 280.0f) * (0.28f + punch * 0.45f);
                    sample = (static_cast<float>(std::sin(v.phase1 * kTwoPi)) * amp + click) * 1.18f;
                    break;
                }
                case 1: // Snare
                {
                    const float bodyFreq = (kit == 2 ? 195.0f : 178.0f) + 60.0f * std::exp(-t * 55.0f);
                    v.phase1 += bodyFreq / sampleRate;
                    const float body = static_cast<float>(std::sin(v.phase1 * kTwoPi)) * std::exp(-t * (17.0f / decayScale));
                    const float n = nextNoise(v.rngState);
                    // Highpass-filtered crisp snare wires
                    v.hpState = 0.80f * (v.hpState + n - v.prevIn);
                    v.prevIn = n;
                    const float wires = v.hpState * std::exp(-t * (11.5f / decayScale)) * (0.65f + tone * 0.45f);
                    sample = (body * 0.78f + wires * 0.92f);
                    break;
                }
                case 2: // Hand Clap
                {
                    const float n = nextNoise(v.rngState);
                    v.lpState += 0.35f * (n - v.lpState);
                    const float bp = n - v.lpState;
                    float env = 0.0f;
                    if (t < 0.011f) env = std::exp(-t * 140.0f);
                    else if (t < 0.022f) env = std::exp(-(t - 0.011f) * 140.0f);
                    else if (t < 0.033f) env = std::exp(-(t - 0.022f) * 140.0f);
                    else env = std::exp(-(t - 0.033f) * (13.0f / decayScale));
                    sample = bp * env * 1.15f;
                    pan = 0.08f;
                    break;
                }
                case 3: // Closed Hi-Hat
                case 4: // Open Hi-Hat
                {
                    const float n = nextNoise(v.rngState);
                    v.hpState = 0.90f * (v.hpState + n - v.prevIn);
                    v.prevIn = n;
                    v.phase1 += (3110.0 + tone * 900.0) / sampleRate;
                    v.phase2 += (4780.0 + tone * 1100.0) / sampleRate;
                    const float metal = ((v.phase1 - std::floor(v.phase1) < 0.5) ? 0.5f : -0.5f)
                                      * ((v.phase2 - std::floor(v.phase2) < 0.5) ? 0.5f : -0.5f);
                    const float dec = (v.padIndex == 3) ? (38.0f / decayScale) : (6.8f / decayScale);
                    sample = (v.hpState * 0.72f + metal * 0.34f) * std::exp(-t * dec) * 0.70f;
                    pan = (v.padIndex == 3) ? -0.18f : -0.14f;
                    break;
                }
                case 5: // Low Tom
                {
                    const float freq = 96.0f + 78.0f * std::exp(-t * 24.0f);
                    v.phase1 += freq / sampleRate;
                    sample = static_cast<float>(std::sin(v.phase1 * kTwoPi)) * std::exp(-t * (8.2f / decayScale)) * 0.95f;
                    pan = 0.22f;
                    break;
                }
                case 6: // Rimshot
                {
                    v.phase1 += 440.0 / sampleRate;
                    v.phase2 += 1680.0 / sampleRate;
                    const float wood = static_cast<float>(std::sin(v.phase1 * kTwoPi) * 0.6 + std::sin(v.phase2 * kTwoPi) * 0.4);
                    sample = wood * std::exp(-t * 48.0f) * 0.85f;
                    pan = -0.20f;
                    break;
                }
                case 7: // Crash
                default:
                {
                    const float n = nextNoise(v.rngState);
                    v.hpState = 0.88f * (v.hpState + n - v.prevIn);
                    v.prevIn = n;
                    v.phase1 += 5320.0 / sampleRate;
                    const float shimmer = static_cast<float>(std::sin(v.phase1 * kTwoPi)) * 0.25f;
                    sample = (v.hpState * 0.80f + shimmer) * std::exp(-t * (2.6f / decayScale)) * 0.58f;
                    pan = 0.25f;
                    break;
                }
            }

            if (drive > 0.01f)
            {
                const float g = 1.0f + drive * 2.5f;
                sample = std::tanh(sample * g) / std::tanh(g);
            }

            const float gainL = std::sqrt(0.5f * (1.0f - pan));
            const float gainR = std::sqrt(0.5f * (1.0f + pan));
            sumL += sample * v.velocity * gainL;
            sumR += sample * v.velocity * gainR;

            ++v.samplePos;
        }

        outL[s] += sumL * masterGain;
        if (numCh > 1)
            outR[s] += sumR * masterGain;
    }
}

} // namespace sluga
