#include "model/DawModel.h"

#include <algorithm>
#include <atomic>
#include <cmath>

namespace sluga
{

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
    t.volumeAutomation.parameterName = "Volume";
    t.volumeAutomation.enabled = false;
    t.volumeAutomation.points = { { 0.0, 0.78f }, { 16.0, 0.78f } };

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

    p.tracks.push_back(std::move(drums));
    p.tracks.push_back(std::move(bass));
    p.tracks.push_back(std::move(guitar));
    p.tracks.push_back(std::move(pad));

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
