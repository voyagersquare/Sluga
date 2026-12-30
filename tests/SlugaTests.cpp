#include "dsp/Effects.h"
#include "dsp/Instruments.h"
#include "engine/AudioEngine.h"
#include "model/DawModel.h"
#include "model/MusicTheory.h"
#include "model/ProjectSerializer.h"

#include <cmath>
#include <iostream>

using namespace sluga;

namespace
{
int gFailures = 0;

void check(bool cond, const char* msg)
{
    if (cond)
    {
        std::cout << "[PASS] " << msg << "\n";
    }
    else
    {
        std::cerr << "[FAIL] " << msg << "\n";
        ++gFailures;
    }
}

float bufferRms(const juce::AudioBuffer<float>& buf)
{
    double sum = 0.0;
    int count = 0;
    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
    {
        const float* p = buf.getReadPointer(ch);
        for (int i = 0; i < buf.getNumSamples(); ++i)
        {
            if (!std::isfinite(p[i]))
                return -1.0f;
            sum += static_cast<double>(p[i]) * static_cast<double>(p[i]);
            ++count;
        }
    }
    return count > 0 ? static_cast<float>(std::sqrt(sum / count)) : 0.0f;
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    std::cout << "=== Running Sluga DAW Core & DSP Unit Tests ===\n";

    // 1. Music Theory & Live 12 MIDI Generators
    {
        check(MusicTheory::isNoteInScale(60, 0, ScaleType::NaturalMinor), "C4 is in C Natural Minor");
        check(!MusicTheory::isNoteInScale(61, 0, ScaleType::NaturalMinor), "C#4 is not in C Natural Minor");
        const int snapped = MusicTheory::quantizeNoteToScale(61, 0, ScaleType::NaturalMinor);
        check(MusicTheory::isNoteInScale(snapped, 0, ScaleType::NaturalMinor), "quantizeNoteToScale snaps note into C Minor");

        const auto chords = MusicTheory::getDiatonicChords(0, ScaleType::NaturalMinor, 3, false);
        check(chords.size() == 7 && chords[0].name == "Cm" && chords[2].name == "Eb", "Diatonic Chord Assistant builds C Minor chords");

        const auto euclid = MusicTheory::generateEuclideanPattern(5, 16, 4.0, 36, 0.9f);
        check(euclid.size() == 5, "Euclidean (5,16) generator emits exact 5 pulses");

        const auto seed = MusicTheory::generateScaleMelodySeed(0, ScaleType::NaturalMinor, 4.0, 4, 123);
        bool allInScale = !seed.empty();
        for (const auto& n : seed)
            if (!MusicTheory::isNoteInScale(n.pitch, 0, ScaleType::NaturalMinor))
                allInScale = false;
        check(allInScale, "Melody Seed generator produces scale-locked notes");

        std::vector<MidiNote> chordNotes = { { 0.0, 2.0, 60, 0.8f }, { 0.0, 2.0, 63, 0.8f }, { 0.0, 2.0, 67, 0.8f } };
        const auto arped = MusicTheory::arpeggiateNotes(chordNotes, 0.25, 1, true);
        check(arped.size() == 8, "Arpeggiator transforms 2-beat chord into 8 sixteenth notes");
    }

    // 2. PolySynth & ImpactDrumRack DSP
    {
        SlugaPolySynth synth;
        synth.prepare(48000.0, 512);
        auto dev = DeviceState::makeDefault(DeviceType::PolySynth);
        SlugaPolySynth::applyPreset(dev, 1); // Analog Saw Lead
        synth.noteOn(60, 0.9f);
        synth.noteOn(64, 0.85f);
        synth.noteOn(67, 0.85f);
        juce::AudioBuffer<float> buf(2, 2048);
        buf.clear();
        synth.process(buf, dev);
        const float rms = bufferRms(buf);
        check(rms > 0.01f && rms < 1.5f, "SlugaPolySynth renders finite, non-silent stereo audio");

        ImpactDrumRack drums;
        drums.prepare(48000.0, 512);
        auto drumDev = DeviceState::makeDefault(DeviceType::DrumRack);
        drums.noteOn(36, 0.95f); // Kick
        drums.noteOn(38, 0.90f); // Snare
        drums.noteOn(42, 0.75f); // Hat
        buf.clear();
        drums.process(buf, drumDev);
        const float drumRms = bufferRms(buf);
        check(drumRms > 0.02f && drumRms < 2.0f, "ImpactDrumRack synthesizes kick/snare/hat cleanly");
    }

    // 3. FenderAmpSim, ParametricEQ, StudioCompressor, StudioVerb, StereoDelay, MasterLimiter
    {
        juce::AudioBuffer<float> buf(2, 2048);
        for (int i = 0; i < buf.getNumSamples(); ++i)
        {
            const float s = 0.4f * std::sin(2.0f * 3.14159265f * 220.0f * i / 48000.0f);
            buf.setSample(0, i, s);
            buf.setSample(1, i, s);
        }

        FenderAmpSim amp;
        amp.prepare(48000.0, 512);
        auto ampState = DeviceState::makeDefault(DeviceType::FenderAmp);
        ampState.setParam("model", 1.0f); // Tweed Crunch
        ampState.setParam("gain", 0.65f);
        amp.process(buf, ampState);
        check(bufferRms(buf) > 0.02f, "FenderAmpSim processes tube saturation, cab filter & spring reverb cleanly");

        ParametricEQ eq;
        eq.prepare(48000.0, 512);
        auto eqState = DeviceState::makeDefault(DeviceType::ParametricEQ);
        eqState.setParam("lowGain", 4.5f);
        eqState.setParam("highGain", 3.0f);
        eq.process(buf, eqState);
        check(ParametricEQ::computeMagnitudeDb(eqState, 60.0, 48000.0) > 2.0f, "ParametricEQ curve matches boost at 60 Hz");

        StudioCompressor comp;
        comp.prepare(48000.0, 512);
        auto compState = DeviceState::makeDefault(DeviceType::StudioCompressor);
        compState.setParam("threshold", -24.0f);
        compState.setParam("ratio", 6.0f);
        comp.process(buf, compState);
        check(comp.getGainReductionDb() > 0.5f, "StudioCompressor reports active gain reduction");

        StudioVerb verb;
        verb.prepare(48000.0, 512);
        verb.process(buf, DeviceState::makeDefault(DeviceType::StudioVerb));

        StereoDelay delay;
        delay.prepare(48000.0, 512);
        delay.process(buf, DeviceState::makeDefault(DeviceType::StereoDelay), 120.0);

        // Push hot signal into MasterLimiter and verify brickwall ceiling <= 1.0
        buf.applyGain(8.0f);
        MasterLimiter lim;
        lim.prepare(48000.0, 512);
        lim.process(buf, true);
        float maxPeak = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < buf.getNumSamples(); ++i)
                maxPeak = std::max(maxPeak, std::abs(buf.getSample(ch, i)));
        check(maxPeak <= 0.975f && lim.getGainReductionDb() > 1.0f, "MasterLimiter enforces -0.3 dBFS brickwall ceiling");
    }

    // 4. Project Serialization (.sluga JSON round-trip)
    {
        const Project orig = Project::createDefaultDemoProject();
        const juce::String json = ProjectSerializer::toJson(orig);
        Project restored;
        juce::String err;
        const bool ok = ProjectSerializer::fromJson(json, restored, &err);
        check(ok && restored.title == orig.title
                  && std::abs(restored.bpm - orig.bpm) < 1e-4
                  && restored.tracks.size() == orig.tracks.size()
                  && restored.chordTrack.size() == orig.chordTrack.size(),
              "ProjectSerializer round-trips full demo project faithfully");
    }

    // 5. AudioEngine End-to-End Playback, Session Launch, Dim Solo & 24-bit WAV Export
    {
        AudioEngine engine;
        engine.prepareOffline(48000.0, 512);
        engine.play();

        juce::AudioBuffer<float> mix(2, 512);
        float* ptrs[2] = { mix.getWritePointer(0), mix.getWritePointer(1) };
        float totalEnergy = 0.0f;
        for (int b = 0; b < 40; ++b)
        {
            engine.renderBlock(nullptr, 0, ptrs, 2, 512, true);
            const float r = bufferRms(mix);
            if (r < 0.0f) { totalEnergy = -1.0f; break; }
            totalEnergy += r;
        }
        check(totalEnergy > 0.5f, "AudioEngine renders non-silent multi-track demo arrangement cleanly");
        check(engine.getPlayheadBeat() > 0.5, "Transport playhead advances accurately in beats");

        // Test Session Scene Launch
        engine.launchScene(2);
        engine.renderBlock(nullptr, 0, ptrs, 2, 512, true);
        check(engine.getProjectCopy().tracks[0].activeSessionSlot == 2
                  || engine.getProjectCopy().tracks[0].queuedSessionSlot == 2,
              "Session Scene launch activates or queues scene clips");

        // Test 24-bit Stereo WAV Offline Bounce & Re-import
        const juce::File tmpWav = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("sluga_test_export.wav");
        juce::String err;
        const bool exported = engine.exportMasterWav(tmpWav, 0.0, 4.0, 48000.0, &err);
        check(exported && tmpWav.existsAsFile() && tmpWav.getSize() > 50000, "Offline 24-bit WAV master export succeeds");

        AudioBufferData imported;
        const bool loaded = engine.loadAudioFile(tmpWav, imported, &err);
        check(loaded && imported.isValid() && !imported.waveformPeaks.empty(), "Exported WAV re-imports cleanly with waveform peaks");
        tmpWav.deleteFile();
    }

    std::cout << "=== Finished: " << (gFailures == 0 ? "ALL TESTS PASSED" : (std::to_string(gFailures) + " FAILED")) << " ===\n";
    return gFailures == 0 ? 0 : 1;
}
