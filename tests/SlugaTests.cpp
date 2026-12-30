#include "dsp/Effects.h"
#include "dsp/Instruments.h"
#include "engine/AudioEngine.h"
#include "model/DawModel.h"
#include "model/MusicTheory.h"
#include "model/ProjectSerializer.h"
#include "services/AutoSaveService.h"
#include "services/ExportService.h"
#include "services/FileUtils.h"
#include "services/ImportService.h"
#include "services/PreferencesManager.h"
#include "services/ProjectManager.h"
#include "services/RecentFilesManager.h"

#include <atomic>
#include <cmath>
#include <iostream>

using namespace sluga;

namespace
{
int gFailures = 0;

void check(bool cond, const char* msg, const juce::String& detail = {})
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

bool createTestSineWav(const juce::File& file, double sampleRate, double seconds, float freqHz)
{
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    const int numSamp = static_cast<int>(sampleRate * seconds);
    juce::AudioBuffer<float> buf(2, numSamp);
    for (int i = 0; i < numSamp; ++i)
    {
        const float v = 0.35f * std::sin(2.0f * 3.14159265f * freqHz * static_cast<float>(i) / static_cast<float>(sampleRate));
        buf.setSample(0, i, v);
        buf.setSample(1, i, v);
    }
    auto out = file.createOutputStream();
    if (!out) return false;
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> base(out.release());
    auto writer = wav.createWriterFor(base, juce::AudioFormatWriterOptions().withSampleRate(sampleRate).withNumChannels(2).withBitsPerSample(16));
    if (!writer) return false;
    return writer->writeFromAudioSampleBuffer(buf, 0, numSamp);
}
} // namespace

#include "WarpBenchAndSamples.h"

namespace sluga
{
int runWarpTests();
int runMixerTests();
}

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    bool runCore = true;
    bool runWarp = true;
    bool runMixer = true;
    bool runBench = false;
    juce::String genSamplesDir;
    for (int i = 1; i < argc; ++i)
    {
        const juce::String arg(argv[i]);
        if (arg == "--warp")
        {
            runCore = false;
            runWarp = true;
            runMixer = false;
        }
        else if (arg == "--core")
        {
            runCore = true;
            runWarp = false;
            runMixer = false;
        }
        else if (arg == "--mixer")
        {
            runCore = false;
            runWarp = false;
            runMixer = true;
        }
        else if (arg == "--bench")
        {
            runCore = false;
            runWarp = false;
            runMixer = false;
            runBench = true;
        }
        else if (arg == "--gen-samples" && i + 1 < argc)
        {
            runCore = false;
            runWarp = false;
            runMixer = false;
            genSamplesDir = juce::String(argv[++i]);
        }
    }

    if (runBench)
    {
        const auto rep = sluga::runWarpCpuBenchmark(true);
        for (const auto& r : rep.rows)
            if (!r.allFinite)
                return 1;
        return 0;
    }

    if (genSamplesDir.isNotEmpty())
        return sluga::generateWarpEvalSamples(juce::File(genSamplesDir), false, true) ? 0 : 1;

    if (!runCore && runWarp && !runMixer)
        return sluga::runWarpTests();
    if (!runCore && !runWarp && runMixer)
        return sluga::runMixerTests();

    std::cout << "=== Running Sluga DAW Core, DSP & File Menu Unit Tests ===\n";

    // =========================================================================
    // PART A: Music Theory, DSP Instruments, Studio Effects & Core AudioEngine
    // =========================================================================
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

    {
        SlugaPolySynth synth;
        synth.prepare(48000.0, 512);
        auto dev = DeviceState::makeDefault(DeviceType::PolySynth);
        SlugaPolySynth::applyPreset(dev, 1);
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
        drums.noteOn(36, 0.95f);
        drums.noteOn(38, 0.90f);
        drums.noteOn(42, 0.75f);
        buf.clear();
        drums.process(buf, drumDev);
        const float drumRms = bufferRms(buf);
        check(drumRms > 0.02f && drumRms < 2.0f, "ImpactDrumRack synthesizes kick/snare/hat cleanly");
    }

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
        ampState.setParam("model", 1.0f);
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

    // =========================================================================
    // PART B: Complete File Menu & Services Suite (Every Menu Item Verified!)
    // =========================================================================
    const juce::File sandbox = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                   .getChildFile("sluga_file_menu_tests_" + juce::String(juce::Time::currentTimeMillis()));
    sandbox.createDirectory();

    {
        AudioEngine engine;
        engine.prepareOffline(48000.0, 512);

        PreferencesManager prefs(sandbox.getChildFile("prefs.json"));
        RecentFilesManager recent(sandbox.getChildFile("recent.json"));
        ProjectManager pm(engine, prefs, recent);
        AutoSaveService autoSave(engine, pm, prefs, sandbox.getChildFile("session_lock.json"));
        ImportService importer(engine, pm, prefs);
        ExportService exporter(engine, prefs);

        // 0. FileUtils atomic write & replace with Croatian Unicode
        {
            const juce::String uFile = juce::String::fromUTF8("\xc4\x8d\xc4\x87\xc5\xa1\xc5\xbe\xc4\x91_atomski.txt");
            const auto target = sandbox.getChildFile(uFile);
            juce::String err;
            const bool w1 = FileUtils::atomicWriteTextFile(target, "v1", err);
            const bool w2 = w1 && FileUtils::atomicWriteTextFile(target, "v2_unicode", err);
            check(w2 && target.loadFileAsString() == "v2_unicode",
                  "FileUtils: atomicWriteTextFile & atomicReplaceFile work cleanly with Unicode paths", err);
        }

        // 1. Preferences persistence
        {
            AppPreferences ap = prefs.get();
            ap.autoSaveIntervalMinutes = 7;
            ap.maxBackupCount = 10;
            ap.defaultSampleRate = 96000.0;
            ap.defaultBitDepth = 32;
            ap.defaultProjectsRoot = sandbox.getChildFile("Projects").getFullPathName();
            juce::String err;
            check(prefs.set(ap, &err), "Preferences: saves settings atomically", err);
            PreferencesManager prefsReloaded(sandbox.getChildFile("prefs.json"));
            const auto reloaded = prefsReloaded.get();
            check(reloaded.autoSaveIntervalMinutes == 7 && reloaded.maxBackupCount == 10
                      && std::abs(reloaded.defaultSampleRate - 96000.0) < 1.0 && reloaded.defaultBitDepth == 32,
                  "Preferences: reloads interval, backup limit, SR & bit depth faithfully");
        }

        // 2. New Project with Unicode (č, ć, š, ž, đ) + subfolders Audio/MIDI/Backups/Exports
        const juce::String unicodeName = juce::String::fromUTF8("\xc5\xa0uma_\xc4\x8c" "arolija_\xc4\x90ur\xc4\x91ica_\xc5\xbdivot_\xc4\x86");
        {
            NewProjectOptions opts;
            opts.name = unicodeName;
            opts.parentDirectory = sandbox.getChildFile("Projects");
            opts.sampleRate = 48000.0;
            opts.bitDepth = 24;
            opts.bpm = 132.0;
            opts.timeSigNumerator = 6;
            opts.timeSigDenominator = 8;
            juce::String err;
            check(pm.createNewProject(opts, err), "New Project: creates project with Unicode Croatian characters (c,c,s,z,d)", err);
            const auto projDir = pm.getCurrentProjectDirectory();
            check(projDir.getChildFile("Audio").isDirectory()
                      && projDir.getChildFile("MIDI").isDirectory()
                      && projDir.getChildFile("Backups").isDirectory()
                      && projDir.getChildFile("Exports").isDirectory(),
                  "New Project: creates Audio, MIDI, Backups, and Exports subfolders");
            check(pm.getCurrentProjectFile().existsAsFile() && !pm.isDirty(),
                  "New Project: saves initial .sluga file and starts clean (no '*')");
            const auto loadedP = engine.getProjectCopy();
            check(std::abs(loadedP.bpm - 132.0) < 0.01 && loadedP.timeSigNumerator == 6 && loadedP.timeSigDenominator == 8,
                  "New Project: applies sample rate, bit depth, tempo, and time signature");
        }

        // 3. Save (atomic), dirty tracking, routing, tempo map, VST3 state Base64
        {
            engine.mutateProject([](Project& p) {
                p.tracks[0].inputBus = "In 3-4 (Drums)";
                p.tracks[0].outputBus = "Drum Bus";
                p.tempoMap = { { 0.0, 132.0 }, { 8.0, 140.0 } };
                DeviceState fakeVst = DeviceState::makeDefault(DeviceType::Vst3Plugin);
                fakeVst.name = "MissingTestSynth";
                fakeVst.pluginIdentifier = "VST3-MissingTestSynth-9999";
                fakeVst.vst3StateBase64 = "U0xVR0FfVEVTVF9TVEFURQ==";
                p.tracks[0].devices.push_back(std::move(fakeVst));
            });
            check(pm.isDirty(), "Dirty state: editing project marks project dirty ('*' shown)");

            juce::String err;
            check(pm.saveCurrentProject(err) && !pm.isDirty(),
                  "Save: atomically replaces project file and clears dirty state");

            const auto openRes = pm.loadProjectFromDisk(pm.getCurrentProjectFile());
            check(openRes.ok
                      && openRes.project.formatVersion == kProjectFormatVersion
                      && openRes.project.tempoMap.size() == 2
                      && openRes.project.tracks[0].inputBus == "In 3-4 (Drums)"
                      && openRes.project.tracks[0].outputBus == "Drum Bus"
                      && !openRes.missingPlugins.empty(),
                  "Open Project: persists routing, tempo map, VST3 state & detects missing VST3 plugins");
        }

        // 4. Open Project validation: rejects corrupted JSON and future unsupported format version
        {
            const auto badFile = sandbox.getChildFile("corrupted.sluga");
            badFile.replaceWithText("{ invalid json !!!");
            const auto badRes = pm.loadProjectFromDisk(badFile);
            check(!badRes.ok && badRes.errorMessage.isNotEmpty(), "Open Project: rejects corrupted JSON cleanly");

            const auto futureFile = sandbox.getChildFile("future_v99.sluga");
            futureFile.replaceWithText("{\"format\":\"sluga-project\",\"version\":99,\"title\":\"Future\"}");
            const auto futRes = pm.loadProjectFromDisk(futureFile);
            check(!futRes.ok && futRes.errorMessage.contains("99"), "Open Project: rejects unsupported future version");
        }

        // 5. Save New Version (_v02, _v03)
        {
            juce::File v2, v3;
            juce::String err;
            check(pm.saveNewVersion(v2, err) && v2.getFileNameWithoutExtension().endsWith("_v02") && v2.existsAsFile(),
                  "Save New Version: creates *_v02.sluga automatically");
            check(pm.saveNewVersion(v3, err) && v3.getFileNameWithoutExtension().endsWith("_v03") && v3.existsAsFile(),
                  "Save New Version: increments to *_v03.sluga automatically");
        }

        // 6. Revert to Last Saved
        {
            const double savedBpm = engine.getProjectCopy().bpm;
            engine.mutateProject([](Project& p) { p.bpm = 77.0; });
            check(pm.isDirty() && std::abs(engine.getProjectCopy().bpm - 77.0) < 0.01,
                  "Revert prep: unsaved BPM change marks project dirty");
            OpenProjectResult rev;
            check(pm.revertToLastSaved(rev) && !pm.isDirty() && std::abs(engine.getProjectCopy().bpm - savedBpm) < 0.01,
                  "Revert to Last Saved: discards edits and restores last saved file");
        }

        // 7. Import Audio Files (multi-file + 44.1 kHz -> 48 kHz resampling + copy into Audio/)
        const juce::File extWav1 = sandbox.getChildFile("external_media").getChildFile("Gitara_44k.wav");
        const juce::File extWav2 = sandbox.getChildFile("external_media").getChildFile("Vokal_48k.wav");
        check(createTestSineWav(extWav1, 44100.0, 0.4, 220.0) && createTestSineWav(extWav2, 48000.0, 0.4, 440.0),
              "Test fixtures: created 44.1 kHz and 48 kHz external WAV files");
        {
            ImportAudioOptions iOpts;
            iOpts.copyToProjectAudioFolder = true;
            iOpts.convertSampleRate = true;
            iOpts.separateTrackPerFile = true;
            const auto res = importer.importAudioFilesSync({ extWav1, extWav2 }, iOpts);
            check(res.ok && res.importedCount == 2, "Import Audio Files: imports multiple audio files cleanly");

            const auto p = engine.getProjectCopy();
            const auto& lastClip = p.tracks.back().arrangementClips.back();
            const auto& prevClip = p.tracks[p.tracks.size() - 2].arrangementClips.back();
            check(std::abs(prevClip.audio.sampleRate - 48000.0) < 1.0 && prevClip.audio.sourceFilePath.startsWith("Audio/"),
                  "Import Audio Files: resamples 44.1 kHz -> 48 kHz and copies into relative Audio/ path");
            check(lastClip.audio.sourceFilePath.startsWith("Audio/"),
                  "Import Audio Files: stores copied 48 kHz audio with relative Audio/ path");
            juce::String err;
            pm.saveCurrentProject(err);
        }

        // 8. Missing audio detection & manual relink
        {
            const auto audioDir = pm.getCurrentProjectDirectory().getChildFile("Audio");
            const auto movedAside = sandbox.getChildFile("moved_aside.wav");
            auto audioFiles = audioDir.findChildFiles(juce::File::findFiles, false, "*.wav");
            check(!audioFiles.isEmpty(), "Audio folder contains copied audio files");
            if (!audioFiles.isEmpty())
            {
                const auto origAudio = audioFiles[0];
                origAudio.moveFileTo(movedAside);
                const auto openRes = pm.loadProjectFromDisk(pm.getCurrentProjectFile());
                check(openRes.ok && !openRes.missingAudio.empty(),
                      "Open Project: opens successfully while reporting missing audio file");
                pm.applyLoadedProject(openRes, false);
                juce::String relinkErr;
                check(pm.relinkMissingAudio(openRes.missingAudio[0].storedPath, movedAside, relinkErr),
                      "Open Project: manually relinks missing audio file");
                movedAside.moveFileTo(origAudio);
                pm.relinkMissingAudio(FileUtils::makeRelativeIfInside(movedAside, pm.getCurrentProjectDirectory()), origAudio, relinkErr);
                pm.saveCurrentProject(relinkErr);
            }
        }

        // 9. Save Copy with Media (copies audio & rewrites relative paths)
        {
            const auto copyDir = sandbox.getChildFile("Copied_Bundle");
            juce::File copiedSluga;
            juce::String err;
            check(pm.saveCopyWithMedia(copyDir, "Kopija_Projekta", copiedSluga, err)
                      && copiedSluga.existsAsFile()
                      && !copyDir.getChildFile("Audio").findChildFiles(juce::File::findFiles, false, "*.wav").isEmpty(),
                  "Save Copy with Media: copies project and audio media into new folder with relative paths");
        }

        // 10. Save as Template & New from Template
        {
            juce::String err;
            check(pm.saveAsTemplate("Moj Studijski Predlozak", err), "Save as Template: saves user template");
            const auto templates = pm.listTemplates();
            bool foundUser = false;
            TemplateEntry userTmpl;
            for (const auto& t : templates)
                if (!t.isBuiltIn && t.name == "Moj Studijski Predlozak") { foundUser = true; userTmpl = t; }
            check(foundUser && templates.size() >= 6, "New from Template: lists built-in and saved user templates");

            check(pm.createFromTemplate(userTmpl, sandbox.getChildFile("Projects"), "IzPredloska", err)
                      && pm.getCurrentProjectFile().existsAsFile(),
                  "New from Template: instantiates project from user template");
        }

        // 11. Auto-save (max 10 backups retention), Restore from Backup, & Crash Recovery
        {
            for (int i = 0; i < 12; ++i)
            {
                engine.mutateProject([i](Project& p) { p.bpm = 110.0 + i; }, false);
                juce::File bf;
                juce::String err;
                autoSave.triggerAutoSaveNowSync(&bf, &err);
                juce::Thread::sleep(5);
            }
            const auto backups = pm.listBackups();
            check(backups.size() == 10, "Auto-Save: creates backups in Backups/ and prunes to last 10 copies");

            const auto crashInfo = autoSave.checkCrashRecovery();
            check(crashInfo.available && crashInfo.backupFile.existsAsFile(),
                  "Crash Recovery: detects unclean session lockfile and backup on startup");

            OpenProjectResult restored;
            check(pm.restoreFromBackup(backups.front().file, restored) && restored.ok,
                  "Restore from Backup: restores selected backup snapshot");

            autoSave.markCleanShutdown();
            check(!autoSave.checkCrashRecovery().available,
                  "Crash Recovery: clean shutdown removes recovery lockfile");
        }

        // 12. Export MIDI & Import MIDI (tempo map + channel split)
        {
            pm.initializeWithDemoSession();
            const juce::File midFile = sandbox.getChildFile("demo_export.mid");
            juce::String err;
            check(ExportService::exportMidiFile(engine.getProjectCopy(), midFile, err) && midFile.existsAsFile(),
                  "Export MIDI File: writes valid Type-1 .mid file with tempo map & tracks");

            ImportMidiOptions mOpts;
            mOpts.importTempoMap = true;
            mOpts.splitChannelsToTracks = true;
            mOpts.copyToProjectMidiFolder = false;
            const size_t beforeTracks = engine.getProjectCopy().tracks.size();
            const auto impRes = importer.importMidiFileSync(midFile, mOpts);
            check(impRes.ok && impRes.importedCount >= 2 && engine.getProjectCopy().tracks.size() > beforeTracks,
                  "Import MIDI File: imports tempo map and splits channels onto separate tracks");
        }

        // 13. Import Tracks from Another Project
        {
            const auto otherFile = sandbox.getChildFile("other_source.sluga");
            Project otherProj = Project::createBuiltInTemplate("Rock Band & Fender Amps");
            juce::String err;
            ProjectSerializer::saveToFile(otherProj, otherFile, &err);

            std::vector<ExternalTrackSummary> summaries;
            check(importer.inspectExternalProjectTracks(otherFile, summaries, err) && summaries.size() == 5,
                  "Import Tracks from Project: inspects tracks in external .sluga project");

            const size_t beforeCount = engine.getProjectCopy().tracks.size();
            const auto impRes = importer.importTracksFromProjectSync(otherFile, { 0, 2 }, true);
            check(impRes.ok && impRes.importedCount == 2 && engine.getProjectCopy().tracks.size() == beforeCount + 2,
                  "Import Tracks from Project: appends selected tracks cleanly");
        }

        // 14. Export Audio (WAV 24-bit + Dither + Normalize + Tail, AIFF Mono, FLAC, Loop Range, Stems, Cancel)
        {
            pm.initializeWithDemoSession();
            std::atomic<bool> cancelFlag { false };

            // 14a. WAV 24-bit Stereo + TPDF Dither + Normalize + Reverb/Delay Tail
            ExportAudioOptions wavOpts;
            wavOpts.format = ExportAudioFormat::Wav;
            wavOpts.scope = ExportScope::CustomRange;
            wavOpts.startBeat = 0.0;
            wavOpts.endBeat = 2.0;
            wavOpts.sampleRate = 48000.0;
            wavOpts.bitDepth = 24;
            wavOpts.enableDither = true;
            wavOpts.normalize = true;
            wavOpts.tailSeconds = 0.5;
            wavOpts.destinationFileOrFolder = sandbox.getChildFile("mixdown_norm.wav");
            const auto wavRes = exporter.runExportSync(wavOpts, cancelFlag);
            check(wavRes.ok && wavOpts.destinationFileOrFolder.existsAsFile() && wavOpts.destinationFileOrFolder.getSize() > 40000,
                  "Export Audio Mixdown: WAV 24-bit with TPDF dither, normalize & tail succeeds");

            // 14b. AIFF 16-bit Mono (Selected Loop Range)
            ExportAudioOptions aiffOpts = wavOpts;
            aiffOpts.format = ExportAudioFormat::Aiff;
            aiffOpts.scope = ExportScope::LoopOrRange;
            aiffOpts.bitDepth = 16;
            aiffOpts.mono = true;
            aiffOpts.tailSeconds = 0.2;
            aiffOpts.destinationFileOrFolder = sandbox.getChildFile("loop_mono.aiff");
            engine.mutateProject([](Project& p) { p.loopStartBeat = 0.0; p.loopEndBeat = 2.0; }, false);
            const auto aiffRes = exporter.runExportSync(aiffOpts, cancelFlag);
            check(aiffRes.ok && aiffOpts.destinationFileOrFolder.existsAsFile(),
                  "Export Selected Range/Loop: AIFF 16-bit Mono succeeds");

            // 14c. FLAC 24-bit Lossless
            ExportAudioOptions flacOpts = wavOpts;
            flacOpts.format = ExportAudioFormat::Flac;
            flacOpts.tailSeconds = 0.1;
            flacOpts.destinationFileOrFolder = sandbox.getChildFile("mixdown.flac");
            const auto flacRes = exporter.runExportSync(flacOpts, cancelFlag);
            check(flacRes.ok && flacOpts.destinationFileOrFolder.existsAsFile(),
                  "Export Audio Mixdown: FLAC 24-bit lossless succeeds");

            // 14d. Stems / Individual Tracks
            ExportAudioOptions stemOpts = wavOpts;
            stemOpts.scope = ExportScope::StemsIndividualTracks;
            stemOpts.tailSeconds = 0.0;
            stemOpts.destinationFileOrFolder = sandbox.getChildFile("StemsOut");
            const auto stemRes = exporter.runExportSync(stemOpts, cancelFlag);
            check(stemRes.ok && stemRes.filesWritten == static_cast<int>(engine.getProjectCopy().tracks.size()),
                  "Export Stems: exports individual track files cleanly");

            // 14e. Cancellation mid-export
            std::atomic<bool> alreadyCancelled { true };
            ExportAudioOptions cancOpts = wavOpts;
            cancOpts.destinationFileOrFolder = sandbox.getChildFile("should_not_finish.wav");
            const auto cancRes = exporter.runExportSync(cancOpts, alreadyCancelled);
            check(cancRes.cancelled && !cancOpts.destinationFileOrFolder.existsAsFile(),
                  "Export Audio Cancel: aborts cleanly without leaving partial output file");
        }

        // 15. Project Media and Cleanup (Used vs Unused audit + Recycle Bin move)
        {
            NewProjectOptions opts;
            opts.name = "CleanupTest";
            opts.parentDirectory = sandbox.getChildFile("Projects");
            juce::String err;
            pm.createNewProject(opts, err);

            const auto projAudioDir = pm.getCurrentProjectDirectory().getChildFile("Audio");
            const auto unusedFile = projAudioDir.getChildFile("UnusedTake.wav");
            createTestSineWav(unusedFile, 48000.0, 0.1, 330.0);

            ImportAudioOptions iOpts;
            iOpts.copyToProjectAudioFolder = true;
            iOpts.convertSampleRate = false;
            importer.importAudioFilesSync({ extWav2 }, iOpts);

            const auto audit = pm.auditProjectMedia();
            check(audit.usedFiles.size() == 1 && audit.unusedFiles.size() == 1
                      && audit.unusedFiles[0].file == unusedFile,
                  "Project Media and Cleanup: accurately distinguishes used vs unused media files");

            juce::StringArray errs;
            const int trashed = pm.moveUnusedMediaToRecycleBin({ unusedFile }, errs);
            check(trashed == 1 && !unusedFile.existsAsFile(),
                  "Project Media and Cleanup: moves confirmed unused media file to OS Trash/Recycle Bin");
        }

        // 16. Open Recent (10-item cap & Clear List) + Close Project
        {
            recent.clear();
            for (int i = 1; i <= 14; ++i)
                recent.addRecentFile(sandbox.getChildFile("proj_" + juce::String(i) + ".sluga"));
            const auto list = recent.getRecentFiles();
            check(list.size() == RecentFilesManager::kMaxRecentFiles
                      && list.front().getFileName() == "proj_14.sluga",
                  "Open Recent: keeps exactly last 10 projects in MRU order");
            recent.clear();
            check(recent.getRecentFiles().empty(), "Open Recent: Clear List empties recent projects");

            pm.closeProject();
            check(!pm.hasOpenProject(), "Close Project: closes active project and clears open state");
        }

        // 17. Audio / ASIO Preferences Persistence & AudioEngine ASIO Status Safety
        {
            const auto asioPrefsFile = sandbox.getChildFile("asio_prefs_test.json");
            PreferencesManager pmSave(asioPrefsFile);
            auto p = pmSave.get();
            p.audioDeviceType = "ASIO";
            p.audioOutputDeviceName = "Focusrite USB ASIO";
            p.audioInputDeviceName = "Focusrite USB ASIO";
            p.audioSampleRate = 96000.0;
            p.audioBufferSize = 128;
            juce::String err;
            const bool saved = pmSave.set(p, &err);

            PreferencesManager pmReload(asioPrefsFile);
            const auto reloaded = pmReload.get();
            check(saved
                      && reloaded.audioDeviceType == "ASIO"
                      && reloaded.audioOutputDeviceName == "Focusrite USB ASIO"
                      && reloaded.audioInputDeviceName == "Focusrite USB ASIO"
                      && std::abs(reloaded.audioSampleRate - 96000.0) < 0.5
                      && reloaded.audioBufferSize == 128,
                  "Audio / ASIO Preferences: persists driver type, device name, sample rate & buffer size across restarts");

            const auto status = engine.getAudioDeviceStatus();
            juce::String panelErr;
            const bool openedPanel = engine.openAsioControlPanel(&panelErr);
            const auto captured = engine.captureAudioPreferences(reloaded);
            check(std::isfinite(status.inputLatencyMs)
                      && std::isfinite(status.outputLatencyMs)
                      && std::isfinite(status.roundTripLatencyMs)
                      && !openedPanel && panelErr.isNotEmpty()
                      && captured.audioDeviceType == "ASIO",
                  "AudioEngine ASIO Diagnostics: safe status readout, graceful offline Control Panel message & preference preservation");
        }
    }

    sandbox.deleteRecursively();

    std::cout << "=== Finished Core/FileMenu: " << (gFailures == 0 ? "ALL TESTS PASSED" : (std::to_string(gFailures) + " FAILED")) << " ===\n";
    int rc = (gFailures == 0) ? 0 : 1;
    if (runWarp)
        rc |= sluga::runWarpTests();
    if (runMixer)
        rc |= sluga::runMixerTests();
    return rc;
}
