#include "services/ImportService.h"
#include "model/ProjectSerializer.h"
#include "services/FileUtils.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace sluga
{

ImportService::ImportService(AudioEngine& engine,
                             ProjectManager& pm,
                             PreferencesManager& prefs)
    : audioEngine(engine), projectManager(pm), preferences(prefs)
{
    formatManager.registerBasicFormats();
}

std::shared_ptr<juce::AudioBuffer<float>> ImportService::resampleBuffer(const juce::AudioBuffer<float>& source,
                                                                        double sourceRate,
                                                                        double targetRate)
{
    const int numCh = source.getNumChannels();
    const int srcSamples = source.getNumSamples();
    if (numCh <= 0 || srcSamples <= 0 || std::abs(sourceRate - targetRate) < 1.0)
        return std::make_shared<juce::AudioBuffer<float>>(source);

    const double ratio = sourceRate / targetRate;
    const int dstSamples = std::max(1, static_cast<int>(std::ceil(static_cast<double>(srcSamples) / ratio)));
    auto out = std::make_shared<juce::AudioBuffer<float>>(numCh, dstSamples);

    for (int ch = 0; ch < numCh; ++ch)
    {
        juce::LagrangeInterpolator interp;
        interp.reset();
        interp.process(ratio, source.getReadPointer(ch), out->getWritePointer(ch), dstSamples);
    }
    return out;
}

bool ImportService::writeWavFileAtomic(const juce::AudioBuffer<float>& buffer,
                                       double sampleRate,
                                       int bitDepth,
                                       const juce::File& destFile,
                                       juce::String& errorOut)
{
    destFile.getParentDirectory().createDirectory();
    const juce::File tmpFile = destFile.getParentDirectory().getChildFile("." + destFile.getFileName() + ".tmp.wav");
    tmpFile.deleteFile();

    {
        auto outStream = tmpFile.createOutputStream();
        if (!outStream || !outStream->openedOk())
        {
            errorOut = FileUtils::diagnoseWriteFailure(destFile);
            return false;
        }
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> baseStream(outStream.release());
        auto writer = wav.createWriterFor(
            baseStream,
            juce::AudioFormatWriterOptions()
                .withSampleRate(sampleRate)
                .withNumChannels(buffer.getNumChannels())
                .withBitsPerSample((bitDepth == 16 || bitDepth == 32) ? bitDepth : 24));
        if (!writer)
        {
            errorOut = "Nije moguce inicijalizirati WAV pisac za " + destFile.getFileName();
            tmpFile.deleteFile();
            return false;
        }
        writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
    }

    juce::MemoryBlock bytes;
    if (!tmpFile.loadFileAsData(bytes))
    {
        tmpFile.deleteFile();
        errorOut = "Neuspjelo citanje privremene WAV datoteke.";
        return false;
    }
    tmpFile.deleteFile();
    return FileUtils::atomicWriteBinaryFile(destFile, bytes.getData(), bytes.getSize(), errorOut);
}

ImportResult ImportService::importAudioFilesSync(const std::vector<juce::File>& files, const ImportAudioOptions& opts)
{
    ImportResult res;
    if (files.empty())
    {
        res.errorMessage = "Nijedna audio datoteka nije odabrana.";
        return res;
    }

    const Project snap = audioEngine.getProjectCopy();
    const double targetSR = snap.sampleRate > 0.0 ? snap.sampleRate : 48000.0;
    const int targetBits = (snap.bitDepth == 16 || snap.bitDepth == 32) ? snap.bitDepth : 24;
    const juce::File projectDir = projectManager.getCurrentProjectDirectory();
    const juce::File audioDir = (projectDir != juce::File()) ? projectDir.getChildFile("Audio") : juce::File();

    struct DecodedImport
    {
        juce::String clipName;
        AudioBufferData data;
        double lengthBeats = 4.0;
    };

    std::vector<DecodedImport> decodedItems;
    juce::StringArray warnings;

    for (const auto& file : files)
    {
        if (!file.existsAsFile())
        {
            warnings.add("Datoteka ne postoji: " + file.getFileName());
            continue;
        }

        std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
        if (!reader)
        {
            warnings.add("Nepodrzan ili ostecen audio format: " + file.getFileName());
            continue;
        }

        const int numCh = std::clamp(static_cast<int>(reader->numChannels), 1, 2);
        const int numSamp = static_cast<int>(std::min<juce::int64>(reader->lengthInSamples, 192000LL * 600LL));
        auto rawBuf = std::make_shared<juce::AudioBuffer<float>>(numCh, std::max(1, numSamp));
        reader->read(rawBuf.get(), 0, numSamp, 0, true, numCh > 1);

        const double srcSR = reader->sampleRate > 0.0 ? reader->sampleRate : targetSR;
        const bool needsResample = opts.convertSampleRate && std::abs(srcSR - targetSR) > 1.0;

        auto finalBuf = needsResample ? resampleBuffer(*rawBuf, srcSR, targetSR) : rawBuf;
        const double finalSR = needsResample ? targetSR : srcSR;

        juce::File storedFile = file;
        if (opts.copyToProjectAudioFolder && audioDir != juce::File())
        {
            audioDir.createDirectory();
            juce::String ioErr;
            if (needsResample)
            {
                storedFile = FileUtils::makeUniqueChildFile(audioDir, file.getFileNameWithoutExtension(), ".wav");
                if (!writeWavFileAtomic(*finalBuf, finalSR, targetBits, storedFile, ioErr))
                {
                    res.errorMessage = ioErr;
                    return res;
                }
            }
            else
            {
                storedFile = FileUtils::makeUniqueChildFile(audioDir, file.getFileNameWithoutExtension(), file.getFileExtension());
                if (!FileUtils::safeCopyFile(file, storedFile, ioErr))
                {
                    res.errorMessage = ioErr;
                    return res;
                }
            }
        }

        DecodedImport item;
        item.clipName = file.getFileNameWithoutExtension();
        item.data.buffer = finalBuf;
        item.data.sampleRate = finalSR;
        item.data.sourceFilePath = (projectDir != juce::File())
            ? FileUtils::makeRelativeIfInside(storedFile, projectDir)
            : storedFile.getFullPathName();
        item.data.rebuildPeaks(256);

        const double seconds = static_cast<double>(finalBuf->getNumSamples()) / finalSR;
        item.lengthBeats = std::max(0.5, seconds * (snap.bpm / 60.0));
        decodedItems.push_back(std::move(item));
    }

    if (decodedItems.empty())
    {
        res.errorMessage = warnings.isEmpty() ? "Nijedna audio datoteka nije uspjesno ucitana." : warnings.joinIntoString("\n");
        return res;
    }

    audioEngine.mutateProject([&](Project& p) {
        double cursorBeat = std::max(0.0, opts.insertAtBeat);
        for (auto& item : decodedItems)
        {
            int destIdx = opts.targetTrackIndex;
            if (opts.separateTrackPerFile || destIdx < 0 || destIdx >= static_cast<int>(p.tracks.size()))
            {
                Track tr = Track::makeNew(TrackType::Audio, static_cast<int>(p.tracks.size()));
                tr.name = item.clipName;
                p.tracks.push_back(std::move(tr));
                destIdx = static_cast<int>(p.tracks.size()) - 1;
            }

            auto& tr = p.tracks[static_cast<size_t>(destIdx)];
            Clip c;
            c.id = makeUniqueId("aud");
            c.name = item.clipName;
            c.type = ClipType::Audio;
            c.startBeat = opts.separateTrackPerFile ? std::max(0.0, opts.insertAtBeat) : cursorBeat;
            c.startTimeSeconds = audioEngine.getTempoMapCopy().beatToSeconds(c.startBeat);
            c.lengthBeats = item.lengthBeats;
            c.loopLengthBeats = item.lengthBeats;
            c.looping = false;
            c.colour = tr.colour;
            c.audio = std::move(item.data);
            c.initializeWarpFromAudio(p.bpm, true);
            tr.arrangementClips.push_back(std::move(c));

            if (!opts.separateTrackPerFile)
                cursorBeat += item.lengthBeats;
        }
    });

    res.ok = true;
    res.importedCount = static_cast<int>(decodedItems.size());
    res.summary = "Uvezeno audio datoteka: " + juce::String(res.importedCount)
                + (warnings.isEmpty() ? "" : (" (upozorenja: " + juce::String(warnings.size()) + ")"));
    return res;
}

void ImportService::importAudioFilesAsync(const std::vector<juce::File>& files,
                                          const ImportAudioOptions& opts,
                                          std::function<void(ImportResult)> onDone)
{
    workerPool.addJob([this, files, opts, cb = std::move(onDone)]() mutable {
        auto res = importAudioFilesSync(files, opts);
        juce::MessageManager::callAsync([res = std::move(res), cb = std::move(cb)]() mutable {
            if (cb) cb(std::move(res));
        });
    });
}

// =============================================================================
// 2. Import MIDI File (.mid/.midi) with Tempo Map & Channel Split
// =============================================================================
ImportResult ImportService::importMidiFileSync(const juce::File& midiFile, const ImportMidiOptions& opts)
{
    ImportResult res;
    if (!midiFile.existsAsFile())
    {
        res.errorMessage = "MIDI datoteka ne postoji: " + midiFile.getFullPathName();
        return res;
    }

    auto inStream = midiFile.createInputStream();
    if (!inStream)
    {
        res.errorMessage = "Nije moguce otvoriti MIDI datoteku: " + midiFile.getFileName();
        return res;
    }

    juce::MidiFile mf;
    if (!mf.readFrom(*inStream))
    {
        res.errorMessage = "MIDI datoteka je ostecena ili neispravnog formata: " + midiFile.getFileName();
        return res;
    }

    const short timeFormat = mf.getTimeFormat();
    const double ticksPerBeat = (timeFormat > 0) ? static_cast<double>(timeFormat) : 480.0;

    // Optionally archive a copy inside Project/MIDI/
    const auto projDir = projectManager.getCurrentProjectDirectory();
    if (opts.copyToProjectMidiFolder && projDir != juce::File())
    {
        const auto midiDir = projDir.getChildFile("MIDI");
        midiDir.createDirectory();
        juce::String ignored;
        FileUtils::safeCopyFile(midiFile, FileUtils::makeUniqueChildFile(midiDir, midiFile.getFileNameWithoutExtension(), ".mid"), ignored);
    }

    // Extract tempo map & time signature
    std::vector<TempoEvent> extractedTempos;
    int importedTimeSigNum = 0;
    int importedTimeSigDen = 0;

    struct ParsedMidiTrack
    {
        juce::String name;
        int channel = 1; // 1..16 (10 = drums)
        std::vector<MidiNote> notes;
    };

    std::vector<ParsedMidiTrack> parsedTracks;

    for (int t = 0; t < mf.getNumTracks(); ++t)
    {
        const auto* seq = mf.getTrack(t);
        if (!seq) continue;

        juce::String trackName = midiFile.getFileNameWithoutExtension() + " Trk " + juce::String(t + 1);
        std::map<int, std::vector<MidiNote>> notesByChannel;

        // Track active note-ons by (channel, pitch)
        struct PendingNote { double startBeat; float vel; };
        std::map<std::pair<int, int>, PendingNote> activeNotes;

        for (int i = 0; i < seq->getNumEvents(); ++i)
        {
            const auto& msg = seq->getEventPointer(i)->message;
            const double beat = std::max(0.0, msg.getTimeStamp() / ticksPerBeat);

            if (msg.isTrackNameEvent())
            {
                const auto n = msg.getTextFromTextMetaEvent().trim();
                if (n.isNotEmpty()) trackName = n;
            }
            else if (msg.isTempoMetaEvent())
            {
                const double secPerQuarter = msg.getTempoSecondsPerQuarterNote();
                if (secPerQuarter > 0.01)
                    extractedTempos.push_back({ beat, std::clamp(60.0 / secPerQuarter, 20.0, 300.0) });
            }
            else if (msg.isTimeSignatureMetaEvent())
            {
                int num = 4, den = 4;
                msg.getTimeSignatureInfo(num, den);
                if (importedTimeSigNum == 0)
                {
                    importedTimeSigNum = std::clamp(num, 1, 16);
                    importedTimeSigDen = den;
                }
            }
            else if (msg.isNoteOn())
            {
                const int ch = msg.getChannel();
                const int pitch = msg.getNoteNumber();
                activeNotes[{ ch, pitch }] = { beat, std::clamp(msg.getFloatVelocity(), 0.05f, 1.0f) };
            }
            else if (msg.isNoteOff())
            {
                const int ch = msg.getChannel();
                const int pitch = msg.getNoteNumber();
                auto it = activeNotes.find({ ch, pitch });
                if (it != activeNotes.end())
                {
                    MidiNote n;
                    n.startBeat = it->second.startBeat;
                    n.lengthBeats = std::max(0.0625, beat - it->second.startBeat);
                    n.pitch = pitch;
                    n.velocity = it->second.vel;
                    notesByChannel[opts.splitChannelsToTracks ? ch : 1].push_back(n);
                    activeNotes.erase(it);
                }
            }
        }

        // Close any dangling note-ons cleanly
        for (const auto& [key, pend] : activeNotes)
        {
            MidiNote n;
            n.startBeat = pend.startBeat;
            n.lengthBeats = 0.5;
            n.pitch = key.second;
            n.velocity = pend.vel;
            notesByChannel[opts.splitChannelsToTracks ? key.first : 1].push_back(n);
        }

        for (auto& [ch, notes] : notesByChannel)
        {
            if (notes.empty()) continue;
            ParsedMidiTrack pmt;
            pmt.channel = ch;
            pmt.name = (notesByChannel.size() > 1) ? (trackName + " Ch " + juce::String(ch)) : trackName;
            pmt.notes = std::move(notes);
            parsedTracks.push_back(std::move(pmt));
        }
    }

    if (parsedTracks.empty())
    {
        res.errorMessage = "MIDI datoteka ne sadrzi nijednu notu.";
        return res;
    }

    audioEngine.mutateProject([&](Project& p) {
        if (opts.importTempoMap && !extractedTempos.empty())
        {
            std::sort(extractedTempos.begin(), extractedTempos.end(), [](const TempoEvent& a, const TempoEvent& b) {
                return a.beat < b.beat;
            });
            p.bpm = extractedTempos.front().bpm;
            p.tempoMap = extractedTempos;
        }
        if (opts.importTempoMap && importedTimeSigNum > 0)
        {
            p.timeSigNumerator = importedTimeSigNum;
            p.timeSigDenominator = importedTimeSigDen;
        }

        for (size_t i = 0; i < parsedTracks.size(); ++i)
        {
            const auto& pt = parsedTracks[i];
            int destIdx = opts.targetTrackIndex;
            if (opts.splitChannelsToTracks || i > 0 || destIdx < 0 || destIdx >= static_cast<int>(p.tracks.size()))
            {
                const TrackType tt = (pt.channel == 10) ? TrackType::Drum : TrackType::Midi;
                Track tr = Track::makeNew(tt, static_cast<int>(p.tracks.size()));
                tr.name = pt.name;
                p.tracks.push_back(std::move(tr));
                destIdx = static_cast<int>(p.tracks.size()) - 1;
            }

            auto& tr = p.tracks[static_cast<size_t>(destIdx)];
            double maxEnd = 4.0;
            for (const auto& n : pt.notes)
                maxEnd = std::max(maxEnd, n.startBeat + n.lengthBeats);
            const double clipLen = std::max(4.0, std::ceil(maxEnd / 4.0) * 4.0);

            Clip c;
            c.id = makeUniqueId("mid");
            c.name = pt.name;
            c.type = ClipType::Midi;
            c.startBeat = std::max(0.0, opts.insertAtBeat);
            c.lengthBeats = clipLen;
            c.loopLengthBeats = clipLen;
            c.looping = false;
            c.colour = tr.colour;
            c.notes = pt.notes;
            tr.arrangementClips.push_back(std::move(c));
        }
    });

    res.ok = true;
    res.importedCount = static_cast<int>(parsedTracks.size());
    res.summary = "Uvezen MIDI (" + juce::String(res.importedCount) + " traka"
                + (opts.importTempoMap && !extractedTempos.empty() ? (", tempo " + juce::String(extractedTempos.front().bpm, 1) + " BPM") : "")
                + ").";
    return res;
}

void ImportService::importMidiFileAsync(const juce::File& midiFile,
                                        const ImportMidiOptions& opts,
                                        std::function<void(ImportResult)> onDone)
{
    workerPool.addJob([this, midiFile, opts, cb = std::move(onDone)]() mutable {
        auto res = importMidiFileSync(midiFile, opts);
        juce::MessageManager::callAsync([res = std::move(res), cb = std::move(cb)]() mutable {
            if (cb) cb(std::move(res));
        });
    });
}

// =============================================================================
// 3. Import Tracks from Another .sluga Project
// =============================================================================
bool ImportService::inspectExternalProjectTracks(const juce::File& otherProjectFile,
                                                 std::vector<ExternalTrackSummary>& outTracks,
                                                 juce::String& errorOut) const
{
    outTracks.clear();
    Project other;
    if (!ProjectSerializer::loadFromFile(otherProjectFile, other, &errorOut))
        return false;

    for (size_t i = 0; i < other.tracks.size(); ++i)
    {
        const auto& t = other.tracks[i];
        outTracks.push_back({
            static_cast<int>(i), t.name, t.type, static_cast<int>(t.arrangementClips.size())
        });
    }
    return true;
}

ImportResult ImportService::importTracksFromProjectSync(const juce::File& otherProjectFile,
                                                        const std::vector<int>& selectedTrackIndices,
                                                        bool copyAudioMedia)
{
    ImportResult res;
    Project other;
    if (!ProjectSerializer::loadFromFile(otherProjectFile, other, &res.errorMessage))
        return res;

    const juce::File otherDir = otherProjectFile.getParentDirectory();
    const juce::File curDir = projectManager.getCurrentProjectDirectory();
    const juce::File curAudioDir = (curDir != juce::File()) ? curDir.getChildFile("Audio") : juce::File();

    std::vector<Track> importedTracks;
    for (int idx : selectedTrackIndices)
    {
        if (idx < 0 || idx >= static_cast<int>(other.tracks.size()))
            continue;

        Track tr = other.tracks[static_cast<size_t>(idx)];
        tr.id = makeUniqueId("trk");
        for (auto& d : tr.devices) d.id = makeUniqueId("dev");

        auto handleClip = [&](Clip& c) {
            c.id = makeUniqueId("clip");
            if (c.type != ClipType::Audio || c.audio.sourceFilePath.isEmpty())
                return;
            const auto srcFile = FileUtils::resolveMediaPath(c.audio.sourceFilePath, otherDir);
            if (!srcFile.existsAsFile())
                return;

            juce::File finalFile = srcFile;
            if (copyAudioMedia && curAudioDir != juce::File())
            {
                curAudioDir.createDirectory();
                finalFile = FileUtils::makeUniqueChildFile(curAudioDir, srcFile.getFileNameWithoutExtension(), srcFile.getFileExtension());
                juce::String err;
                if (!FileUtils::safeCopyFile(srcFile, finalFile, err))
                    finalFile = srcFile;
            }
            audioEngine.loadAudioFile(finalFile, c.audio);
            c.audio.sourceFilePath = (curDir != juce::File())
                ? FileUtils::makeRelativeIfInside(finalFile, curDir)
                : finalFile.getFullPathName();
        };

        for (auto& c : tr.arrangementClips) handleClip(c);
        for (auto& opt : tr.sessionClips) if (opt) handleClip(*opt);

        importedTracks.push_back(std::move(tr));
    }

    if (importedTracks.empty())
    {
        res.errorMessage = "Nijedna traka nije odabrana za uvoz.";
        return res;
    }

    audioEngine.mutateProject([&](Project& p) {
        for (auto& t : importedTracks)
            p.tracks.push_back(std::move(t));
    });

    res.ok = true;
    res.importedCount = static_cast<int>(importedTracks.size());
    res.summary = "Uvezeno traka iz projekta '" + otherProjectFile.getFileNameWithoutExtension() + "': " + juce::String(res.importedCount);
    return res;
}

void ImportService::importTracksFromProjectAsync(const juce::File& otherProjectFile,
                                                 const std::vector<int>& selectedTrackIndices,
                                                 bool copyAudioMedia,
                                                 std::function<void(ImportResult)> onDone)
{
    workerPool.addJob([this, otherProjectFile, selectedTrackIndices, copyAudioMedia, cb = std::move(onDone)]() mutable {
        auto res = importTracksFromProjectSync(otherProjectFile, selectedTrackIndices, copyAudioMedia);
        juce::MessageManager::callAsync([res = std::move(res), cb = std::move(cb)]() mutable {
            if (cb) cb(std::move(res));
        });
    });
}

// =============================================================================
// 4. Import Audio from Video (via FFmpeg CLI)
// =============================================================================
juce::String ImportService::resolveFfmpegExecutable() const
{
    const auto custom = preferences.get().ffmpegExecutablePath.trim();
    if (custom.isNotEmpty() && juce::File(custom).existsAsFile())
        return custom;

#if JUCE_WINDOWS
    const char* candidates[3] = {
        "ffmpeg.exe",
        "C:\\ffmpeg\\bin\\ffmpeg.exe",
        "C:\\Program Files\\ffmpeg\\bin\\ffmpeg.exe"
    };
    for (const char* c : candidates)
    {
        if (juce::String(c).contains(":\\") && juce::File(c).existsAsFile())
            return c;
    }
    return "ffmpeg";
#else
    return "ffmpeg";
#endif
}

ImportResult ImportService::importAudioFromVideoSync(const juce::File& videoFile, const ImportAudioOptions& opts)
{
    ImportResult res;
    if (!videoFile.existsAsFile())
    {
        res.errorMessage = "Video datoteka ne postoji: " + videoFile.getFullPathName();
        return res;
    }

    const auto ffmpeg = resolveFfmpegExecutable();
    const auto proj = audioEngine.getProjectCopy();
    const int targetSR = static_cast<int>(proj.sampleRate > 0.0 ? proj.sampleRate : 48000.0);

    const auto projDir = projectManager.getCurrentProjectDirectory();
    const auto outDir = (projDir != juce::File())
        ? projDir.getChildFile("Audio")
        : juce::File::getSpecialLocation(juce::File::tempDirectory);
    outDir.createDirectory();

    const juce::File extractedWav = FileUtils::makeUniqueChildFile(outDir, videoFile.getFileNameWithoutExtension() + "_audio", ".wav");

    juce::ChildProcess proc;
    juce::StringArray args {
        ffmpeg, "-y", "-i", videoFile.getFullPathName(),
        "-vn", "-acodec", "pcm_s24le", "-ar", juce::String(targetSR), "-ac", "2",
        extractedWav.getFullPathName()
    };

    if (!proc.start(args))
    {
        res.errorMessage = "FFmpeg nije pronadjen u sustavu. Instaliraj FFmpeg (npr. 'winget install Gyan.FFmpeg') "
                           "ili postavi putanju do ffmpeg.exe u File -> Preferences...";
        return res;
    }

    const auto output = proc.readAllProcessOutput();
    if (!proc.waitForProcessToFinish(120000) || proc.getExitCode() != 0 || !extractedWav.existsAsFile())
    {
        extractedWav.deleteFile();
        res.errorMessage = "Izvlacenje audija iz videa nije uspjelo (provjeri ima li video audio zapis).\n" + output.substring(0, 300);
        return res;
    }

    ImportAudioOptions finalOpts = opts;
    finalOpts.copyToProjectAudioFolder = false; // already written directly to project Audio/ folder
    finalOpts.convertSampleRate = false;        // already extracted at project sample rate
    return importAudioFilesSync({ extractedWav }, finalOpts);
}

void ImportService::importAudioFromVideoAsync(const juce::File& videoFile,
                                              const ImportAudioOptions& opts,
                                              std::function<void(ImportResult)> onDone)
{
    workerPool.addJob([this, videoFile, opts, cb = std::move(onDone)]() mutable {
        auto res = importAudioFromVideoSync(videoFile, opts);
        juce::MessageManager::callAsync([res = std::move(res), cb = std::move(cb)]() mutable {
            if (cb) cb(std::move(res));
        });
    });
}

} // namespace sluga
