#include "services/ExportService.h"
#include "services/FileUtils.h"

#include <algorithm>
#include <cmath>
#include <random>

namespace sluga
{

class ExportService::WorkerThread : public juce::Thread
{
public:
    WorkerThread(ExportService& ownerRef,
                 ExportAudioOptions options,
                 std::function<void(float, const juce::String&)> progCb,
                 std::function<void(ExportResult)> doneCb)
        : juce::Thread("SlugaExportWorker"),
          owner(ownerRef),
          opts(std::move(options)),
          onProgress(std::move(progCb)),
          onDone(std::move(doneCb))
    {
    }

    void run() override
    {
        auto result = owner.runExportSync(opts, owner.cancelRequested, [this](float p, const juce::String& st) {
            if (onProgress)
                juce::MessageManager::callAsync([cb = onProgress, p, st]() { cb(p, st); });
        });

        if (onDone)
            juce::MessageManager::callAsync([cb = onDone, result = std::move(result)]() mutable { cb(std::move(result)); });
    }

private:
    ExportService& owner;
    ExportAudioOptions opts;
    std::function<void(float, const juce::String&)> onProgress;
    std::function<void(ExportResult)> onDone;
};

ExportService::ExportService(AudioEngine& engine, PreferencesManager& prefs)
    : audioEngine(engine), preferences(prefs)
{
}

ExportService::~ExportService()
{
    cancelExport();
}

juce::String ExportService::getExtensionForFormat(ExportAudioFormat fmt)
{
    switch (fmt)
    {
        case ExportAudioFormat::Wav:  return ".wav";
        case ExportAudioFormat::Aiff: return ".aiff";
        case ExportAudioFormat::Flac: return ".flac";
        case ExportAudioFormat::Mp3:  return ".mp3";
    }
    return ".wav";
}

double ExportService::computeSongEndBeat(const Project& project)
{
    double maxBeat = std::max(4.0, project.loopEndBeat);
    for (const auto& tr : project.tracks)
        for (const auto& c : tr.arrangementClips)
            maxBeat = std::max(maxBeat, c.startBeat + c.lengthBeats);
    return maxBeat;
}

void ExportService::startExportAsync(const ExportAudioOptions& opts,
                                     std::function<void(float, const juce::String&)> onProgress,
                                     std::function<void(ExportResult)> onFinished)
{
    cancelExport();
    cancelRequested.store(false, std::memory_order_relaxed);
    worker = std::make_unique<WorkerThread>(*this, opts, std::move(onProgress), std::move(onFinished));
    worker->startThread(juce::Thread::Priority::normal);
}

void ExportService::cancelExport()
{
    cancelRequested.store(true, std::memory_order_relaxed);
    if (worker)
    {
        worker->signalThreadShouldExit();
        worker->waitForThreadToExit(8000);
        worker.reset();
    }
}

bool ExportService::isExportRunning() const
{
    return worker != nullptr && worker->isThreadRunning();
}

void ExportService::applyNormalize(juce::AudioBuffer<float>& buffer, float targetPeakDb)
{
    float peak = 0.0f;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
    {
        const float* p = buffer.getReadPointer(ch);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            peak = std::max(peak, std::abs(p[i]));
    }
    if (peak <= 1e-6f)
        return;

    const float targetLin = std::pow(10.0f, std::clamp(targetPeakDb, -12.0f, 0.0f) / 20.0f);
    const float gain = targetLin / peak;
    buffer.applyGain(gain);
}

void ExportService::applyTpdfDither(juce::AudioBuffer<float>& buffer, int bitDepth)
{
    if (bitDepth >= 32)
        return; // Floating-point output does not require integer quantization dither

    const float lsb = (bitDepth == 16) ? (1.0f / 32768.0f) : (1.0f / 8388608.0f);
    std::mt19937 rng(0x51a9a001u);
    std::uniform_real_distribution<float> uni(0.0f, 1.0f);

    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
    {
        float* ptr = buffer.getWritePointer(ch);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const float tpdf = (uni(rng) - uni(rng)) * lsb;
            ptr[i] = std::clamp(ptr[i] + tpdf, -1.0f, 1.0f);
        }
    }
}

bool ExportService::writeEncodedAudioFile(const juce::AudioBuffer<float>& buffer,
                                          const ExportAudioOptions& opts,
                                          const juce::File& destFile,
                                          juce::String& errorOut)
{
    destFile.getParentDirectory().createDirectory();

    const int numCh = buffer.getNumChannels();
    const int numSamp = buffer.getNumSamples();
    const int effectiveBits = (opts.format == ExportAudioFormat::Wav)
        ? ((opts.bitDepth == 16 || opts.bitDepth == 32) ? opts.bitDepth : 24)
        : ((opts.bitDepth == 16) ? 16 : 24);

    if (opts.format == ExportAudioFormat::Mp3)
    {
        // Render intermediate 24-bit WAV then encode MP3 via FFmpeg or LAME CLI
        const auto tmpWav = destFile.getParentDirectory().getChildFile("." + destFile.getFileName() + ".tmp_enc.wav");
        const auto tmpMp3 = destFile.getParentDirectory().getChildFile("." + destFile.getFileName() + ".tmp_enc.mp3");
        ExportAudioOptions wavOpts = opts;
        wavOpts.format = ExportAudioFormat::Wav;
        wavOpts.bitDepth = 24;
        if (!writeEncodedAudioFile(buffer, wavOpts, tmpWav, errorOut))
            return false;

        juce::String ffmpeg = preferences.get().ffmpegExecutablePath.trim();
        if (ffmpeg.isEmpty()) ffmpeg = "ffmpeg";

        juce::ChildProcess proc;
        const bool started = proc.start(juce::StringArray {
            ffmpeg, "-y", "-i", tmpWav.getFullPathName(),
            "-codec:a", "libmp3lame", "-b:a", "320k",
            tmpMp3.getFullPathName()
        });
        if (!started || !proc.waitForProcessToFinish(120000) || proc.getExitCode() != 0 || !tmpMp3.existsAsFile())
        {
            // Fallback try standalone lame executable
            juce::ChildProcess lameProc;
            const bool lameOk = lameProc.start(juce::StringArray {
                "lame", "-b", "320", "--quiet", tmpWav.getFullPathName(), tmpMp3.getFullPathName()
            }) && lameProc.waitForProcessToFinish(120000) && lameProc.getExitCode() == 0 && tmpMp3.existsAsFile();

            tmpWav.deleteFile();
            if (!lameOk)
            {
                tmpMp3.deleteFile();
                errorOut = "MP3 enkoder (ffmpeg ili lame) nije pronadjen. Za MP3 instaliraj FFmpeg ('winget install Gyan.FFmpeg') "
                           "ili odaberi WAV / AIFF / FLAC format.";
                return false;
            }
        }
        else
        {
            tmpWav.deleteFile();
        }

        juce::MemoryBlock mp3Bytes;
        if (!tmpMp3.loadFileAsData(mp3Bytes))
        {
            tmpMp3.deleteFile();
            errorOut = "Neuspjelo citanje privremene MP3 datoteke.";
            return false;
        }
        tmpMp3.deleteFile();
        return FileUtils::atomicWriteBinaryFile(destFile, mp3Bytes.getData(), mp3Bytes.getSize(), errorOut);
    }

    const juce::File tmpOut = destFile.getParentDirectory().getChildFile("." + destFile.getFileName() + ".tmp_export");
    tmpOut.deleteFile();

    {
        auto outStream = tmpOut.createOutputStream();
        if (!outStream || !outStream->openedOk())
        {
            errorOut = FileUtils::diagnoseWriteFailure(destFile, static_cast<juce::int64>(numSamp) * numCh * 4);
            return false;
        }

        std::unique_ptr<juce::AudioFormat> format;
        if (opts.format == ExportAudioFormat::Aiff)
            format = std::make_unique<juce::AiffAudioFormat>();
        else if (opts.format == ExportAudioFormat::Flac)
            format = std::make_unique<juce::FlacAudioFormat>();
        else
            format = std::make_unique<juce::WavAudioFormat>();

        std::unique_ptr<juce::OutputStream> baseStream(outStream.release());
        auto writer = format->createWriterFor(
            baseStream,
            juce::AudioFormatWriterOptions()
                .withSampleRate(opts.sampleRate)
                .withNumChannels(numCh)
                .withBitsPerSample(effectiveBits));

        if (!writer)
        {
            tmpOut.deleteFile();
            errorOut = "Nije moguce stvoriti audio pisac za odabrani format i bit depth.";
            return false;
        }

        if (!writer->writeFromAudioSampleBuffer(buffer, 0, numSamp))
        {
            tmpOut.deleteFile();
            errorOut = "Greska pri pisanju audio podataka (provjeri slobodan prostor na disku).";
            return false;
        }
    }

    juce::MemoryBlock bytes;
    if (!tmpOut.loadFileAsData(bytes))
    {
        tmpOut.deleteFile();
        errorOut = "Greska pri finalizaciji eksportirane audio datoteke.";
        return false;
    }
    tmpOut.deleteFile();
    return FileUtils::atomicWriteBinaryFile(destFile, bytes.getData(), bytes.getSize(), errorOut);
}

bool ExportService::renderSinglePass(const Project& projectSnapshot,
                                     const ExportAudioOptions& opts,
                                     const juce::File& destFile,
                                     std::atomic<bool>& cancelFlag,
                                     const std::function<void(float)>& passProgress,
                                     juce::String& errorOut)
{
    const double sr = std::clamp(opts.sampleRate, 44100.0, 192000.0);
    const double bpm = std::clamp(projectSnapshot.bpm, 20.0, 300.0);
    const double startB = std::max(0.0, opts.startBeat);
    const double endB = std::max(startB + 0.5, opts.endBeat);
    const double mainSec = ((endB - startB) * 60.0) / bpm;
    const double tailSec = std::clamp(opts.tailSeconds, 0.0, 15.0);

    const int mainSamples = std::max(512, static_cast<int>(std::ceil(mainSec * sr)));
    const int tailSamples = static_cast<int>(std::ceil(tailSec * sr));
    const int totalSamples = mainSamples + tailSamples;

    // Isolated offline AudioEngine — never touches live playback or real-time audio thread!
    AudioEngine offlineEngine;
    Project isolated = projectSnapshot;
    isolated.loopEnabled = false;
    isolated.metronomeEnabled = false;
    for (auto& tr : isolated.tracks)
    {
        tr.activeSessionSlot = -1;
        tr.queuedSessionSlot = -1;
    }
    offlineEngine.setProject(isolated, false, true);
    offlineEngine.prepareOffline(sr, 512);
    offlineEngine.setPlayheadBeat(startB);
    offlineEngine.play();

    juce::AudioBuffer<float> stereoOut(2, totalSamples);
    stereoOut.clear();

    constexpr int kBlockSize = 512;
    juce::AudioBuffer<float> block(2, kBlockSize);
    int rendered = 0;

    while (rendered < totalSamples)
    {
        if (cancelFlag.load(std::memory_order_relaxed))
            return false;

        if (rendered >= mainSamples && offlineEngine.isPlaying())
            offlineEngine.stop(); // Releases held notes so reverb/delay tails decay naturally!

        const int chunk = std::min(kBlockSize, totalSamples - rendered);
        block.clear();
        float* ptrs[2] = { block.getWritePointer(0), block.getWritePointer(1) };

        const double blockStartMs = juce::Time::getMillisecondCounterHiRes();
        offlineEngine.renderBlock(nullptr, 0, ptrs, 2, chunk, true);

        stereoOut.copyFrom(0, rendered, block, 0, 0, chunk);
        stereoOut.copyFrom(1, rendered, block, 1, 0, chunk);
        rendered += chunk;

        if (opts.realTimeRender)
        {
            const double targetMs = (static_cast<double>(chunk) / sr) * 1000.0;
            const double elapsedMs = juce::Time::getMillisecondCounterHiRes() - blockStartMs;
            if (elapsedMs < targetMs)
                juce::Thread::sleep(static_cast<int>(std::ceil(targetMs - elapsedMs)));
        }

        if (passProgress)
            passProgress(static_cast<float>(rendered) / static_cast<float>(totalSamples) * 0.90f);
    }

    if (cancelFlag.load(std::memory_order_relaxed))
        return false;

    // Mono downmix if requested
    juce::AudioBuffer<float> finalBuf;
    if (opts.mono)
    {
        finalBuf.setSize(1, totalSamples);
        const float* l = stereoOut.getReadPointer(0);
        const float* r = stereoOut.getReadPointer(1);
        float* m = finalBuf.getWritePointer(0);
        for (int i = 0; i < totalSamples; ++i)
            m[i] = 0.5f * (l[i] + r[i]);
    }
    else
    {
        finalBuf.makeCopyOf(stereoOut);
    }

    if (opts.normalize)
        applyNormalize(finalBuf, opts.normalizeTargetDb);

    if (opts.enableDither)
        applyTpdfDither(finalBuf, opts.bitDepth);

    if (passProgress)
        passProgress(0.95f);

    const bool ok = writeEncodedAudioFile(finalBuf, opts, destFile, errorOut);
    if (ok && passProgress)
        passProgress(1.0f);
    return ok;
}

ExportResult ExportService::runExportSync(const ExportAudioOptions& rawOpts,
                                          std::atomic<bool>& cancelFlag,
                                          const std::function<void(float, const juce::String&)>& onProgress)
{
    ExportResult res;
    Project snap = audioEngine.getProjectCopy();
    ExportAudioOptions opts = rawOpts;

    if (opts.scope == ExportScope::FullSong)
    {
        opts.startBeat = 0.0;
        opts.endBeat = computeSongEndBeat(snap);
    }
    else if (opts.scope == ExportScope::LoopOrRange)
    {
        opts.startBeat = std::max(0.0, snap.loopStartBeat);
        opts.endBeat = std::max(opts.startBeat + 1.0, snap.loopEndBeat);
    }

    const auto ext = getExtensionForFormat(opts.format);

    if (opts.scope == ExportScope::StemsIndividualTracks)
    {
        const juce::File destDir = opts.destinationFileOrFolder;
        if (destDir == juce::File() || destDir.createDirectory().failed())
        {
            res.errorMessage = "Nije moguce stvoriti mapu za stems eksport.";
            return res;
        }
        if (snap.tracks.empty())
        {
            res.errorMessage = "Projekt nema traka za eksport.";
            return res;
        }

        const size_t totalTracks = snap.tracks.size();
        for (size_t i = 0; i < totalTracks; ++i)
        {
            if (cancelFlag.load(std::memory_order_relaxed))
            {
                res.cancelled = true;
                res.summary = "Eksport prekinut od strane korisnika.";
                return res;
            }

            Project stemProj = snap;
            stemProj.dimSoloEnabled = false; // True hard solo for isolated stems!
            for (size_t j = 0; j < stemProj.tracks.size(); ++j)
            {
                stemProj.tracks[j].muted = (j != i);
                stemProj.tracks[j].soloed = (j == i);
            }

            const auto numPrefix = juce::String(static_cast<int>(i) + 1).paddedLeft('0', 2);
            const auto stemName = FileUtils::sanitizeFileName(numPrefix + "_" + snap.tracks[i].name);
            const juce::File stemFile = destDir.getChildFile(stemName + ext);

            juce::String err;
            const bool ok = renderSinglePass(stemProj, opts, stemFile, cancelFlag, [&](float p) {
                if (onProgress)
                {
                    const float overall = (static_cast<float>(i) + p) / static_cast<float>(totalTracks);
                    onProgress(overall, "Eksport stema " + juce::String(static_cast<int>(i) + 1) + "/"
                                      + juce::String(static_cast<int>(totalTracks)) + ": " + snap.tracks[i].name);
                }
            }, err);

            if (cancelFlag.load(std::memory_order_relaxed))
            {
                stemFile.deleteFile();
                res.cancelled = true;
                res.summary = "Eksport prekinut od strane korisnika.";
                return res;
            }
            if (!ok)
            {
                res.errorMessage = err;
                return res;
            }
            ++res.filesWritten;
        }

        res.ok = true;
        res.summary = "Uspjesno eksportirano " + juce::String(res.filesWritten) + " stem traka u " + destDir.getFullPathName();
        return res;
    }

    // Single mixdown or loop/range export
    juce::File destFile = opts.destinationFileOrFolder;
    if (!destFile.hasFileExtension(ext))
        destFile = destFile.withFileExtension(ext);

    juce::String err;
    const bool ok = renderSinglePass(snap, opts, destFile, cancelFlag, [&](float p) {
        if (onProgress)
            onProgress(p, opts.realTimeRender ? "Real-time render u tijeku..." : "Offline render u tijeku...");
    }, err);

    if (cancelFlag.load(std::memory_order_relaxed))
    {
        res.cancelled = true;
        res.summary = "Eksport prekinut od strane korisnika.";
        return res;
    }
    if (!ok)
    {
        res.errorMessage = err;
        return res;
    }

    res.ok = true;
    res.filesWritten = 1;
    res.summary = "Uspjesno eksportirano: " + destFile.getFullPathName();
    return res;
}

// =============================================================================
// Export Standard Type-1 MIDI File (.mid)
// =============================================================================
bool ExportService::exportMidiFile(const Project& project, const juce::File& destMidiFile, juce::String& errorOut)
{
    constexpr int kPpq = 960;
    juce::MidiFile mf;
    mf.setTicksPerQuarterNote(kPpq);

    // Track 0: Tempo Map, Time Signature & Markers
    juce::MidiMessageSequence metaTrack;
    metaTrack.addEvent(juce::MidiMessage::timeSignatureMetaEvent(project.timeSigNumerator, project.timeSigDenominator), 0.0);

    if (project.tempoMap.empty())
    {
        metaTrack.addEvent(juce::MidiMessage::tempoMetaEvent(static_cast<int>(std::round(60000000.0 / std::clamp(project.bpm, 20.0, 300.0)))), 0.0);
    }
    else
    {
        for (const auto& te : project.tempoMap)
        {
            const int usPerQuarter = static_cast<int>(std::round(60000000.0 / std::clamp(te.bpm, 20.0, 300.0)));
            metaTrack.addEvent(juce::MidiMessage::tempoMetaEvent(usPerQuarter), te.beat * kPpq);
        }
    }

    for (const auto& m : project.markers)
        metaTrack.addEvent(juce::MidiMessage::textMetaEvent(6, m.name), m.beat * kPpq);

    metaTrack.updateMatchedPairs();
    mf.addTrack(metaTrack);

    // Each MIDI/Drum/Guitar track with MIDI clips
    int nextMelodyChannel = 1;
    for (const auto& tr : project.tracks)
    {
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::textMetaEvent(3, tr.name), 0.0);

        const int midiCh = (tr.type == TrackType::Drum) ? 10 : nextMelodyChannel;
        if (tr.type != TrackType::Drum)
        {
            ++nextMelodyChannel;
            if (nextMelodyChannel == 10) ++nextMelodyChannel;
            if (nextMelodyChannel > 16) nextMelodyChannel = 1;
        }

        bool hasNotes = false;
        for (const auto& clip : tr.arrangementClips)
        {
            if (clip.type != ClipType::Midi || clip.muted || clip.notes.empty())
                continue;

            const double loopLen = clip.looping ? std::max(0.25, clip.loopLengthBeats) : std::max(0.25, clip.lengthBeats);
            const int reps = clip.looping ? static_cast<int>(std::ceil(clip.lengthBeats / loopLen)) : 1;

            for (int rep = 0; rep < reps; ++rep)
            {
                for (const auto& n : clip.notes)
                {
                    const double absStart = clip.startBeat + rep * loopLen + n.startBeat;
                    if (absStart >= clip.startBeat + clip.lengthBeats - 1e-4)
                        continue;
                    const double absEnd = std::min(clip.startBeat + clip.lengthBeats, absStart + n.lengthBeats);
                    const uint8_t vel = static_cast<uint8_t>(std::clamp(static_cast<int>(std::round(n.velocity * 127.0f)), 1, 127));
                    seq.addEvent(juce::MidiMessage::noteOn(midiCh, std::clamp(n.pitch, 0, 127), vel), absStart * kPpq);
                    seq.addEvent(juce::MidiMessage::noteOff(midiCh, std::clamp(n.pitch, 0, 127)), absEnd * kPpq);
                    hasNotes = true;
                }
            }
        }

        if (hasNotes)
        {
            seq.sort();
            seq.updateMatchedPairs();
            mf.addTrack(seq);
        }
    }

    juce::MemoryOutputStream memOut;
    if (!mf.writeTo(memOut, 1))
    {
        errorOut = "Neuspjelo generiranje MIDI datoteke.";
        return false;
    }

    const auto target = destMidiFile.hasFileExtension(".mid") ? destMidiFile : destMidiFile.withFileExtension(".mid");
    return FileUtils::atomicWriteBinaryFile(target, memOut.getData(), memOut.getDataSize(), errorOut);
}

} // namespace sluga
