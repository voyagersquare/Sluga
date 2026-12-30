#include "model/DawModel.h"
#include "warp/TransientAnalyzer.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace sluga
{

namespace
{
uint64_t fnv1aUpdate(uint64_t h, const void* data, size_t len) noexcept
{
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i)
    {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

template <typename T>
uint64_t hashVal(uint64_t h, const T& val) noexcept
{
    return fnv1aUpdate(h, &val, sizeof(T));
}

// Synthesizes a clean 2-bar (8-beat at 120 BPM) studio percussion/groove stereo loop
// so users can immediately explore the Warp Editor, transient markers, Auto-Warp, and Quantize.
std::shared_ptr<juce::AudioBuffer<float>> synthesizeDemoPercLoop(double sampleRate, double bpm)
{
    const double beats = 8.0;
    const int totalSamples = std::max(1, static_cast<int>(std::llround((beats * 60.0 / bpm) * sampleRate)));
    auto buf = std::make_shared<juce::AudioBuffer<float>>(2, totalSamples);
    buf->clear();

    auto addHit = [&](double beatPos, int kind, float amp, float pan)
    {
        const int start = static_cast<int>(std::llround((beatPos * 60.0 / bpm) * sampleRate));
        const int len = std::min(totalSamples - start, static_cast<int>(sampleRate * 0.22));
        if (start < 0 || len <= 0)
            return;
        const float gL = amp * std::sqrt(0.5f * (1.0f - pan));
        const float gR = amp * std::sqrt(0.5f * (1.0f + pan));
        uint32_t rng = static_cast<uint32_t>(start * 2654435761u + kind * 97u + 1u);

        for (int i = 0; i < len; ++i)
        {
            const double t = static_cast<double>(i) / sampleRate;
            rng = rng * 1664525u + 1013904223u;
            const float noise = (static_cast<float>(rng >> 8) / 8388608.0f - 1.0f);
            float s = 0.0f;
            if (kind == 0) // Kick
            {
                const double env = std::exp(-t * 24.0);
                const double freq = 52.0 + 135.0 * std::exp(-t * 48.0);
                s = static_cast<float>(std::sin(6.28318530718 * freq * t) * env);
            }
            else if (kind == 1) // Rim / Clap snare
            {
                const double env = std::exp(-t * 36.0);
                s = static_cast<float>((0.55 * std::sin(6.28318530718 * 210.0 * t) + 0.45 * noise) * env);
            }
            else // Crisp shaker / hi-hat
            {
                const double env = std::exp(-t * 75.0);
                s = static_cast<float>(noise * 0.55 * env);
            }
            buf->addSample(0, start + i, s * gL);
            buf->addSample(1, start + i, s * gR);
        }
    };

    for (int bar = 0; bar < 2; ++bar)
    {
        const double b = static_cast<double>(bar) * 4.0;
        addHit(b + 0.0, 0, 0.72f, 0.0f);
        addHit(b + 0.5, 2, 0.28f, -0.35f);
        addHit(b + 1.0, 1, 0.62f, 0.12f);
        addHit(b + 1.5, 2, 0.30f, 0.35f);
        addHit(b + 2.0, 0, 0.68f, 0.0f);
        addHit(b + 2.5, 0, 0.52f, -0.05f);
        addHit(b + 3.0, 1, 0.66f, -0.10f);
        addHit(b + 3.5, 2, 0.34f, 0.40f);
        addHit(b + 3.75, 2, 0.25f, -0.30f);
    }

    return buf;
}
} // namespace

juce::String makeUniqueId(const juce::String& prefix)
{
    static std::atomic<uint64_t> counter { 1 };
    return prefix + "_" + juce::String(counter.fetch_add(1));
}

void AudioBufferData::rebuildPeaks(int numBins)
{
    waveformPeaks.clear();
    if (!isValid() || numBins <= 0)
        return;

    waveformPeaks.resize(static_cast<size_t>(numBins), 0.0f);
    const int totalSamples = buffer->getNumSamples();
    const int numChannels = buffer->getNumChannels();
    const double samplesPerBin = static_cast<double>(totalSamples) / static_cast<double>(numBins);

    for (int b = 0; b < numBins; ++b)
    {
        const int s0 = static_cast<int>(b * samplesPerBin);
        const int s1 = std::min(totalSamples, std::max(s0 + 1, static_cast<int>((b + 1) * samplesPerBin)));
        float peak = 0.0f;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            const float* ptr = buffer->getReadPointer(ch);
            for (int i = s0; i < s1; ++i)
                peak = std::max(peak, std::abs(ptr[i]));
        }
        waveformPeaks[static_cast<size_t>(b)] = std::clamp(peak, 0.0f, 1.0f);
    }
}

void Clip::initializeWarpFromAudio(double fallbackBpm, bool runAutoAnalysis)
{
    if (!audio.isValid())
        return;

    if (id.isEmpty())
        id = juce::Uuid().toString();

    const int64_t totalSamples = static_cast<int64_t>(audio.buffer->getNumSamples());
    const double sr = audio.sampleRate > 0.0 ? audio.sampleRate : 48000.0;
    const double safeBpm = std::clamp(fallbackBpm, kMinProjectBpm, kMaxProjectBpm);

    if (runAutoAnalysis)
    {
        const auto prevTransients = analysisSummary.transients;
        TransientAnalyzerConfig cfg;
        cfg.sensitivity = warpParams.transientSensitivity;
        analysisSummary = TransientAnalyzer::analyze(*audio.buffer, sr, cfg);
        analysisSummary.transients = TransientAnalyzer::mergeManualTransients(
            std::move(analysisSummary.transients), prevTransients, sr);
        warpParams.resolvedAutoMode = analysisSummary.suggestedMode;

        const double chosenBpm = (analysisSummary.bpmConfidence >= 0.35)
            ? analysisSummary.estimatedBpm
            : safeBpm;
        sourceBpm = std::clamp(chosenBpm, kMinProjectBpm, kMaxProjectBpm);

        if (warpMap.empty())
            warpMap.initializeLinear(totalSamples, sr, sourceBpm, 0.0, true);
    }
    else
    {
        sourceBpm = safeBpm;
        if (warpMap.empty())
            warpMap.initializeLinear(totalSamples, sr, sourceBpm, 0.0, true);
    }
}

uint64_t Clip::computeWarpConfigHash(double outputSampleRate, TrackTempoMode trackMode) const noexcept
{
    uint64_t h = 14695981039346656037ULL;
    h = hashVal(h, kStretchAlgorithmVersion);
    h = hashVal(h, outputSampleRate);
    h = hashVal(h, static_cast<int>(trackMode));
    h = hashVal(h, warpEnabled);
    h = hashVal(h, sourceBpm);

    // Source audio identity hash (path + length + sample rate + sampled fingerprint)
    const int64_t nSamples = audio.isValid() ? static_cast<int64_t>(audio.buffer->getNumSamples()) : 0;
    const int nCh = audio.isValid() ? audio.buffer->getNumChannels() : 0;
    h = hashVal(h, nSamples);
    h = hashVal(h, nCh);
    h = hashVal(h, audio.sampleRate);
    if (audio.isValid() && nSamples > 0)
    {
        const int64_t step = std::max<int64_t>(1, nSamples / 64);
        for (int64_t i = 0; i < nSamples; i += step)
        {
            const float s = audio.buffer->getSample(0, static_cast<int>(i));
            h = hashVal(h, s);
        }
    }

    // WarpMap & WarpParameters
    h = hashVal(h, warpMap.computeContentHash());
    h = hashVal(h, static_cast<int>(warpParams.getEffectiveMode()));
    h = hashVal(h, warpParams.pitchSemitones);
    h = hashVal(h, warpParams.pitchCents);
    h = hashVal(h, static_cast<int>(warpParams.beatsPreserve));
    h = hashVal(h, static_cast<int>(warpParams.beatsLoopMode));
    h = hashVal(h, warpParams.beatsEnvelope);
    h = hashVal(h, warpParams.tonesGrainSizeMs);
    h = hashVal(h, warpParams.textureGrainSizeMs);
    h = hashVal(h, warpParams.textureFluctuation);
    h = hashVal(h, warpParams.formantsPercent);
    h = hashVal(h, warpParams.formantEnvelope);
    return h;
}

float AutomationLane::evaluateAt(double beat, float fallback) const
{
    if (!enabled || points.empty())
        return fallback;

    if (beat <= points.front().beat)
        return points.front().value;
    if (beat >= points.back().beat)
        return points.back().value;

    for (size_t i = 0; i + 1 < points.size(); ++i)
    {
        const auto& a = points[i];
        const auto& b = points[i + 1];
        if (beat >= a.beat && beat <= b.beat)
        {
            const double span = b.beat - a.beat;
            if (span <= 1e-9)
                return b.value;
            const double t = (beat - a.beat) / span;
            return static_cast<float>(a.value + (b.value - a.value) * t);
        }
    }
    return fallback;
}

void AutomationLane::setPoint(double beat, float value)
{
    const double clampedBeat = std::max(0.0, beat);
    const float clampedVal = std::clamp(value, 0.0f, 1.0f);
    for (auto& pt : points)
    {
        if (std::abs(pt.beat - clampedBeat) < 0.12)
        {
            pt.beat = clampedBeat;
            pt.value = clampedVal;
            return;
        }
    }
    points.push_back({ clampedBeat, clampedVal });
    std::sort(points.begin(), points.end(), [](const AutomationPoint& a, const AutomationPoint& b) {
        return a.beat < b.beat;
    });
}

float DeviceState::getParam(const juce::String& key, float defaultVal) const
{
    auto it = params.find(key);
    return it != params.end() ? it->second : defaultVal;
}

void DeviceState::setParam(const juce::String& key, float val)
{
    params[key] = val;
}

DeviceState DeviceState::makeDefault(DeviceType type)
{
    DeviceState dev;
    dev.id = makeUniqueId("dev");
    dev.type = type;
    switch (type)
    {
        case DeviceType::PolySynth:
            dev.name = "Sluga PolySynth";
            dev.params = {
                { "osc1Wave", 1.0f },  // 0=Sine, 1=Saw, 2=Square, 3=Triangle, 4=SuperSaw
                { "osc2Wave", 2.0f },
                { "oscMix", 0.35f },
                { "detune", 0.14f },
                { "subLevel", 0.25f },
                { "cutoff", 3200.0f },
                { "resonance", 0.22f },
                { "filterEnv", 0.35f },
                { "attack", 0.012f },
                { "decay", 0.28f },
                { "sustain", 0.65f },
                { "release", 0.32f },
                { "lfoRate", 2.2f },
                { "lfoDepth", 0.08f },
                { "gain", 0.72f }
            };
            break;

        case DeviceType::DrumRack:
            dev.name = "Impact Drum Rack";
            dev.params = {
                { "kit", 0.0f },      // 0=Studio, 1=808, 2=909, 3=Rock
                { "punch", 0.65f },
                { "tone", 0.55f },
                { "decay", 0.55f },
                { "drive", 0.15f },
                { "gain", 0.85f }
            };
            break;

        case DeviceType::FenderAmp:
            dev.name = "Twin & Tweed Amp";
            dev.params = {
                { "model", 0.0f },    // 0=Clean Twin, 1=Tweed Crunch, 2=British Drive, 3=Modern Lead, 4=Rumble Bass
                { "gain", 0.38f },
                { "bass", 0.55f },
                { "mid", 0.52f },
                { "treble", 0.62f },
                { "presence", 0.45f },
                { "springVerb", 0.22f },
                { "cabModel", 1.0f }, // 0=1x12, 1=2x12 Twin, 2=4x12, 3=1x15 Bass
                { "master", 0.68f }
            };
            break;

        case DeviceType::ParametricEQ:
            dev.name = "Pro EQ 4-Band";
            dev.params = {
                { "lowFreq", 95.0f },   { "lowGain", 0.0f },
                { "lmFreq", 360.0f },   { "lmGain", 0.0f },   { "lmQ", 1.0f },
                { "hmFreq", 2400.0f },  { "hmGain", 0.0f },   { "hmQ", 1.0f },
                { "highFreq", 8500.0f },{ "highGain", 0.0f }
            };
            break;

        case DeviceType::StudioCompressor:
            dev.name = "Studio Comp";
            dev.params = {
                { "threshold", -16.0f },
                { "ratio", 3.5f },
                { "attackMs", 12.0f },
                { "releaseMs", 120.0f },
                { "makeupDb", 2.0f },
                { "mix", 1.0f }
            };
            break;

        case DeviceType::StudioVerb:
            dev.name = "Studio Verb";
            dev.params = {
                { "size", 0.62f },
                { "damping", 0.45f },
                { "width", 0.85f },
                { "mix", 0.24f }
            };
            break;

        case DeviceType::StereoDelay:
            dev.name = "Sync Stereo Delay";
            dev.params = {
                { "divL", 2.0f }, // 0=1/16, 1=1/8, 2=1/8D, 3=1/4, 4=1/2
                { "divR", 3.0f },
                { "feedback", 0.36f },
                { "tone", 4200.0f },
                { "mix", 0.22f }
            };
            break;

        case DeviceType::Vst3Plugin:
            dev.name = "VST3 Insert";
            break;

        case DeviceType::LatencyDelay:
            dev.name = "Latency Delay";
            dev.params = {
                { "latencySamples", 256.0f }
            };
            break;
    }
    return dev;
}

const std::array<juce::String, kNumDrumRows>& StepPattern::getRowNames()
{
    static const std::array<juce::String, kNumDrumRows> kNames {
        "Kick", "Snare", "Clap", "Closed Hat", "Open Hat", "Low Tom", "Rimshot", "Crash"
    };
    return kNames;
}

const std::array<int, kNumDrumRows>& StepPattern::getRowMidiPitches()
{
    // Standard GM drum note mapping
    static const std::array<int, kNumDrumRows> kPitches { 36, 38, 39, 42, 46, 45, 37, 49 };
    return kPitches;
}

std::vector<MidiNote> StepPattern::toMidiNotes(double clipLengthBeats) const
{
    std::vector<MidiNote> result;
    const auto& pitches = getRowMidiPitches();
    const double stepLen = clipLengthBeats / static_cast<double>(kNumStepSeqSteps);

    for (int r = 0; r < kNumDrumRows; ++r)
    {
        for (int s = 0; s < kNumStepSeqSteps; ++s)
        {
            const float vel = steps[static_cast<size_t>(r)][static_cast<size_t>(s)];
            if (vel > 0.05f)
            {
                const double swingOffset = (s % 2 == 1) ? (swing * stepLen * 0.33) : 0.0;
                MidiNote n;
                n.startBeat = s * stepLen + swingOffset;
                n.lengthBeats = stepLen * 0.7;
                n.pitch = pitches[static_cast<size_t>(r)];
                n.velocity = std::clamp(vel, 0.1f, 1.0f);
                result.push_back(n);
            }
        }
    }
    return result;
}

Track Track::makeNew(TrackType type, int index)
{
    static const juce::uint32 kPalette[8] = {
        0xfff59e0b, // Studio Amber
        0xff38bdf8, // Ableton Cyan
        0xffa78bfa, // Synth Violet
        0xff34d399, // Emerald Mint
        0xfff472b6, // Rose Pink
        0xfffb923c, // Warm Orange
        0xff60a5fa, // Electric Blue
        0xfffacc15  // Gold
    };

    Track t;
    t.id = makeUniqueId("trk");
    t.type = type;
    t.colour = juce::Colour(kPalette[static_cast<size_t>(index) % 8]);
    t.outputTargetId = kMainChannelId;
    t.outputBus = "Main";
    t.volumeAutomation.parameterName = "Volume";
    t.volumeAutomation.enabled = false;
    t.volumeAutomation.points = { { 0.0, 0.75f }, { 16.0, 0.75f } };

    switch (type)
    {
        case TrackType::Drum:
            t.name = "Drums " + juce::String(index + 1);
            t.devices.push_back(DeviceState::makeDefault(DeviceType::DrumRack));
            t.devices.push_back(DeviceState::makeDefault(DeviceType::ParametricEQ));
            t.devices.push_back(DeviceState::makeDefault(DeviceType::StudioCompressor));
            break;
        case TrackType::Guitar:
            t.name = "Guitar Amp " + juce::String(index + 1);
            t.devices.push_back(DeviceState::makeDefault(DeviceType::PolySynth));
            t.devices.push_back(DeviceState::makeDefault(DeviceType::FenderAmp));
            t.devices.push_back(DeviceState::makeDefault(DeviceType::ParametricEQ));
            t.sendADb = -14.0f;
            break;
        case TrackType::Audio:
            t.name = "Audio " + juce::String(index + 1);
            t.devices.push_back(DeviceState::makeDefault(DeviceType::ParametricEQ));
            t.devices.push_back(DeviceState::makeDefault(DeviceType::StudioCompressor));
            t.sendADb = -18.0f;
            break;
        case TrackType::Bus:
            t.id = makeUniqueId("bus");
            t.name = "Bus " + juce::String(index + 1);
            t.colour = juce::Colour(0xff3b82f6); // Studio Bus Blue
            t.inputBus = "Bus Sum";
            t.busMixFx = BusMixFxType::None;
            t.devices.push_back(DeviceState::makeDefault(DeviceType::StudioCompressor));
            break;
        case TrackType::Fx:
            t.id = makeUniqueId("fx");
            t.name = "FX " + juce::String(index + 1);
            t.colour = juce::Colour(0xff8b5cf6); // Studio FX Violet
            t.inputBus = "Send In";
            t.soloSafe = true; // FX channels default to Solo Safe
            {
                auto verb = DeviceState::makeDefault(DeviceType::StudioVerb);
                verb.setParam("mix", 1.0f);
                t.devices.push_back(std::move(verb));
            }
            break;
        case TrackType::Vca:
            t.id = makeUniqueId("vca");
            t.name = "VCA " + juce::String(index + 1);
            t.colour = juce::Colour(0xfff59e0b); // Studio VCA Amber
            t.inputBus = "Control";
            t.outputBus = "Control";
            t.outputTargetId.clear();
            break;
        case TrackType::Aux:
            t.id = makeUniqueId("aux");
            t.name = "Aux " + juce::String(index + 1);
            t.colour = juce::Colour(0xff06b6d4); // Studio Aux Cyan
            t.inputBus = "Ext In 1-2";
            t.monitorInput = true;
            t.devices.push_back(DeviceState::makeDefault(DeviceType::ParametricEQ));
            break;
        case TrackType::Midi:
        default:
            t.name = "Synth " + juce::String(index + 1);
            t.devices.push_back(DeviceState::makeDefault(DeviceType::PolySynth));
            t.devices.push_back(DeviceState::makeDefault(DeviceType::ParametricEQ));
            t.sendADb = -16.0f;
            break;
    }

    return t;
}

Track* Project::findTrackById(const juce::String& trackId) noexcept
{
    for (auto& t : tracks)
        if (t.id == trackId)
            return &t;
    return nullptr;
}

const Track* Project::findTrackById(const juce::String& trackId) const noexcept
{
    for (const auto& t : tracks)
        if (t.id == trackId)
            return &t;
    return nullptr;
}

int Project::findTrackIndexById(const juce::String& trackId) const noexcept
{
    for (size_t i = 0; i < tracks.size(); ++i)
        if (tracks[i].id == trackId)
            return static_cast<int>(i);
    return -1;
}

MixerGroup* Project::findGroupById(const juce::String& groupId) noexcept
{
    for (auto& g : mixerGroups)
        if (g.id == groupId)
            return &g;
    return nullptr;
}

const MixerGroup* Project::findGroupById(const juce::String& groupId) const noexcept
{
    for (const auto& g : mixerGroups)
        if (g.id == groupId)
            return &g;
    return nullptr;
}

Project Project::createEmptyProject()
{
    Project p;
    p.formatVersion = kProjectFormatVersion;
    p.title = "Untitled Sluga Project";
    p.sampleRate = 48000.0;
    p.bitDepth = 24;
    p.bpm = 120.0;
    p.keyRoot = 0;
    p.keyScale = ScaleType::NaturalMinor;
    p.loopStartBeat = 0.0;
    p.loopEndBeat = 16.0;
    p.tempoMap = { { 0.0, 120.0 } };
    p.markers = {
        { 0.0, "Intro", juce::Colour(0xff38bdf8) },
        { 8.0, "Main",  juce::Colour(0xfff59e0b) }
    };
    p.tracks.push_back(Track::makeNew(TrackType::Drum, 0));
    p.tracks.push_back(Track::makeNew(TrackType::Midi, 1));
    p.tracks.push_back(Track::makeNew(TrackType::Audio, 2));
    return p;
}

juce::StringArray Project::getBuiltInTemplateNames()
{
    return {
        "Empty Studio (3 Tracks)",
        "Sluga Demo Session (C Minor)",
        "Rock Band & Fender Amps",
        "Electronic Session Live (124 BPM)",
        "Vocal & Acoustic Tracking"
    };
}

Project Project::createBuiltInTemplate(const juce::String& templateKey)
{
    if (templateKey.containsIgnoreCase("Demo"))
        return createDefaultDemoProject();

    if (templateKey.containsIgnoreCase("Rock"))
    {
        Project p = createEmptyProject();
        p.title = "Rock Band Session";
        p.bpm = 128.0;
        p.keyRoot = 4; // E
        p.keyScale = ScaleType::PentatonicMinor;
        p.tempoMap = { { 0.0, 128.0 } };
        p.tracks.clear();

        Track drums = Track::makeNew(TrackType::Drum, 0);
        drums.name = "Rock Drums";
        drums.devices[0].setParam("kit", 3.0f); // Punchy Rock

        Track bass = Track::makeNew(TrackType::Guitar, 1);
        bass.name = "Rumble Bass";
        bass.devices[1].setParam("model", 4.0f);    // Rumble Bass
        bass.devices[1].setParam("cabModel", 3.0f); // 1x15 Bass

        Track gtrL = Track::makeNew(TrackType::Guitar, 2);
        gtrL.name = "Tweed Rhythm L";
        gtrL.pan = -0.65f;
        gtrL.devices[1].setParam("model", 1.0f); // Tweed Crunch

        Track gtrR = Track::makeNew(TrackType::Guitar, 3);
        gtrR.name = "British Lead R";
        gtrR.pan = 0.65f;
        gtrR.devices[1].setParam("model", 2.0f); // British Drive

        Track vox = Track::makeNew(TrackType::Audio, 4);
        vox.name = "Lead Vocal";
        vox.inputBus = "In 1 (Mic)";

        p.tracks.push_back(std::move(drums));
        p.tracks.push_back(std::move(bass));
        p.tracks.push_back(std::move(gtrL));
        p.tracks.push_back(std::move(gtrR));
        p.tracks.push_back(std::move(vox));
        return p;
    }

    if (templateKey.containsIgnoreCase("Electronic"))
    {
        Project p = createDefaultDemoProject();
        p.title = "Electronic Live Set";
        p.bpm = 124.0;
        p.tempoMap = { { 0.0, 124.0 } };
        p.tracks[0].devices[0].setParam("kit", 2.0f); // 909 House
        return p;
    }

    if (templateKey.containsIgnoreCase("Vocal"))
    {
        Project p = createEmptyProject();
        p.title = "Vocal & Acoustic Session";
        p.bpm = 96.0;
        p.keyRoot = 7; // G
        p.keyScale = ScaleType::Major;
        p.tempoMap = { { 0.0, 96.0 } };
        p.tracks.clear();

        Track vox = Track::makeNew(TrackType::Audio, 0);
        vox.name = "Lead Vocal";
        vox.inputBus = "In 1 (Mic)";
        vox.sendADb = -12.0f;

        Track backing = Track::makeNew(TrackType::Audio, 1);
        backing.name = "Vocal Double";
        backing.inputBus = "In 1 (Mic)";
        backing.sendADb = -10.0f;

        Track acGtr = Track::makeNew(TrackType::Audio, 2);
        acGtr.name = "Acoustic Guitar";
        acGtr.inputBus = "In 2 (Line)";

        Track keys = Track::makeNew(TrackType::Midi, 3);
        keys.name = "Warm Keys";

        p.tracks.push_back(std::move(vox));
        p.tracks.push_back(std::move(backing));
        p.tracks.push_back(std::move(acGtr));
        p.tracks.push_back(std::move(keys));
        return p;
    }

    return createEmptyProject();
}

Project Project::createDefaultDemoProject()
{
    Project p;
    p.formatVersion = kProjectFormatVersion;
    p.title = "Sluga Studio Session (C Minor)";
    p.sampleRate = 48000.0;
    p.bitDepth = 24;
    p.bpm = 118.0;
    p.tempoMap = { { 0.0, 118.0 } };
    p.timeSigNumerator = 4;
    p.timeSigDenominator = 4;
    p.keyRoot = 0; // C
    p.keyScale = ScaleType::NaturalMinor;
    p.loopEnabled = true;
    p.loopStartBeat = 0.0;
    p.loopEndBeat = 16.0;
    p.metronomeEnabled = false;
    p.metronomeMode = MetronomeMode::DrumGroove;

    p.markers = {
        { 0.0,  "Intro",  juce::Colour(0xff38bdf8) },
        { 4.0,  "Groove", juce::Colour(0xff34d399) },
        { 8.0,  "Lift",   juce::Colour(0xfff59e0b) },
        { 12.0, "Peak",   juce::Colour(0xfff472b6) }
    };

    // Fender Studio Pro Chord Track: Cm -> Ab -> Eb -> Bb
    p.chordTrack = {
        { 0.0,  4.0, "Cm",  { 48, 51, 55 } },
        { 4.0,  4.0, "Ab",  { 44, 48, 51 } },
        { 8.0,  4.0, "Eb",  { 51, 55, 58 } },
        { 12.0, 4.0, "Bb",  { 46, 50, 53 } }
    };

    // -------------------------------------------------------------------------
    // Track 1: Studio Drums (Impact Drum Rack)
    // -------------------------------------------------------------------------
    Track drums = Track::makeNew(TrackType::Drum, 0);
    drums.name = "Studio Drums";
    drums.colour = juce::Colour(0xfff59e0b);
    drums.volumeDb = -1.5f;
    drums.sendADb = -22.0f;

    // Populate Step Sequencer with punchy studio groove
    auto& st = drums.stepPattern.steps;
    // Kick (row 0)
    st[0][0] = 0.98f; st[0][6] = 0.80f; st[0][8] = 0.94f; st[0][10] = 0.72f;
    // Snare (row 1)
    st[1][4] = 0.95f; st[1][12] = 0.96f;
    // Clap layer (row 2)
    st[2][4] = 0.65f; st[2][12] = 0.68f;
    // Closed Hat (row 3)
    for (int s = 0; s < 16; s += 2)
        st[3][static_cast<size_t>(s)] = (s % 4 == 0) ? 0.80f : 0.56f;
    st[3][15] = 0.48f;
    // Open Hat (row 4)
    st[4][14] = 0.68f;
    // Rimshot accent (row 6)
    st[6][7] = 0.45f;

    Clip drumBeatClip;
    drumBeatClip.id = makeUniqueId("clip");
    drumBeatClip.name = "Main Pocket";
    drumBeatClip.type = ClipType::Midi;
    drumBeatClip.startBeat = 0.0;
    drumBeatClip.lengthBeats = 16.0;
    drumBeatClip.loopLengthBeats = 4.0;
    drumBeatClip.colour = drums.colour;
    drumBeatClip.notes = drums.stepPattern.toMidiNotes(4.0);
    drums.arrangementClips.push_back(drumBeatClip);

    // Session clips for Drums
    Clip drumIntro = drumBeatClip;
    drumIntro.id = makeUniqueId("clip");
    drumIntro.name = "Hat Pulse";
    drumIntro.lengthBeats = 4.0;
    drumIntro.notes.erase(
        std::remove_if(drumIntro.notes.begin(), drumIntro.notes.end(),
                       [](const MidiNote& n) { return n.pitch == 38 || n.pitch == 39; }),
        drumIntro.notes.end());
    drums.sessionClips[0] = drumIntro;

    Clip drumGroove = drumBeatClip;
    drumGroove.id = makeUniqueId("clip");
    drumGroove.name = "Main Pocket";
    drumGroove.lengthBeats = 4.0;
    drums.sessionClips[1] = drumGroove;

    Clip drumChorus = drumBeatClip;
    drumChorus.id = makeUniqueId("clip");
    drumChorus.name = "Full Drive";
    drumChorus.lengthBeats = 4.0;
    drumChorus.notes.push_back({ 0.0, 0.5, 49, 0.72f }); // Crash on beat 1
    drumChorus.notes.push_back({ 3.5, 0.25, 45, 0.78f }); // Tom pickup
    drums.sessionClips[2] = drumChorus;

    // -------------------------------------------------------------------------
    // Track 2: Deep Sub Bass (PolySynth -> Rumble Bass preset style)
    // -------------------------------------------------------------------------
    Track bass = Track::makeNew(TrackType::Midi, 1);
    bass.name = "Analog Bass";
    bass.colour = juce::Colour(0xff38bdf8);
    bass.volumeDb = -2.5f;
    bass.sendADb = -48.0f;
    bass.devices[0].presetIndex = 2; // Deep Sub Bass
    bass.devices[0].setParam("osc1Wave", 1.0f); // Saw
    bass.devices[0].setParam("osc2Wave", 0.0f); // Sine
    bass.devices[0].setParam("oscMix", 0.45f);
    bass.devices[0].setParam("subLevel", 0.65f);
    bass.devices[0].setParam("cutoff", 620.0f);
    bass.devices[0].setParam("resonance", 0.28f);
    bass.devices[0].setParam("filterEnv", 0.42f);
    bass.devices[0].setParam("attack", 0.006f);
    bass.devices[0].setParam("decay", 0.24f);
    bass.devices[0].setParam("sustain", 0.55f);
    bass.devices[0].setParam("release", 0.14f);
    bass.devices[0].setParam("gain", 0.78f);

    Clip bassClip;
    bassClip.id = makeUniqueId("clip");
    bassClip.name = "Cm Bassline";
    bassClip.type = ClipType::Midi;
    bassClip.startBeat = 0.0;
    bassClip.lengthBeats = 16.0;
    bassClip.loopLengthBeats = 16.0;
    bassClip.colour = bass.colour;
    // Root groove following Cm -> Ab -> Eb -> Bb
    bassClip.notes = {
        { 0.0, 1.5, 36, 0.92f }, { 1.5, 0.5, 36, 0.76f }, { 2.5, 1.0, 39, 0.85f }, { 3.5, 0.45, 43, 0.80f },
        { 4.0, 1.5, 32, 0.92f }, { 5.5, 0.5, 32, 0.74f }, { 6.5, 1.0, 36, 0.84f }, { 7.5, 0.45, 39, 0.78f },
        { 8.0, 1.5, 39, 0.92f }, { 9.5, 0.5, 39, 0.76f }, { 10.5, 1.0, 43, 0.84f }, { 11.5, 0.45, 46, 0.82f },
        { 12.0, 1.5, 34, 0.92f }, { 13.5, 0.5, 34, 0.75f }, { 14.5, 0.75, 38, 0.85f }, { 15.25, 0.7, 34, 0.80f }
    };
    bass.arrangementClips.push_back(bassClip);
    bass.sessionClips[1] = bassClip;
    bass.sessionClips[2] = bassClip;

    // -------------------------------------------------------------------------
    // Track 3: Twin Guitar / Pluck (PolySynth -> Fender Twin & Tweed Amp Sim!)
    // -------------------------------------------------------------------------
    Track guitar = Track::makeNew(TrackType::Guitar, 2);
    guitar.name = "Twin Guitar";
    guitar.colour = juce::Colour(0xff34d399);
    guitar.volumeDb = -4.0f;
    guitar.pan = -0.18f;
    guitar.sendADb = -12.0f;
    guitar.sendBDb = -15.0f;
    guitar.devices[0].presetIndex = 3; // Pluck Keys / Guitar Pick
    guitar.devices[0].setParam("osc1Wave", 3.0f); // Triangle
    guitar.devices[0].setParam("osc2Wave", 1.0f); // Saw
    guitar.devices[0].setParam("oscMix", 0.35f);
    guitar.devices[0].setParam("detune", 0.08f);
    guitar.devices[0].setParam("subLevel", 0.05f);
    guitar.devices[0].setParam("cutoff", 2600.0f);
    guitar.devices[0].setParam("filterEnv", 0.55f);
    guitar.devices[0].setParam("attack", 0.004f);
    guitar.devices[0].setParam("decay", 0.35f);
    guitar.devices[0].setParam("sustain", 0.25f);
    guitar.devices[0].setParam("release", 0.28f);
    guitar.devices[0].setParam("gain", 0.68f);

    // Fender Twin Crunch tone
    guitar.devices[1].setParam("model", 1.0f); // Tweed Crunch
    guitar.devices[1].setParam("gain", 0.44f);
    guitar.devices[1].setParam("springVerb", 0.28f);

    Clip guitarClip;
    guitarClip.id = makeUniqueId("clip");
    guitarClip.name = "Twin Riff";
    guitarClip.type = ClipType::Midi;
    guitarClip.startBeat = 4.0;
    guitarClip.lengthBeats = 12.0;
    guitarClip.loopLengthBeats = 12.0;
    guitarClip.colour = guitar.colour;
    guitarClip.notes = {
        // Over Ab (beats 0..4 relative to clip start 4.0)
        { 0.0, 0.75, 60, 0.84f }, { 0.75, 0.75, 63, 0.88f }, { 1.5, 0.5, 67, 0.90f }, { 2.5, 1.0, 68, 0.86f },
        // Over Eb
        { 4.0, 0.75, 67, 0.88f }, { 4.75, 0.75, 63, 0.82f }, { 5.5, 0.5, 62, 0.80f }, { 6.5, 1.2, 63, 0.86f },
        // Over Bb
        { 8.0, 0.75, 65, 0.88f }, { 8.75, 0.75, 62, 0.84f }, { 9.5, 0.5, 60, 0.82f }, { 10.5, 1.2, 58, 0.86f }
    };
    guitar.arrangementClips.push_back(guitarClip);

    Clip guitarSess = guitarClip;
    guitarSess.id = makeUniqueId("clip");
    guitarSess.startBeat = 0.0;
    guitar.sessionClips[2] = guitarSess;

    // -------------------------------------------------------------------------
    // Track 4: Warm Studio Pad (Lush Chords)
    // -------------------------------------------------------------------------
    Track pad = Track::makeNew(TrackType::Midi, 3);
    pad.name = "Warm Pad";
    pad.colour = juce::Colour(0xffa78bfa);
    pad.volumeDb = -6.5f;
    pad.pan = 0.16f;
    pad.sendADb = -8.0f;
    pad.sendBDb = -18.0f;
    pad.devices[0].presetIndex = 0; // Warm Rhodes Pad
    pad.devices[0].setParam("osc1Wave", 4.0f); // SuperSaw
    pad.devices[0].setParam("osc2Wave", 3.0f); // Triangle
    pad.devices[0].setParam("oscMix", 0.50f);
    pad.devices[0].setParam("detune", 0.28f);
    pad.devices[0].setParam("cutoff", 1650.0f);
    pad.devices[0].setParam("resonance", 0.16f);
    pad.devices[0].setParam("attack", 0.18f);
    pad.devices[0].setParam("decay", 0.45f);
    pad.devices[0].setParam("sustain", 0.78f);
    pad.devices[0].setParam("release", 0.65f);
    pad.devices[0].setParam("lfoRate", 0.7f);
    pad.devices[0].setParam("lfoDepth", 0.14f);
    pad.devices[0].setParam("gain", 0.56f);

    pad.volumeAutomation.enabled = true;
    pad.volumeAutomation.points = {
        { 0.0, 0.55f },
        { 4.0, 0.72f },
        { 8.0, 0.80f },
        { 12.0, 0.88f },
        { 16.0, 0.75f }
    };

    Clip padClip;
    padClip.id = makeUniqueId("clip");
    padClip.name = "Studio Chords";
    padClip.type = ClipType::Midi;
    padClip.startBeat = 0.0;
    padClip.lengthBeats = 16.0;
    padClip.loopLengthBeats = 16.0;
    padClip.colour = pad.colour;
    for (const auto& ch : p.chordTrack)
    {
        for (int note : ch.midiNotes)
            padClip.notes.push_back({ ch.startBeat, ch.lengthBeats - 0.1, note + 12, 0.74f });
    }
    pad.arrangementClips.push_back(padClip);
    pad.sessionClips[0] = padClip;
    pad.sessionClips[1] = padClip;
    pad.sessionClips[2] = padClip;

    Clip padBreak = padClip;
    padBreak.id = makeUniqueId("clip");
    padBreak.name = "Ambient Wash";
    pad.sessionClips[3] = padBreak;

    // -------------------------------------------------------------------------
    // Track 5: Live Percussion Audio Loop (Ready for Warp Editor & Timestretch)
    // -------------------------------------------------------------------------
    Track percAudio = Track::makeNew(TrackType::Audio, 4);
    percAudio.name = "Perc Audio Loop";
    percAudio.colour = juce::Colour(0xfff472b6);
    percAudio.volumeDb = -5.5f;
    percAudio.tempoMode = TrackTempoMode::Timestretch;

    Clip percClip;
    percClip.id = makeUniqueId("aud");
    percClip.name = "Studio Groove 120";
    percClip.type = ClipType::Audio;
    percClip.startBeat = 0.0;
    percClip.startTimeSeconds = 0.0;
    percClip.lengthBeats = 16.0;
    percClip.loopLengthBeats = 8.0;
    percClip.looping = true;
    percClip.colour = percAudio.colour;
    percClip.audio.buffer = synthesizeDemoPercLoop(p.sampleRate, p.bpm);
    percClip.audio.sampleRate = p.sampleRate;
    percClip.audio.rebuildPeaks(256);
    percClip.warpEnabled = true;
    percClip.warpParams.mode = WarpMode::Auto;
    percClip.warpParams.beatsLoopMode = BeatsLoopMode::BackAndForth;
    percClip.initializeWarpFromAudio(p.bpm, true);
    percClip.sourceBpm = p.bpm;
    percClip.warpMap.initializeLinear(percClip.audio.buffer->getNumSamples(), p.sampleRate, p.bpm, 0.0, true);
    percAudio.arrangementClips.push_back(percClip);

    Clip percSess = percClip;
    percSess.id = makeUniqueId("aud");
    percSess.lengthBeats = 8.0;
    percAudio.sessionClips[1] = percSess;

    // -------------------------------------------------------------------------
    // Console Mixer Channels: Music Bus + FX Verb + FX Delay
    // -------------------------------------------------------------------------
    Track musicBus = Track::makeNew(TrackType::Bus, 5);
    musicBus.name = "Music Bus";
    musicBus.colour = juce::Colour(0xff3b82f6);
    musicBus.volumeDb = 0.0f;
    musicBus.busMixFx = BusMixFxType::ConsoleTube;
    musicBus.busMixFxDrive = 0.30f;

    Track fxVerb = Track::makeNew(TrackType::Fx, 6);
    fxVerb.name = "FX Verb";
    fxVerb.colour = juce::Colour(0xff8b5cf6);
    fxVerb.volumeDb = -5.0f;
    fxVerb.soloSafe = true;

    Track fxDelay = Track::makeNew(TrackType::Fx, 7);
    fxDelay.name = "FX Delay";
    fxDelay.colour = juce::Colour(0xff06b6d4);
    fxDelay.volumeDb = -8.0f;
    fxDelay.soloSafe = true;
    fxDelay.devices.clear();
    {
        auto del = DeviceState::makeDefault(DeviceType::StereoDelay);
        del.setParam("divL", 2.0f);
        del.setParam("divR", 3.0f);
        del.setParam("feedback", 0.42f);
        del.setParam("mix", 1.0f);
        fxDelay.devices.push_back(std::move(del));
    }

    // Route Guitar & Pad through Music Bus; attach sends to FX Verb & FX Delay
    guitar.outputTargetId = musicBus.id;
    guitar.outputBus = musicBus.name;
    pad.outputTargetId = musicBus.id;
    pad.outputBus = musicBus.name;

    drums.sends.push_back({ makeUniqueId("snd"), fxVerb.id, -18.0f, false, false });
    guitar.sends.push_back({ makeUniqueId("snd"), fxVerb.id, -12.0f, false, false });
    guitar.sends.push_back({ makeUniqueId("snd"), fxDelay.id, -16.0f, false, false });
    pad.sends.push_back({ makeUniqueId("snd"), fxVerb.id, -10.0f, false, false });
    percAudio.sends.push_back({ makeUniqueId("snd"), fxVerb.id, -18.0f, false, false });

    // Main pre-fader subtle mastering EQ (neutral 0 dB default)
    p.mainChannel.preFaderInserts.push_back(DeviceState::makeDefault(DeviceType::ParametricEQ));

    p.tracks.push_back(std::move(drums));
    p.tracks.push_back(std::move(bass));
    p.tracks.push_back(std::move(guitar));
    p.tracks.push_back(std::move(pad));
    p.tracks.push_back(std::move(percAudio));
    p.tracks.push_back(std::move(musicBus));
    p.tracks.push_back(std::move(fxVerb));
    p.tracks.push_back(std::move(fxDelay));

    return p;
}

void ProjectHistory::clear()
{
    undoStack.clear();
    redoStack.clear();
}

void ProjectHistory::pushSnapshot(const juce::String& jsonState)
{
    if (!undoStack.empty() && undoStack.back() == jsonState)
        return;
    undoStack.push_back(jsonState);
    if (undoStack.size() > kMaxHistory)
        undoStack.erase(undoStack.begin());
    redoStack.clear();
}

bool ProjectHistory::canUndo() const { return !undoStack.empty(); }
bool ProjectHistory::canRedo() const { return !redoStack.empty(); }

juce::String ProjectHistory::undo(const juce::String& currentJson)
{
    if (undoStack.empty())
        return {};
    redoStack.push_back(currentJson);
    auto prev = undoStack.back();
    undoStack.pop_back();
    return prev;
}

juce::String ProjectHistory::redo(const juce::String& currentJson)
{
    if (redoStack.empty())
        return {};
    undoStack.push_back(currentJson);
    auto next = redoStack.back();
    redoStack.pop_back();
    return next;
}

} // namespace sluga
