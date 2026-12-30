#include "engine/AudioEngine.h"
#include "model/ProjectSerializer.h"
#include "services/FileUtils.h"
#include "services/PreferencesManager.h"

#include <algorithm>
#include <cmath>

namespace sluga
{

namespace
{
inline double wrapBeat(double beat, double loopLen)
{
    if (loopLen <= 1e-6)
        return 0.0;
    double r = std::fmod(beat, loopLen);
    if (r < 0.0)
        r += loopLen;
    return r;
}

bool beatInRange(double target, double a, double b)
{
    return target >= a && target < b;
}
} // namespace

// =============================================================================
// TrackRuntime
// =============================================================================
void AudioEngine::TrackRuntime::prepare(double sr, int blockSize, StretchQualityMode quality)
{
    polySynth.prepare(sr, blockSize);
    drumRack.prepare(sr, blockSize);

    for (auto& player : arrangementWarpPlayers)
        player.prepare(sr, blockSize, quality);
    arrangementPlayerHashes.fill(0);
    for (auto& id : arrangementPlayerIds)
        id.clear();
    activeArrangementPlayerCount = 0;

    sessionWarpPlayer.prepare(sr, blockSize, quality);
    sessionPlayerHash = 0;
    sessionPlayerClipId.clear();

    resetAllNotes();
}

void AudioEngine::TrackRuntime::resetAllNotes()
{
    polySynth.allNotesOff();
    drumRack.allNotesOff();
    activeNotes.fill(false);
}

void AudioEngine::TrackRuntime::resetWarpPlayers() noexcept
{
    for (int i = 0; i < activeArrangementPlayerCount && i < kMaxArrangementWarpPlayers; ++i)
        arrangementWarpPlayers[static_cast<size_t>(i)].resetPlaybackState();
    sessionWarpPlayer.resetPlaybackState();
}

// =============================================================================
// AudioEngine lifecycle
// =============================================================================
AudioEngine::AudioEngine(bool enableStretchCache)
{
    stretchCache.setEnabled(enableStretchCache);
    formatManager.registerBasicFormats();
    metroDrumDeviceState = DeviceState::makeDefault(DeviceType::DrumRack);
    project = Project::createDefaultDemoProject();
    prepareOffline(48000.0, 512, StretchQualityMode::RealTime);
}

AudioEngine::~AudioEngine()
{
    stretchCacheAlive->store(false, std::memory_order_release);
    stretchCache.shutdown();
    shutdownAudioDevice();
}

void AudioEngine::setStretchCacheEnabled(bool enabled)
{
    stretchCache.setEnabled(enabled);
    const juce::ScopedLock sl(projectLock);
    if (!enabled)
    {
        for (auto& rt : runtimes)
        {
            for (int i = 0; i < kMaxArrangementWarpPlayers; ++i)
                rt->arrangementWarpPlayers[static_cast<size_t>(i)].clearHqCacheBuffer();
            rt->sessionWarpPlayer.clearHqCacheBuffer();
        }
    }
    else
    {
        syncWarpPlayersFromProject(currentWarpQuality);
    }
}

void AudioEngine::setStretchCacheDirectory(const juce::File& dir)
{
    stretchCache.setCacheDirectory(dir);
}

void AudioEngine::setStretchCacheMaxSizeMb(int maxMb)
{
    stretchCache.setMaxDiskSizeMb(maxMb);
}

void AudioEngine::clearStretchCache()
{
    stretchCache.clearAll();
    const juce::ScopedLock sl(projectLock);
    for (auto& rt : runtimes)
    {
        for (int i = 0; i < kMaxArrangementWarpPlayers; ++i)
            rt->arrangementWarpPlayers[static_cast<size_t>(i)].clearHqCacheBuffer();
        rt->sessionWarpPlayer.clearHqCacheBuffer();
    }
}

bool AudioEngine::isClipUsingHqCache(int trackIndex, bool isSession, int clipIndex) const
{
    const juce::ScopedTryLock sl(projectLock);
    if (!sl.isLocked())
        return false;

    if (trackIndex < 0 || trackIndex >= static_cast<int>(runtimes.size())
        || trackIndex >= static_cast<int>(project.tracks.size()))
        return false;

    const auto& rt = *runtimes[static_cast<size_t>(trackIndex)];
    const auto& track = project.tracks[static_cast<size_t>(trackIndex)];
    if (isSession)
        return rt.sessionWarpPlayer.isUsingHqCache();

    if (clipIndex < 0 || clipIndex >= static_cast<int>(track.arrangementClips.size()))
        return false;

    const auto& clipId = track.arrangementClips[static_cast<size_t>(clipIndex)].id;
    for (int i = 0; i < rt.activeArrangementPlayerCount && i < kMaxArrangementWarpPlayers; ++i)
    {
        if (rt.arrangementPlayerIds[static_cast<size_t>(i)] == clipId)
            return rt.arrangementWarpPlayers[static_cast<size_t>(i)].isUsingHqCache();
    }
    return false;
}

juce::String AudioEngine::initializeAudioDevice(const AppPreferences* savedPrefs)
{
    if (audioDeviceStarted)
        return {};

    juce::String notice;
    juce::String err;

    // 1. If user previously saved a preferred audio/ASIO driver & device, try restoring it first!
    if (savedPrefs != nullptr && savedPrefs->audioDeviceType.isNotEmpty())
    {
        err = applyAudioPreferences(*savedPrefs);
        if (err.isNotEmpty())
        {
            notice = "Spremljeni audio/ASIO uredjaj nije dostupan (" + err + ") — prebaceno na zadani uredjaj.";
            err.clear();
        }
    }

    // 2. Fallback to system default device (2 in / 2 out -> 0 in / 2 out)
    if (deviceManager.getCurrentAudioDevice() == nullptr)
    {
        err = deviceManager.initialiseWithDefaultDevices(2, 2);
        if (err.isNotEmpty())
            err = deviceManager.initialiseWithDefaultDevices(0, 2);
    }

    if (err.isEmpty() && deviceManager.getCurrentAudioDevice() != nullptr)
    {
        deviceManager.addAudioCallback(this);
        for (const auto& info : juce::MidiInput::getAvailableDevices())
        {
            deviceManager.setMidiInputDeviceEnabled(info.identifier, true);
            deviceManager.addMidiInputDeviceCallback(info.identifier, this);
        }
        audioDeviceStarted = true;
    }

    return err.isNotEmpty() ? err : notice;
}

juce::String AudioEngine::applyAudioPreferences(const AppPreferences& prefs)
{
    if (prefs.audioDeviceType.isEmpty())
        return {};

    // Ensure device types are populated (ASIO, Windows Audio, DirectSound, ALSA, etc.)
    const auto& types = deviceManager.getAvailableDeviceTypes();
    juce::AudioIODeviceType* matchedType = nullptr;
    for (auto* t : types)
    {
        if (t != nullptr && t->getTypeName().equalsIgnoreCase(prefs.audioDeviceType))
        {
            matchedType = t;
            break;
        }
    }
    if (matchedType == nullptr)
        return "Audio driver '" + prefs.audioDeviceType + "' nije pronadjen na ovom sustavu.";

    deviceManager.setCurrentAudioDeviceType(matchedType->getTypeName(), true);

    auto setup = deviceManager.getAudioDeviceSetup();
    if (prefs.audioOutputDeviceName.isNotEmpty())
        setup.outputDeviceName = prefs.audioOutputDeviceName;
    if (prefs.audioInputDeviceName.isNotEmpty())
        setup.inputDeviceName = prefs.audioInputDeviceName;
    if (prefs.audioSampleRate >= 8000.0)
        setup.sampleRate = prefs.audioSampleRate;
    if (prefs.audioBufferSize >= 16)
        setup.bufferSize = prefs.audioBufferSize;
    setup.useDefaultInputChannels = true;
    setup.useDefaultOutputChannels = true;

    const juce::String setupErr = deviceManager.setAudioDeviceSetup(setup, true);
    if (setupErr.isEmpty() && !audioDeviceStarted && deviceManager.getCurrentAudioDevice() != nullptr)
    {
        deviceManager.addAudioCallback(this);
        audioDeviceStarted = true;
    }
    return setupErr;
}

AppPreferences AudioEngine::captureAudioPreferences(const AppPreferences& basePrefs) const
{
    AppPreferences out = basePrefs;
    if (auto* dev = deviceManager.getCurrentAudioDevice())
    {
        const auto activeType = deviceManager.getCurrentAudioDeviceType();
        if (activeType.isNotEmpty())
            out.audioDeviceType = activeType;
        const auto setup = deviceManager.getAudioDeviceSetup();
        if (setup.outputDeviceName.isNotEmpty())
            out.audioOutputDeviceName = setup.outputDeviceName;
        if (setup.inputDeviceName.isNotEmpty())
            out.audioInputDeviceName = setup.inputDeviceName;
        if (dev->getCurrentSampleRate() >= 8000.0)
            out.audioSampleRate = dev->getCurrentSampleRate();
        if (dev->getCurrentBufferSizeSamples() >= 16)
            out.audioBufferSize = dev->getCurrentBufferSizeSamples();
    }
    return out;
}

AudioDeviceStatusInfo AudioEngine::getAudioDeviceStatus() const
{
    AudioDeviceStatusInfo info;
#if JUCE_ASIO
    info.asioCompiledIn = true;
#else
    info.asioCompiledIn = false;
#endif

    auto& nonConstDm = const_cast<juce::AudioDeviceManager&>(deviceManager);
    const auto& types = nonConstDm.getAvailableDeviceTypes();
    for (auto* t : types)
    {
        if (t == nullptr)
            continue;
        info.availableDeviceTypes.add(t->getTypeName());
        if (t->getTypeName().equalsIgnoreCase("ASIO"))
        {
            auto names = t->getDeviceNames();
            if (names.isEmpty())
            {
                t->scanForDevices();
                names = t->getDeviceNames();
            }
            info.availableAsioDevices = names;
            info.asioDriverAvailable = !names.isEmpty();
        }
    }

    info.currentDeviceType = deviceManager.getCurrentAudioDeviceType();
    info.isAsioActive = info.currentDeviceType.equalsIgnoreCase("ASIO");

    if (auto* dev = deviceManager.getCurrentAudioDevice())
    {
        info.currentDeviceName = dev->getName();
        info.sampleRate = dev->getCurrentSampleRate();
        info.bufferSizeSamples = dev->getCurrentBufferSizeSamples();
        info.inputLatencySamples = dev->getInputLatencyInSamples();
        info.outputLatencySamples = dev->getOutputLatencyInSamples();
        info.hasHardwareControlPanel = dev->hasControlPanel();

        const double sr = std::max(8000.0, info.sampleRate);
        const double bufMs = (static_cast<double>(info.bufferSizeSamples) / sr) * 1000.0;
        info.inputLatencyMs = (static_cast<double>(info.inputLatencySamples) / sr) * 1000.0;
        info.outputLatencyMs = (static_cast<double>(info.outputLatencySamples) / sr) * 1000.0;
        info.roundTripLatencyMs = info.inputLatencyMs + info.outputLatencyMs + bufMs;
    }
    else
    {
        info.currentDeviceName = "Offline / Virtual Engine";
        info.sampleRate = currentSampleRate;
        info.bufferSizeSamples = currentBlockSize;
    }

    return info;
}

bool AudioEngine::openAsioControlPanel(juce::String* errorMsg)
{
    auto* dev = deviceManager.getCurrentAudioDevice();
    if (dev == nullptr)
    {
        if (errorMsg) *errorMsg = "Nijedan audio uredjaj trenutno nije aktivan.";
        return false;
    }
    if (!dev->hasControlPanel())
    {
        if (errorMsg) *errorMsg = "Odabrani driver (" + dev->getTypeName() + ") nema hardverski ASIO Control Panel. Odaberi ASIO driver za pristup ASIO postavkama.";
        return false;
    }
    if (!dev->showControlPanel())
    {
        if (errorMsg) *errorMsg = "ASIO Control Panel nije mogao biti otvoren za uredjaj: " + dev->getName();
        return false;
    }
    return true;
}

void AudioEngine::playAudioTestTone()
{
    if (deviceManager.getCurrentAudioDevice() != nullptr)
        deviceManager.playTestSound();
}

void AudioEngine::shutdownAudioDevice()
{
    if (audioDeviceStarted)
    {
        for (const auto& info : juce::MidiInput::getAvailableDevices())
            deviceManager.removeMidiInputDeviceCallback(info.identifier, this);
        deviceManager.removeAudioCallback(this);
        deviceManager.closeAudioDevice();
        audioDeviceStarted = false;
    }
}

void AudioEngine::prepareOffline(double sampleRate, int blockSize, StretchQualityMode quality)
{
    const juce::ScopedLock sl(projectLock);
    currentSampleRate = std::max(8000.0, sampleRate);
    currentBlockSize = std::max(64, blockSize);
    currentWarpQuality = quality;
    transportAnchorResetAtomic.store(true, std::memory_order_relaxed);
    scrubTotalSamplesAtomic.store(std::max(256, static_cast<int>(std::llround(currentSampleRate * 0.045))),
                                  std::memory_order_relaxed);

    metroDrumRack.prepare(currentSampleRate, currentBlockSize);
    pluginHost.prepareAllInstances(currentSampleRate, currentBlockSize);
    mixerEngine.prepare(currentSampleRate, std::max(currentBlockSize, 2048));

    ensureRuntimeCount(project.tracks.size());
    for (auto& rt : runtimes)
        rt->prepare(currentSampleRate, currentBlockSize, currentWarpQuality);

    rebuildTempoMapFromProject();
    syncWarpPlayersFromProject(currentWarpQuality);
    rebuildMixerPlanLocked();
}

void AudioEngine::ensureRuntimeCount(size_t count)
{
    while (runtimes.size() < count)
    {
        auto rt = std::make_unique<TrackRuntime>();
        rt->prepare(currentSampleRate, currentBlockSize, currentWarpQuality);
        runtimes.push_back(std::move(rt));
    }
    mixerEngine.ensureChannelCapacity(count);
}

void AudioEngine::rebuildMixerPlanLocked()
{
    mixerEngine.rebuildPlan(project, pluginHost);
    anySoloActiveAtomic.store(mixerEngine.getPlan().anySoloActive, std::memory_order_relaxed);
    reportedMixerLatencyAtomic.store(mixerEngine.getPlan().mainArrivalLatencySamples, std::memory_order_relaxed);
}

void AudioEngine::rebuildTempoMapFromProject()
{
    if (project.tempoMap.size() > 1)
    {
        std::vector<TempoMapPoint> pts;
        pts.reserve(project.tempoMap.size());
        for (const auto& te : project.tempoMap)
            pts.push_back({ te.beat, te.bpm, te.linearRampToNext });
        activeTempoMap.setPoints(pts);
    }
    else
    {
        const double bpm = std::clamp(project.bpm, kMinProjectBpm, kMaxProjectBpm);
        activeTempoMap.setConstantBpm(bpm);
        if (project.tempoMap.size() == 1)
            project.tempoMap[0].bpm = bpm;
    }
    transportAnchorResetAtomic.store(true, std::memory_order_relaxed);
}

ClipWarpConfig AudioEngine::makeClipWarpConfig(const Clip& clip,
                                               const Track& track,
                                               StretchQualityMode quality,
                                               uint64_t& outCombinedHash) const
{
    ClipWarpConfig cfg;
    cfg.sourceBuffer = clip.audio.buffer;
    cfg.sourceSampleRate = clip.audio.sampleRate > 0.0 ? clip.audio.sampleRate : currentSampleRate;
    cfg.params = clip.warpParams;
    cfg.tempoMode = track.tempoMode;
    cfg.warpEnabled = clip.warpEnabled;
    cfg.muted = clip.muted;
    cfg.startBeat = clip.startBeat;
    cfg.lengthBeats = clip.lengthBeats;
    cfg.loopLengthBeats = clip.loopLengthBeats;
    cfg.looping = clip.looping;
    cfg.startTimeSeconds = clip.startTimeSeconds;
    cfg.sourceBpm = std::clamp(clip.sourceBpm, kMinProjectBpm, kMaxProjectBpm);
    cfg.gainDb = clip.gainDb;
    cfg.fadeInBeats = clip.fadeInBeats;
    cfg.fadeOutBeats = clip.fadeOutBeats;

    if (!clip.warpMap.empty())
    {
        cfg.warpMap = clip.warpMap;
    }
    else if (clip.audio.isValid())
    {
        cfg.warpMap.initializeLinear(clip.audio.buffer->getNumSamples(), cfg.sourceSampleRate, cfg.sourceBpm, 0.0, true);
    }

    cfg.transientSamples.reserve(clip.analysisSummary.transients.size());
    for (const auto& tr : clip.analysisSummary.transients)
        cfg.transientSamples.push_back(tr.samplePosition);

    uint64_t h = clip.computeWarpConfigHash(currentSampleRate, track.tempoMode);
    auto mix = [&h](uint64_t v) noexcept {
        h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    };
    mix(static_cast<uint64_t>(std::llround(clip.startBeat * 1e6)));
    mix(static_cast<uint64_t>(std::llround(clip.lengthBeats * 1e6)));
    mix(static_cast<uint64_t>(std::llround(clip.loopLengthBeats * 1e6)));
    mix(static_cast<uint64_t>(std::llround(clip.startTimeSeconds * 1e6)));
    mix(static_cast<uint64_t>(std::llround(clip.gainDb * 1e3)));
    mix(static_cast<uint64_t>(std::llround(clip.fadeInBeats * 1e5)));
    mix(static_cast<uint64_t>(std::llround(clip.fadeOutBeats * 1e5)));
    mix(clip.looping ? 1ULL : 0ULL);
    mix(clip.muted ? 2ULL : 0ULL);
    mix(static_cast<uint64_t>(quality));
    // Include TempoMap fingerprint so tempo changes invalidate stale player HQ cache slots
    mix(static_cast<uint64_t>(activeTempoMap.getPoints().size()));
    for (const auto& tp : activeTempoMap.getPoints())
    {
        mix(static_cast<uint64_t>(std::llround(tp.beat * 1e6)));
        mix(static_cast<uint64_t>(std::llround(tp.bpm * 1e6)));
        mix(tp.linearRampToNext ? 17ULL : 3ULL);
    }

    cfg.configHash = h;
    outCombinedHash = h;
    return cfg;
}

void AudioEngine::scheduleStretchCacheForSlot(size_t trackIndex,
                                              bool isSession,
                                              int slotIndex,
                                              const juce::String& clipId,
                                              const ClipWarpConfig& cfg)
{
    if (!stretchCache.isEnabled()
        || currentWarpQuality != StretchQualityMode::RealTime
        || !cfg.warpEnabled
        || cfg.tempoMode != TrackTempoMode::Timestretch
        || !cfg.sourceBuffer
        || cfg.sourceBuffer->getNumSamples() <= 0)
    {
        return;
    }

    StretchCacheRequest req;
    req.ownerTag = isSession
        ? ("t" + juce::String(static_cast<int>(trackIndex)) + "_s")
        : ("t" + juce::String(static_cast<int>(trackIndex)) + "_a" + juce::String(slotIndex));
    req.clipConfig = cfg;
    req.tempoMap = activeTempoMap;
    req.outputSampleRate = currentSampleRate;
    req.playerConfigHash = cfg.configHash;

    auto alive = stretchCacheAlive;
    req.onReady = [this, alive, trackIndex, isSession, slotIndex, clipId](
                      std::shared_ptr<const juce::AudioBuffer<float>> hqBuf,
                      double sr,
                      uint64_t expectedHash,
                      StretchCacheKey)
    {
        if (!alive->load(std::memory_order_acquire) || !hqBuf)
            return;

        const juce::ScopedLock sl(projectLock);
        if (!alive->load(std::memory_order_acquire))
            return;
        if (trackIndex >= runtimes.size())
            return;

        auto& rt = *runtimes[trackIndex];
        if (isSession)
        {
            if (rt.sessionPlayerClipId == clipId && rt.sessionPlayerHash == expectedHash)
                rt.sessionWarpPlayer.publishHqCacheBuffer(std::move(hqBuf), sr, expectedHash);
        }
        else if (slotIndex >= 0 && slotIndex < rt.activeArrangementPlayerCount && slotIndex < kMaxArrangementWarpPlayers)
        {
            const auto idx = static_cast<size_t>(slotIndex);
            if (rt.arrangementPlayerIds[idx] == clipId && rt.arrangementPlayerHashes[idx] == expectedHash)
                rt.arrangementWarpPlayers[idx].publishHqCacheBuffer(std::move(hqBuf), sr, expectedHash);
        }
    };

    stretchCache.requestRender(req);
}

void AudioEngine::syncWarpPlayersFromProject(StretchQualityMode quality)
{
    const bool qualityChanged = (quality != currentWarpQuality);
    if (qualityChanged)
    {
        currentWarpQuality = quality;
        for (auto& rt : runtimes)
            rt->prepare(currentSampleRate, currentBlockSize, currentWarpQuality);
    }

    ensureRuntimeCount(project.tracks.size());
    for (size_t ti = 0; ti < project.tracks.size(); ++ti)
    {
        const auto& track = project.tracks[ti];
        auto& rt = *runtimes[ti];

        int slot = 0;
        for (const auto& clip : track.arrangementClips)
        {
            if (clip.type != ClipType::Audio || !clip.audio.isValid())
                continue;
            if (slot >= kMaxArrangementWarpPlayers)
                break;

            uint64_t h = 0;
            auto cfg = makeClipWarpConfig(clip, track, quality, h);
            const auto slotIdx = static_cast<size_t>(slot);
            if (qualityChanged || rt.arrangementPlayerHashes[slotIdx] != h
                || rt.arrangementPlayerIds[slotIdx] != clip.id)
            {
                if (quality == StretchQualityMode::HighQualityOffline)
                    rt.arrangementWarpPlayers[slotIdx].clearHqCacheBuffer();
                rt.arrangementWarpPlayers[slotIdx].publishConfig(cfg);
                rt.arrangementPlayerHashes[slotIdx] = h;
                rt.arrangementPlayerIds[slotIdx] = clip.id;
                if (quality == StretchQualityMode::RealTime)
                    scheduleStretchCacheForSlot(ti, false, slot, clip.id, cfg);
            }
            ++slot;
        }
        // Clear any leftover inactive slots
        for (int i = slot; i < rt.activeArrangementPlayerCount && i < kMaxArrangementWarpPlayers; ++i)
        {
            ClipWarpConfig emptyCfg;
            rt.arrangementWarpPlayers[static_cast<size_t>(i)].clearHqCacheBuffer();
            rt.arrangementWarpPlayers[static_cast<size_t>(i)].publishConfig(emptyCfg);
            rt.arrangementPlayerHashes[static_cast<size_t>(i)] = 0;
            rt.arrangementPlayerIds[static_cast<size_t>(i)].clear();
            stretchCache.cancelOwner("t" + juce::String(static_cast<int>(ti)) + "_a" + juce::String(i));
        }
        rt.activeArrangementPlayerCount = slot;

        // Sync active session clip if it is Audio
        if (track.activeSessionSlot >= 0 && track.activeSessionSlot < kNumSessionScenes
            && track.sessionClips[static_cast<size_t>(track.activeSessionSlot)].has_value())
        {
            const auto& sClip = *track.sessionClips[static_cast<size_t>(track.activeSessionSlot)];
            if (sClip.type == ClipType::Audio && sClip.audio.isValid())
            {
                uint64_t sh = 0;
                auto sCfg = makeClipWarpConfig(sClip, track, quality, sh);
                sCfg.startBeat = 0.0;
                sCfg.looping = true;
                sCfg.loopLengthBeats = std::max(0.5, sClip.loopLengthBeats);
                sCfg.lengthBeats = 1.0e9; // Continuous session loop
                if (qualityChanged || rt.sessionPlayerHash != sh || rt.sessionPlayerClipId != sClip.id)
                {
                    if (quality == StretchQualityMode::HighQualityOffline)
                        rt.sessionWarpPlayer.clearHqCacheBuffer();
                    rt.sessionWarpPlayer.publishConfig(sCfg);
                    rt.sessionPlayerHash = sh;
                    rt.sessionPlayerClipId = sClip.id;
                    if (quality == StretchQualityMode::RealTime)
                        scheduleStretchCacheForSlot(ti, true, 0, sClip.id, sCfg);
                }
            }
        }
    }
}

// =============================================================================
// Project State & Undo/Redo
// =============================================================================
Project AudioEngine::getProjectCopy() const
{
    const juce::ScopedLock sl(projectLock);
    return project;
}

TempoMap AudioEngine::getTempoMapCopy() const
{
    const juce::ScopedLock sl(projectLock);
    return activeTempoMap;
}

MixerExecutionPlan AudioEngine::getMixerPlanCopy() const
{
    const juce::ScopedLock sl(projectLock);
    return mixerEngine.getPlan();
}

void AudioEngine::setProject(const Project& newProject, bool pushUndo, bool resetDirty)
{
    const juce::ScopedLock sl(projectLock);
    if (pushUndo)
        history.pushSnapshot(ProjectSerializer::toJson(project));

    project = newProject;
    ensureRuntimeCount(project.tracks.size());
    for (auto& rt : runtimes)
    {
        rt->resetAllNotes();
        rt->resetWarpPlayers();
    }
    mixerEngine.resetAllDsp();

    const juce::File baseDir = project.projectDirectory.isNotEmpty()
        ? juce::File(project.projectDirectory)
        : juce::File();

    // Reload any referenced audio files that aren't decoded in memory yet & initialize WarpMap if absent
    for (auto& track : project.tracks)
    {
        for (auto& clip : track.arrangementClips)
        {
            if (clip.type == ClipType::Audio && !clip.audio.isValid() && clip.audio.sourceFilePath.isNotEmpty())
            {
                const auto resolved = FileUtils::resolveMediaPath(clip.audio.sourceFilePath, baseDir);
                if (resolved.existsAsFile())
                {
                    const auto savedRel = clip.audio.sourceFilePath;
                    if (loadAudioFile(resolved, clip.audio))
                        clip.audio.sourceFilePath = savedRel;
                }
            }
            if (clip.type == ClipType::Audio && clip.audio.isValid() && clip.warpMap.empty())
                clip.initializeWarpFromAudio(project.bpm, true);
        }

        for (auto& opt : track.sessionClips)
        {
            if (opt && opt->type == ClipType::Audio && !opt->audio.isValid() && opt->audio.sourceFilePath.isNotEmpty())
            {
                const auto resolved = FileUtils::resolveMediaPath(opt->audio.sourceFilePath, baseDir);
                if (resolved.existsAsFile())
                {
                    const auto savedRel = opt->audio.sourceFilePath;
                    if (loadAudioFile(resolved, opt->audio))
                        opt->audio.sourceFilePath = savedRel;
                }
            }
            if (opt && opt->type == ClipType::Audio && opt->audio.isValid() && opt->warpMap.empty())
                opt->initializeWarpFromAudio(project.bpm, true);
        }
    }

    if (selectedTrackIndexAtomic.load() >= static_cast<int>(project.tracks.size()))
        selectedTrackIndexAtomic.store(std::max(0, static_cast<int>(project.tracks.size()) - 1));

    rebuildTempoMapFromProject();
    syncWarpPlayersFromProject(currentWarpQuality);
    rebuildMixerPlanLocked();

    const uint64_t nextRev = projectRevisionAtomic.fetch_add(1, std::memory_order_relaxed) + 1;
    if (resetDirty)
        savedRevisionAtomic.store(nextRev, std::memory_order_relaxed);
}

void AudioEngine::mutateProject(const std::function<void(Project&)>& mutator, bool pushUndo)
{
    const juce::ScopedLock sl(projectLock);
    if (pushUndo)
        history.pushSnapshot(ProjectSerializer::toJson(project));
    mutator(project);
    ensureRuntimeCount(project.tracks.size());
    if (selectedTrackIndexAtomic.load() >= static_cast<int>(project.tracks.size()))
        selectedTrackIndexAtomic.store(std::max(0, static_cast<int>(project.tracks.size()) - 1));
    rebuildTempoMapFromProject();
    syncWarpPlayersFromProject(currentWarpQuality);
    rebuildMixerPlanLocked();
    projectRevisionAtomic.fetch_add(1, std::memory_order_relaxed);
}

void AudioEngine::mutateMixerFast(const std::function<void(Project&)>& mutator,
                                  bool routingOrSoloChanged,
                                  bool pushUndo)
{
    const juce::ScopedLock sl(projectLock);
    if (pushUndo)
        history.pushSnapshot(ProjectSerializer::toJson(project));
    mutator(project);
    if (routingOrSoloChanged || project.tracks.size() != mixerEngine.getPlan().channels.size())
    {
        ensureRuntimeCount(project.tracks.size());
        rebuildMixerPlanLocked();
    }
    projectRevisionAtomic.fetch_add(1, std::memory_order_relaxed);
}

void AudioEngine::mutateClipWarpFast(int trackIndex, bool isSession, int clipIndex,
                                     const std::function<void(Clip&)>& mutator,
                                     bool scheduleHqCache,
                                     bool pushUndo)
{
    const juce::ScopedLock sl(projectLock);
    if (trackIndex < 0 || trackIndex >= static_cast<int>(project.tracks.size()))
        return;

    auto& track = project.tracks[static_cast<size_t>(trackIndex)];
    Clip* clip = nullptr;
    if (isSession)
    {
        if (clipIndex >= 0 && clipIndex < kNumSessionScenes && track.sessionClips[static_cast<size_t>(clipIndex)].has_value())
            clip = &(*track.sessionClips[static_cast<size_t>(clipIndex)]);
    }
    else
    {
        if (clipIndex >= 0 && clipIndex < static_cast<int>(track.arrangementClips.size()))
            clip = &track.arrangementClips[static_cast<size_t>(clipIndex)];
    }
    if (clip == nullptr || clip->type != ClipType::Audio)
        return;

    if (pushUndo)
        history.pushSnapshot(ProjectSerializer::toJson(project));

    if (mutator)
        mutator(*clip);

    projectRevisionAtomic.fetch_add(1, std::memory_order_relaxed);

    if (!clip->audio.isValid())
        return;

    ensureRuntimeCount(project.tracks.size());
    auto& rt = *runtimes[static_cast<size_t>(trackIndex)];
    uint64_t newHash = 0;
    auto cfg = makeClipWarpConfig(*clip, track, currentWarpQuality, newHash);

    if (isSession)
    {
        cfg.startBeat = 0.0;
        cfg.looping = true;
        cfg.loopLengthBeats = std::max(0.5, clip->loopLengthBeats);
        cfg.lengthBeats = 1.0e9;
        rt.sessionWarpPlayer.publishConfig(cfg);
        rt.sessionPlayerHash = newHash;
        rt.sessionPlayerClipId = clip->id;
        if (scheduleHqCache && currentWarpQuality == StretchQualityMode::RealTime)
            scheduleStretchCacheForSlot(static_cast<size_t>(trackIndex), true, 0, clip->id, cfg);
    }
    else
    {
        int foundSlot = -1;
        for (int i = 0; i < rt.activeArrangementPlayerCount && i < kMaxArrangementWarpPlayers; ++i)
        {
            if (rt.arrangementPlayerIds[static_cast<size_t>(i)] == clip->id)
            {
                foundSlot = i;
                break;
            }
        }
        if (foundSlot >= 0)
        {
            const auto slotIdx = static_cast<size_t>(foundSlot);
            rt.arrangementWarpPlayers[slotIdx].publishConfig(cfg);
            rt.arrangementPlayerHashes[slotIdx] = newHash;
            if (scheduleHqCache && currentWarpQuality == StretchQualityMode::RealTime)
                scheduleStretchCacheForSlot(static_cast<size_t>(trackIndex), false, foundSlot, clip->id, cfg);
        }
        else
        {
            syncWarpPlayersFromProject(currentWarpQuality);
        }
    }
}

void AudioEngine::resetChannelClip(int trackIndex) noexcept
{
    if (trackIndex >= 0)
        mixerEngine.resetChannelClip(static_cast<size_t>(trackIndex));
}

void AudioEngine::resetMainClip() noexcept
{
    mixerEngine.resetMainClip();
}

void AudioEngine::resetAllClips() noexcept
{
    mixerEngine.resetAllClips();
}

void AudioEngine::resetLufsMeter() noexcept
{
    mixerEngine.resetLufsMeter();
}

void AudioEngine::updateClipWarpParametersRealtime(int trackIndex, bool isSession, int clipIndex,
                                                   const WarpParameters& params, double sourceBpm)
{
    const juce::ScopedLock sl(projectLock);
    if (trackIndex < 0 || trackIndex >= static_cast<int>(project.tracks.size()))
        return;

    auto& track = project.tracks[static_cast<size_t>(trackIndex)];
    Clip* clip = nullptr;
    if (isSession)
    {
        if (clipIndex >= 0 && clipIndex < kNumSessionScenes && track.sessionClips[static_cast<size_t>(clipIndex)].has_value())
            clip = &(*track.sessionClips[static_cast<size_t>(clipIndex)]);
    }
    else
    {
        if (clipIndex >= 0 && clipIndex < static_cast<int>(track.arrangementClips.size()))
            clip = &track.arrangementClips[static_cast<size_t>(clipIndex)];
    }
    if (clip == nullptr)
        return;

    const WarpMode oldEff = clip->warpParams.getEffectiveMode();
    clip->warpParams = params;
    clip->sourceBpm = std::clamp(sourceBpm, kMinProjectBpm, kMaxProjectBpm);
    projectRevisionAtomic.fetch_add(1, std::memory_order_relaxed);

    const WarpMode newEff = clip->warpParams.getEffectiveMode();
    if (oldEff != newEff)
    {
        // Mode switch requires off-RT engine preparation in idle triple-buffer slot
        syncWarpPlayersFromProject(currentWarpQuality);
        return;
    }

    // Same mode -> push scalar parameter update lock-free without resetting engine state,
    // invalidate stale HQ cache cleanly via updatedConfigHash, and trigger background HQ refresh.
    ensureRuntimeCount(project.tracks.size());
    auto& rt = *runtimes[static_cast<size_t>(trackIndex)];
    uint64_t newHash = 0;
    auto updatedCfg = makeClipWarpConfig(*clip, track, currentWarpQuality, newHash);

    if (isSession)
    {
        updatedCfg.startBeat = 0.0;
        updatedCfg.looping = true;
        updatedCfg.loopLengthBeats = std::max(0.5, clip->loopLengthBeats);
        updatedCfg.lengthBeats = 1.0e9;
        rt.sessionPlayerHash = newHash;
        rt.sessionWarpPlayer.updateParametersLockFree(params, clip->sourceBpm, newHash);
        scheduleStretchCacheForSlot(static_cast<size_t>(trackIndex), true, 0, clip->id, updatedCfg);
    }
    else
    {
        for (int i = 0; i < rt.activeArrangementPlayerCount && i < kMaxArrangementWarpPlayers; ++i)
        {
            const auto slotIdx = static_cast<size_t>(i);
            if (rt.arrangementPlayerIds[slotIdx] == clip->id)
            {
                rt.arrangementPlayerHashes[slotIdx] = newHash;
                rt.arrangementWarpPlayers[slotIdx].updateParametersLockFree(params, clip->sourceBpm, newHash);
                scheduleStretchCacheForSlot(static_cast<size_t>(trackIndex), false, i, clip->id, updatedCfg);
                break;
            }
        }
    }
}

void AudioEngine::clearUndoHistory()
{
    const juce::ScopedLock sl(projectLock);
    history.clear();
}

void AudioEngine::captureAllPluginStates(Project& targetProject)
{
    auto captureList = [this](std::vector<DeviceState>& devices) {
        for (auto& dev : devices)
        {
            if (dev.type == DeviceType::Vst3Plugin)
            {
                const auto state = pluginHost.getPluginStateBase64(dev.id);
                if (state.isNotEmpty())
                    dev.vst3StateBase64 = state;
            }
        }
    };

    for (auto& track : targetProject.tracks)
        captureList(track.devices);
    captureList(targetProject.mainChannel.preFaderInserts);
    captureList(targetProject.mainChannel.postFaderInserts);
}

void AudioEngine::restoreAllPluginStates(const Project& sourceProject)
{
    auto restoreList = [this](const std::vector<DeviceState>& devices) {
        for (const auto& dev : devices)
        {
            if (dev.type == DeviceType::Vst3Plugin && dev.pluginIdentifier.isNotEmpty())
            {
                auto inst = pluginHost.getOrCreateInstance(dev.id, dev.pluginIdentifier, currentSampleRate, currentBlockSize);
                if (inst && dev.vst3StateBase64.isNotEmpty())
                    pluginHost.setPluginStateBase64(dev.id, dev.vst3StateBase64);
            }
        }
    };

    for (const auto& track : sourceProject.tracks)
        restoreList(track.devices);
    restoreList(sourceProject.mainChannel.preFaderInserts);
    restoreList(sourceProject.mainChannel.postFaderInserts);

    const juce::ScopedLock sl(projectLock);
    rebuildMixerPlanLocked();
}

void AudioEngine::applyProjectSampleRate(double requestedSampleRate)
{
    const double sr = std::clamp(requestedSampleRate, 44100.0, 192000.0);
    if (audioDeviceStarted)
    {
        auto setup = deviceManager.getAudioDeviceSetup();
        if (std::abs(setup.sampleRate - sr) > 1.0)
        {
            setup.sampleRate = sr;
            deviceManager.setAudioDeviceSetup(setup, true);
        }
    }
    else
    {
        prepareOffline(sr, currentBlockSize);
    }
}

namespace
{
struct PreservedAudioClipData
{
    AudioBufferData audio;
    AnalysisSummary analysis;
};

void rehydrateRestoredAudioClips(Project& restored, const Project& previous, AudioEngine& engine)
{
    std::map<juce::String, PreservedAudioClipData> byId;
    std::map<std::tuple<size_t, bool, size_t>, PreservedAudioClipData> bySlot;

    for (size_t t = 0; t < previous.tracks.size(); ++t)
    {
        const auto& tr = previous.tracks[t];
        for (size_t ci = 0; ci < tr.arrangementClips.size(); ++ci)
        {
            const auto& c = tr.arrangementClips[ci];
            if (c.type == ClipType::Audio && c.audio.isValid())
            {
                if (c.id.isNotEmpty())
                    byId[c.id] = { c.audio, c.analysisSummary };
                bySlot[{ t, false, ci }] = { c.audio, c.analysisSummary };
            }
        }
        for (size_t si = 0; si < tr.sessionClips.size(); ++si)
        {
            if (tr.sessionClips[si].has_value())
            {
                const auto& c = *tr.sessionClips[si];
                if (c.type == ClipType::Audio && c.audio.isValid())
                {
                    if (c.id.isNotEmpty())
                        byId[c.id] = { c.audio, c.analysisSummary };
                    bySlot[{ t, true, si }] = { c.audio, c.analysisSummary };
                }
            }
        }
    }

    const juce::File baseDir = restored.projectDirectory.isNotEmpty()
        ? juce::File(restored.projectDirectory)
        : (previous.projectDirectory.isNotEmpty() ? juce::File(previous.projectDirectory) : juce::File());

    auto restoreClip = [&](Clip& c, size_t trackIdx, bool isSession, size_t clipIdx) {
        if (c.type != ClipType::Audio)
            return;
        if (auto it = byId.find(c.id); c.id.isNotEmpty() && it != byId.end())
        {
            c.audio = it->second.audio;
            if (c.analysisSummary.transients.empty())
                c.analysisSummary = it->second.analysis;
        }
        else if (auto sit = bySlot.find({ trackIdx, isSession, clipIdx }); sit != bySlot.end())
        {
            c.audio = sit->second.audio;
            if (c.analysisSummary.transients.empty())
                c.analysisSummary = sit->second.analysis;
        }
        else if (!c.audio.isValid() && c.audio.sourceFilePath.isNotEmpty())
        {
            const auto resolved = FileUtils::resolveMediaPath(c.audio.sourceFilePath, baseDir);
            if (resolved.existsAsFile())
            {
                const auto savedRel = c.audio.sourceFilePath;
                if (engine.loadAudioFile(resolved, c.audio))
                    c.audio.sourceFilePath = savedRel;
            }
        }
        if (c.audio.isValid() && c.warpMap.empty())
            c.initializeWarpFromAudio(restored.bpm, c.analysisSummary.transients.empty());
    };

    for (size_t t = 0; t < restored.tracks.size(); ++t)
    {
        auto& tr = restored.tracks[t];
        for (size_t ci = 0; ci < tr.arrangementClips.size(); ++ci)
            restoreClip(tr.arrangementClips[ci], t, false, ci);
        for (size_t si = 0; si < tr.sessionClips.size(); ++si)
            if (tr.sessionClips[si].has_value())
                restoreClip(*tr.sessionClips[si], t, true, si);
    }
}
} // namespace

bool AudioEngine::undo()
{
    const juce::ScopedLock sl(projectLock);
    if (!history.canUndo())
        return false;
    const auto prevJson = history.undo(ProjectSerializer::toJson(project));
    Project restored;
    if (!ProjectSerializer::fromJson(prevJson, restored))
        return false;
    restored.projectDirectory = project.projectDirectory;
    rehydrateRestoredAudioClips(restored, project, *this);
    project = std::move(restored);
    ensureRuntimeCount(project.tracks.size());
    rebuildTempoMapFromProject();
    syncWarpPlayersFromProject(currentWarpQuality);
    rebuildMixerPlanLocked();
    projectRevisionAtomic.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool AudioEngine::redo()
{
    const juce::ScopedLock sl(projectLock);
    if (!history.canRedo())
        return false;
    const auto nextJson = history.redo(ProjectSerializer::toJson(project));
    Project restored;
    if (!ProjectSerializer::fromJson(nextJson, restored))
        return false;
    restored.projectDirectory = project.projectDirectory;
    rehydrateRestoredAudioClips(restored, project, *this);
    project = std::move(restored);
    ensureRuntimeCount(project.tracks.size());
    rebuildTempoMapFromProject();
    syncWarpPlayersFromProject(currentWarpQuality);
    rebuildMixerPlanLocked();
    projectRevisionAtomic.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool AudioEngine::canUndo() const
{
    const juce::ScopedLock sl(projectLock);
    return history.canUndo();
}

bool AudioEngine::canRedo() const
{
    const juce::ScopedLock sl(projectLock);
    return history.canRedo();
}

// =============================================================================
// Transport & Session Launcher
// =============================================================================
void AudioEngine::play()
{
    playingAtomic.store(true, std::memory_order_relaxed);
}

void AudioEngine::stop()
{
    const bool wasRec = recordingAtomic.exchange(false, std::memory_order_relaxed);
    playingAtomic.store(false, std::memory_order_relaxed);
    if (wasRec)
        finishRecordingCommit();
}

void AudioEngine::togglePlay()
{
    if (isPlaying())
        stop();
    else
        play();
}

void AudioEngine::toggleRecord()
{
    if (isRecording())
    {
        recordingAtomic.store(false, std::memory_order_relaxed);
        finishRecordingCommit();
    }
    else
    {
        const juce::ScopedLock sl(projectLock);
        int armedIdx = -1;
        for (size_t i = 0; i < project.tracks.size(); ++i)
        {
            if (project.tracks[i].armed)
            {
                armedIdx = static_cast<int>(i);
                break;
            }
        }
        if (armedIdx < 0 && !project.tracks.empty())
        {
            armedIdx = std::clamp(selectedTrackIndexAtomic.load(), 0, static_cast<int>(project.tracks.size()) - 1);
            project.tracks[static_cast<size_t>(armedIdx)].armed = true;
        }
        recordTrackIndex = armedIdx;
        recordStartBeat = playheadBeatAtomic.load(std::memory_order_relaxed);
        recLeft.clear();
        recRight.clear();
        recLeft.reserve(static_cast<size_t>(currentSampleRate * 30.0));
        recRight.reserve(static_cast<size_t>(currentSampleRate * 30.0));
        recordingActiveInternal = true;
        recordingAtomic.store(true, std::memory_order_relaxed);
        playingAtomic.store(true, std::memory_order_relaxed);
    }
}

void AudioEngine::finishRecordingCommit()
{
    const juce::ScopedLock sl(projectLock);
    if (!recordingActiveInternal)
        return;
    recordingActiveInternal = false;

    if (recordTrackIndex < 0 || recordTrackIndex >= static_cast<int>(project.tracks.size()))
        return;

    auto& track = project.tracks[static_cast<size_t>(recordTrackIndex)];
    if (track.type == TrackType::Audio && recLeft.size() > 256)
    {
        const int numSamples = static_cast<int>(recLeft.size());
        auto buf = std::make_shared<juce::AudioBuffer<float>>(2, numSamples);
        std::copy(recLeft.begin(), recLeft.end(), buf->getWritePointer(0));
        std::copy(recRight.begin(), recRight.end(), buf->getWritePointer(1));

        Clip recClip;
        recClip.id = makeUniqueId("rec");
        recClip.name = "Take " + juce::String(track.arrangementClips.size() + 1);
        recClip.type = ClipType::Audio;
        recClip.startBeat = recordStartBeat;
        recClip.startTimeSeconds = activeTempoMap.beatToSeconds(recordStartBeat);
        const double seconds = static_cast<double>(numSamples) / currentSampleRate;
        recClip.lengthBeats = std::max(1.0, seconds * (project.bpm / 60.0));
        recClip.loopLengthBeats = recClip.lengthBeats;
        recClip.looping = false;
        recClip.colour = track.colour.brighter(0.15f);
        recClip.audio.buffer = buf;
        recClip.audio.sampleRate = currentSampleRate;
        recClip.audio.rebuildPeaks();
        recClip.initializeWarpFromAudio(project.bpm, true);
        track.arrangementClips.push_back(std::move(recClip));
        syncWarpPlayersFromProject(currentWarpQuality);
    }
    recLeft.clear();
    recRight.clear();
}

void AudioEngine::returnToZero()
{
    playheadBeatAtomic.store(0.0, std::memory_order_relaxed);
    transportAnchorResetAtomic.store(true, std::memory_order_relaxed);
    lastMetroStep = -1;
}

void AudioEngine::setPlayheadBeat(double beat)
{
    playheadBeatAtomic.store(std::max(0.0, beat), std::memory_order_relaxed);
    transportAnchorResetAtomic.store(true, std::memory_order_relaxed);
    lastMetroStep = -1;
}

void AudioEngine::scrubToBeat(double beat)
{
    const double clamped = std::max(0.0, beat);
    playheadBeatAtomic.store(clamped, std::memory_order_relaxed);
    transportAnchorResetAtomic.store(true, std::memory_order_relaxed);
    lastMetroStep = -1;
    if (!isPlaying())
    {
        scrubBeatAtomic.store(clamped, std::memory_order_relaxed);
        const int total = std::max(256, static_cast<int>(std::llround(currentSampleRate * 0.045)));
        scrubTotalSamplesAtomic.store(total, std::memory_order_relaxed);
        scrubRemainingSamplesAtomic.store(total, std::memory_order_release);
    }
}

void AudioEngine::launchSessionClip(int trackIndex, int sceneIndex)
{
    const juce::ScopedLock sl(projectLock);
    if (trackIndex < 0 || trackIndex >= static_cast<int>(project.tracks.size()))
        return;
    if (sceneIndex < 0 || sceneIndex >= kNumSessionScenes)
        return;

    auto& track = project.tracks[static_cast<size_t>(trackIndex)];
    if (!track.sessionClips[static_cast<size_t>(sceneIndex)].has_value())
        return;

    if (!isPlaying() || project.launchQuantize == LaunchQuantize::Immediate)
    {
        track.activeSessionSlot = sceneIndex;
        track.queuedSessionSlot = -1;
        ensureRuntimeCount(project.tracks.size());
        runtimes[static_cast<size_t>(trackIndex)]->sessionPlayBeat = 0.0;
        runtimes[static_cast<size_t>(trackIndex)]->resetAllNotes();
        runtimes[static_cast<size_t>(trackIndex)]->sessionWarpPlayer.resetPlaybackState();
        syncWarpPlayersFromProject(currentWarpQuality);
        playingAtomic.store(true, std::memory_order_relaxed);
    }
    else
    {
        track.queuedSessionSlot = sceneIndex;
    }
}

void AudioEngine::stopSessionTrack(int trackIndex)
{
    const juce::ScopedLock sl(projectLock);
    if (trackIndex < 0 || trackIndex >= static_cast<int>(project.tracks.size()))
        return;
    project.tracks[static_cast<size_t>(trackIndex)].activeSessionSlot = -1;
    project.tracks[static_cast<size_t>(trackIndex)].queuedSessionSlot = -1;
    if (trackIndex < static_cast<int>(runtimes.size()))
    {
        runtimes[static_cast<size_t>(trackIndex)]->resetAllNotes();
        runtimes[static_cast<size_t>(trackIndex)]->sessionWarpPlayer.resetPlaybackState();
    }
}

void AudioEngine::launchScene(int sceneIndex)
{
    const juce::ScopedLock sl(projectLock);
    if (sceneIndex < 0 || sceneIndex >= kNumSessionScenes)
        return;

    const bool immediate = !isPlaying() || project.launchQuantize == LaunchQuantize::Immediate;
    bool launchedAny = false;
    ensureRuntimeCount(project.tracks.size());

    for (size_t i = 0; i < project.tracks.size(); ++i)
    {
        auto& track = project.tracks[i];
        if (track.sessionClips[static_cast<size_t>(sceneIndex)].has_value())
        {
            launchedAny = true;
            if (immediate)
            {
                track.activeSessionSlot = sceneIndex;
                track.queuedSessionSlot = -1;
                runtimes[i]->sessionPlayBeat = 0.0;
                runtimes[i]->resetAllNotes();
                runtimes[i]->sessionWarpPlayer.resetPlaybackState();
            }
            else
            {
                track.queuedSessionSlot = sceneIndex;
            }
        }
        else if (immediate)
        {
            track.activeSessionSlot = -1;
            track.queuedSessionSlot = -1;
            runtimes[i]->resetAllNotes();
            runtimes[i]->sessionWarpPlayer.resetPlaybackState();
        }
        else
        {
            track.queuedSessionSlot = -2; // Sentinel: stop on next quantize boundary
        }
    }

    if (immediate)
        syncWarpPlayersFromProject(currentWarpQuality);

    if (launchedAny)
        playingAtomic.store(true, std::memory_order_relaxed);
}

void AudioEngine::stopAllSessionClips()
{
    const juce::ScopedLock sl(projectLock);
    for (size_t i = 0; i < project.tracks.size(); ++i)
    {
        project.tracks[i].activeSessionSlot = -1;
        project.tracks[i].queuedSessionSlot = -1;
        if (i < runtimes.size())
            runtimes[i]->resetAllNotes();
    }
}

void AudioEngine::printSceneToArrangement(int sceneIndex, double targetBeat)
{
    if (sceneIndex < 0 || sceneIndex >= kNumSessionScenes)
        return;

    mutateProject([&](Project& p) {
        double maxLen = 4.0;
        for (auto& track : p.tracks)
        {
            if (auto& slot = track.sessionClips[static_cast<size_t>(sceneIndex)])
            {
                Clip copy = *slot;
                copy.id = makeUniqueId("clip");
                copy.startBeat = std::max(0.0, targetBeat);
                maxLen = std::max(maxLen, copy.lengthBeats);
                track.arrangementClips.push_back(std::move(copy));
            }
        }
        p.loopEndBeat = std::max(p.loopEndBeat, targetBeat + maxLen);
    });
}

// =============================================================================
// Live MIDI & Auditioning
// =============================================================================
void AudioEngine::setSelectedTrackIndex(int idx)
{
    selectedTrackIndexAtomic.store(std::max(0, idx), std::memory_order_relaxed);
}

void AudioEngine::sendLiveNoteOn(int trackIndex, int midiNote, float velocity)
{
    const juce::SpinLock::ScopedLockType sl(midiQueueLock);
    pendingMidiEvents.push_back({ trackIndex, std::clamp(midiNote, 0, 127), std::clamp(velocity, 0.05f, 1.0f), true });
}

void AudioEngine::sendLiveNoteOff(int trackIndex, int midiNote)
{
    const juce::SpinLock::ScopedLockType sl(midiQueueLock);
    pendingMidiEvents.push_back({ trackIndex, std::clamp(midiNote, 0, 127), 0.0f, false });
}

void AudioEngine::auditionChord(int trackIndex, const std::vector<int>& midiNotes, float velocity)
{
    for (int n : midiNotes)
        sendLiveNoteOn(trackIndex, n, velocity);

    juce::Timer::callAfterDelay(520, [this, trackIndex, midiNotes]() {
        for (int n : midiNotes)
            sendLiveNoteOff(trackIndex, n);
    });
}

void AudioEngine::drainLiveMidiQueue()
{
    std::vector<LiveMidiEvent> local;
    {
        const juce::SpinLock::ScopedTryLockType sl(midiQueueLock);
        if (!sl.isLocked() || pendingMidiEvents.empty())
            return;
        local.swap(pendingMidiEvents);
    }

    for (const auto& ev : local)
    {
        if (ev.trackIndex < 0 || ev.trackIndex >= static_cast<int>(runtimes.size()))
            continue;
        auto& rt = *runtimes[static_cast<size_t>(ev.trackIndex)];
        if (ev.isNoteOn)
        {
            rt.polySynth.noteOn(ev.pitch, ev.velocity);
            rt.drumRack.noteOn(ev.pitch, ev.velocity);
        }
        else
        {
            rt.polySynth.noteOff(ev.pitch);
        }
    }
}

void AudioEngine::handleIncomingMidiMessage(juce::MidiInput* /*source*/, const juce::MidiMessage& message)
{
    const int targetTrack = selectedTrackIndexAtomic.load(std::memory_order_relaxed);
    if (message.isNoteOn())
        sendLiveNoteOn(targetTrack, message.getNoteNumber(), message.getFloatVelocity());
    else if (message.isNoteOff())
        sendLiveNoteOff(targetTrack, message.getNoteNumber());
}

// =============================================================================
// Audio File Import & Offline WAV Master Export
// =============================================================================
bool AudioEngine::loadAudioFile(const juce::File& file, AudioBufferData& outData, juce::String* errorMsg)
{
    if (!file.existsAsFile())
    {
        if (errorMsg) *errorMsg = "Audio file not found: " + file.getFullPathName();
        return false;
    }

    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
    if (!reader)
    {
        if (errorMsg) *errorMsg = "Unsupported audio format: " + file.getFileName();
        return false;
    }

    const int numChannels = std::clamp(static_cast<int>(reader->numChannels), 1, 2);
    const int numSamples = static_cast<int>(std::min<juce::int64>(reader->lengthInSamples, 48000LL * 600LL));
    auto buf = std::make_shared<juce::AudioBuffer<float>>(numChannels, numSamples);
    reader->read(buf.get(), 0, numSamples, 0, true, numChannels > 1);

    outData.buffer = std::move(buf);
    outData.sampleRate = reader->sampleRate > 0.0 ? reader->sampleRate : 48000.0;
    outData.sourceFilePath = file.getFullPathName();
    outData.rebuildPeaks(256);
    return true;
}

bool AudioEngine::importAudioFileToTrack(const juce::File& file, int trackIndex, double startBeat, juce::String* errorMsg)
{
    AudioBufferData data;
    if (!loadAudioFile(file, data, errorMsg))
        return false;

    mutateProject([&](Project& p) {
        if (trackIndex < 0 || trackIndex >= static_cast<int>(p.tracks.size()))
        {
            p.tracks.push_back(Track::makeNew(TrackType::Audio, static_cast<int>(p.tracks.size())));
            trackIndex = static_cast<int>(p.tracks.size()) - 1;
        }
        auto& track = p.tracks[static_cast<size_t>(trackIndex)];
        Clip c;
        c.id = makeUniqueId("aud");
        c.name = file.getFileNameWithoutExtension();
        c.type = ClipType::Audio;
        c.startBeat = std::max(0.0, startBeat);
        c.startTimeSeconds = activeTempoMap.beatToSeconds(c.startBeat);
        const double seconds = static_cast<double>(data.buffer->getNumSamples()) / data.sampleRate;
        c.lengthBeats = std::max(0.5, seconds * (p.bpm / 60.0));
        c.loopLengthBeats = c.lengthBeats;
        c.looping = false;
        c.colour = track.colour;
        c.audio = std::move(data);
        c.initializeWarpFromAudio(p.bpm, true);
        track.arrangementClips.push_back(std::move(c));
    });
    return true;
}

bool AudioEngine::exportMasterWav(const juce::File& destFile, double startBeat, double endBeat,
                                  double exportSampleRate, juce::String* errorMsg)
{
    if (endBeat <= startBeat)
    {
        if (errorMsg) *errorMsg = "Export range must have endBeat > startBeat.";
        return false;
    }

    const bool wasPlaying = isPlaying();
    const double savedBeat = getPlayheadBeat();
    const double savedSr = currentSampleRate;
    const int savedBs = currentBlockSize;

    stop();

    const int blockSize = 512;
    prepareOffline(exportSampleRate, blockSize);
    setPlayheadBeat(startBeat);

    const TempoMap exportTempo = getTempoMapCopy();
    const double totalSeconds = std::max(0.01, exportTempo.beatToSeconds(endBeat) - exportTempo.beatToSeconds(startBeat));
    const int totalSamples = std::max(blockSize, static_cast<int>(std::ceil(totalSeconds * exportSampleRate)));

    juce::WavAudioFormat wavFormat;
    destFile.deleteFile();
    auto stream = destFile.createOutputStream();
    if (!stream)
    {
        if (errorMsg) *errorMsg = "Could not create WAV output file.";
        prepareOffline(savedSr, savedBs);
        setPlayheadBeat(savedBeat);
        return false;
    }

    std::unique_ptr<juce::OutputStream> baseStream(stream.release());
    auto writer = wavFormat.createWriterFor(
        baseStream,
        juce::AudioFormatWriterOptions()
            .withSampleRate(exportSampleRate)
            .withNumChannels(2)
            .withBitsPerSample(24));
    if (!writer)
    {
        if (errorMsg) *errorMsg = "Failed to initialize 24-bit WAV writer.";
        prepareOffline(savedSr, savedBs);
        setPlayheadBeat(savedBeat);
        return false;
    }

    // Temporarily disable loop and switch all warp players to HighQualityOffline for export
    bool prevLoop = true;
    {
        const juce::ScopedLock sl(projectLock);
        prevLoop = project.loopEnabled;
        project.loopEnabled = false;
        syncWarpPlayersFromProject(StretchQualityMode::HighQualityOffline);
        for (auto& rt : runtimes)
            rt->resetWarpPlayers();
    }

    playingAtomic.store(true, std::memory_order_relaxed);
    juce::AudioBuffer<float> outBlock(2, blockSize);
    int rendered = 0;
    while (rendered < totalSamples)
    {
        const int chunk = std::min(blockSize, totalSamples - rendered);
        outBlock.clear();
        float* ptrs[2] = { outBlock.getWritePointer(0), outBlock.getWritePointer(1) };
        renderBlock(nullptr, 0, ptrs, 2, chunk, true);
        writer->writeFromAudioSampleBuffer(outBlock, 0, chunk);
        rendered += chunk;
    }
    playingAtomic.store(false, std::memory_order_relaxed);

    {
        const juce::ScopedLock sl(projectLock);
        project.loopEnabled = prevLoop;
        syncWarpPlayersFromProject(StretchQualityMode::RealTime);
    }

    writer.reset();
    prepareOffline(savedSr, savedBs);
    setPlayheadBeat(savedBeat);
    if (wasPlaying)
        play();

    return true;
}

// =============================================================================
// Metronome (Classic Click + Fender Studio Pro 8 Drum Groove Metronome)
// =============================================================================
void AudioEngine::renderMetronome(juce::AudioBuffer<float>& masterBuf, double blockStartBeat,
                                  double /*blockEndBeat*/, const Project& p, int numSamples)
{
    if (!p.metronomeEnabled)
        return;

    const float gain = std::clamp(p.metronomeGain, 0.0f, 1.0f);
    if (p.metronomeMode == MetronomeMode::DrumGroove)
    {
        // Trigger 8th-note studio drum groove (Kick on 1 & 3, Snare on 2 & 4, Hats on 8ths)
        const int stepNow = static_cast<int>(std::floor(blockStartBeat * 2.0));
        if (stepNow != lastMetroStep)
        {
            lastMetroStep = stepNow;
            const int stepsPerBar = std::max(4, p.timeSigNumerator * 2);
            const int stepInBar = ((stepNow % stepsPerBar) + stepsPerBar) % stepsPerBar;

            metroDrumRack.noteOn(42, (stepInBar % 2 == 0) ? 0.52f * gain : 0.34f * gain); // Hi-Hat
            if (stepInBar == 0)
                metroDrumRack.noteOn(36, 0.85f * gain); // Downbeat Kick
            else if (stepInBar == stepsPerBar / 2)
                metroDrumRack.noteOn(36, 0.72f * gain);
            else if (stepInBar == 2 || stepInBar == 6)
                metroDrumRack.noteOn(38, 0.65f * gain); // Backbeat Snare
        }
        metroDrumDeviceState.setParam("gain", 0.55f * gain);
        metroDrumRack.process(masterBuf, metroDrumDeviceState);
        return;
    }

    // Classic Precision Click
    const int beatNow = static_cast<int>(std::floor(blockStartBeat));
    if (beatNow != lastMetroStep)
    {
        lastMetroStep = beatNow;
        const bool downbeat = (beatNow % std::max(1, p.timeSigNumerator)) == 0;
        metroFreq = downbeat ? 1560.0f : 980.0f;
        metroEnv = downbeat ? 0.55f * gain : 0.38f * gain;
        metroPhase = 0.0;
    }

    float* chL = masterBuf.getWritePointer(0);
    float* chR = masterBuf.getWritePointer(1);
    const float decay = std::exp(-1.0f / static_cast<float>(0.018 * currentSampleRate));
    for (int s = 0; s < numSamples; ++s)
    {
        if (metroEnv > 1e-4f)
        {
            const float sig = static_cast<float>(std::sin(metroPhase * 6.28318530718)) * metroEnv;
            chL[s] += sig;
            chR[s] += sig;
            metroPhase += metroFreq / currentSampleRate;
            metroEnv *= decay;
        }
    }
}

// =============================================================================
// Per-Channel Source Renderer Callback (Thread-Safe across Parallel DAG Levels!)
// =============================================================================
void AudioEngine::renderTrackSourceCallback(void* userCtx, int trackIndex,
                                            juce::AudioBuffer<float>& workBuf, int numSamples) noexcept
{
    auto* c = static_cast<SourceRenderContext*>(userCtx);
    auto* eng = c->engine;
    const size_t ti = static_cast<size_t>(trackIndex);
    if (ti >= eng->project.tracks.size() || ti >= eng->runtimes.size())
        return;

    const auto& track = eng->project.tracks[ti];
    auto& rt = *eng->runtimes[ti];

    // 1. Live audio input monitoring for armed Audio/Guitar tracks AND Aux external input channels
    const bool acceptLiveInput =
        (track.type == TrackType::Aux)
        || ((track.monitorInput || (track.armed && eng->recordingAtomic.load(std::memory_order_relaxed)))
            && (track.type == TrackType::Audio || track.type == TrackType::Guitar));

    if (acceptLiveInput
        && c->inputChannelData != nullptr
        && c->numInputChannels > 0
        && c->inputChannelData[0] != nullptr)
    {
        workBuf.addFrom(0, 0, c->inputChannelData[0], numSamples);
        const float* inR = (c->numInputChannels > 1 && c->inputChannelData[1] != nullptr)
            ? c->inputChannelData[1]
            : c->inputChannelData[0];
        workBuf.addFrom(1, 0, inR, numSamples);
    }

    int localMaxWarpLat = 0;
    int localHqCount = 0;

    // 2. Schedule MIDI & Warped Audio Clips (Session Clip overrides Arrangement per track)
    if (c->playing && track.type != TrackType::Bus && track.type != TrackType::Fx && track.type != TrackType::Vca)
    {
        auto triggerMidiClip = [&](const Clip& clip, double localStart, double localEnd, bool looped, double loopLen) {
            if (clip.muted || clip.type != ClipType::Midi)
                return;

            const double effectiveLoop = (looped && loopLen > 0.05) ? loopLen : std::max(0.25, clip.lengthBeats);
            const double a = wrapBeat(localStart, effectiveLoop);
            const double span = std::max(0.0, localEnd - localStart);
            const double b = a + span;

            for (const auto& note : clip.notes)
            {
                const double noteStart = wrapBeat(note.startBeat, effectiveLoop);
                const double noteEnd = wrapBeat(note.startBeat + note.lengthBeats, effectiveLoop);

                auto hitWindow = [&](double t) -> bool {
                    return beatInRange(t, a, b) || (b > effectiveLoop && beatInRange(t + effectiveLoop, a, b));
                };

                if (hitWindow(noteStart))
                {
                    rt.polySynth.noteOn(note.pitch, note.velocity);
                    rt.drumRack.noteOn(note.pitch, note.velocity);
                    rt.activeNotes[static_cast<size_t>(std::clamp(note.pitch, 0, 127))] = true;
                }
                if (hitWindow(noteEnd) && rt.activeNotes[static_cast<size_t>(std::clamp(note.pitch, 0, 127))])
                {
                    rt.polySynth.noteOff(note.pitch);
                    rt.activeNotes[static_cast<size_t>(std::clamp(note.pitch, 0, 127))] = false;
                }
            }
        };

        if (track.activeSessionSlot >= 0 && track.activeSessionSlot < kNumSessionScenes
            && track.sessionClips[static_cast<size_t>(track.activeSessionSlot)].has_value())
        {
            const auto& clip = *track.sessionClips[static_cast<size_t>(track.activeSessionSlot)];
            const double sStart = rt.sessionPlayBeat;
            const double sEnd = sStart + c->blockBeats;
            if (clip.type == ClipType::Midi)
            {
                triggerMidiClip(clip, sStart, sEnd, true, std::max(0.5, clip.loopLengthBeats));
            }
            else if (clip.type == ClipType::Audio && clip.audio.isValid())
            {
                rt.sessionWarpPlayer.renderBlock(workBuf.getWritePointer(0),
                                                 workBuf.getWritePointer(1),
                                                 numSamples,
                                                 sStart,
                                                 eng->activeTempoMap,
                                                 false);
                localMaxWarpLat = std::max(localMaxWarpLat, rt.sessionWarpPlayer.getReportedEngineLatencySamples());
                if (rt.sessionWarpPlayer.isUsingHqCache())
                    ++localHqCount;
            }
            rt.sessionPlayBeat = wrapBeat(sEnd, std::max(0.5, clip.loopLengthBeats));
        }
        else
        {
            if (c->wrappedLoop)
                rt.resetAllNotes();

            for (const auto& clip : track.arrangementClips)
            {
                if (clip.type != ClipType::Midi)
                    continue;
                const double clipEnd = clip.startBeat + clip.lengthBeats;
                if (c->curBeat + c->blockBeats <= clip.startBeat || c->curBeat >= clipEnd)
                    continue;

                const double localStart = std::max(0.0, c->curBeat - clip.startBeat);
                const double localEnd = std::min(clip.lengthBeats, (c->curBeat + c->blockBeats) - clip.startBeat);
                triggerMidiClip(clip, localStart, localEnd, clip.looping, clip.loopLengthBeats);
            }

            float* dstL = workBuf.getWritePointer(0);
            float* dstR = workBuf.getWritePointer(1);
            for (int pi = 0; pi < rt.activeArrangementPlayerCount && pi < kMaxArrangementWarpPlayers; ++pi)
            {
                auto& player = rt.arrangementWarpPlayers[static_cast<size_t>(pi)];
                if (player.renderBlock(dstL, dstR, numSamples, c->curBeat, eng->activeTempoMap, c->wrappedLoop))
                    localMaxWarpLat = std::max(localMaxWarpLat, player.getReportedEngineLatencySamples());
                if (player.isUsingHqCache())
                    ++localHqCount;
            }
        }
    }
    else if (c->scrubRem > 0 && !c->offlineMode)
    {
        float* dstL = workBuf.getWritePointer(0);
        float* dstR = workBuf.getWritePointer(1);
        for (int pi = 0; pi < rt.activeArrangementPlayerCount && pi < kMaxArrangementWarpPlayers; ++pi)
        {
            rt.arrangementWarpPlayers[static_cast<size_t>(pi)].renderScrubBlock(
                dstL, dstR, numSamples, c->scrubBeat, c->scrubAge, c->scrubTotal);
        }
    }

    // 3. Process Built-In Instruments (PolySynth / DrumRack) before effect inserts
    for (const auto& dev : track.devices)
    {
        if (dev.bypassed)
            continue;
        if (dev.type == DeviceType::PolySynth)
            rt.polySynth.process(workBuf, dev);
        else if (dev.type == DeviceType::DrumRack)
            rt.drumRack.process(workBuf, dev);
    }

    if (localMaxWarpLat > 0)
    {
        int prev = c->maxReportedWarpLatency.load(std::memory_order_relaxed);
        while (localMaxWarpLat > prev
               && !c->maxReportedWarpLatency.compare_exchange_weak(prev, localMaxWarpLat, std::memory_order_relaxed))
        {
        }
    }
    if (localHqCount > 0)
        c->activeHqCacheCount.fetch_add(localHqCount, std::memory_order_relaxed);
}

void AudioEngine::renderMetronomeCallback(void* userCtx, juce::AudioBuffer<float>& mainBuf, int numSamples) noexcept
{
    auto* mc = static_cast<MetronomeRenderContext*>(userCtx);
    mc->engine->renderMetronome(mainBuf, mc->curBeat, mc->curBeat + mc->blockBeats, mc->engine->project, numSamples);
}

// =============================================================================
// Core Stereo Audio Engine Render Block (64-Bit Parallel DAG Console Mixer)
// =============================================================================
void AudioEngine::renderBlock(const float* const* inputChannelData, int numInputChannels,
                              float* const* outputChannelData, int numOutputChannels,
                              int numSamples, bool offlineMode)
{
    renderBlockWithListen(inputChannelData, numInputChannels, outputChannelData, numOutputChannels,
                          nullptr, numSamples, offlineMode);
}

void AudioEngine::renderBlockWithListen(const float* const* inputChannelData, int numInputChannels,
                                        float* const* outputChannelData, int numOutputChannels,
                                        juce::AudioBuffer<float>* listenOut,
                                        int numSamples, bool offlineMode)
{
    juce::ScopedNoDenormals noDenormals;

    if (numSamples <= 0 || numOutputChannels <= 0)
        return;

    const double tStart = juce::Time::getMillisecondCounterHiRes();

    for (int ch = 0; ch < numOutputChannels; ++ch)
        if (outputChannelData != nullptr && outputChannelData[ch] != nullptr)
            juce::FloatVectorOperations::clear(outputChannelData[ch], numSamples);

    // Try locking in real-time, blocking lock in offline export (stack-allocated: zero heap allocations)
    std::optional<juce::ScopedLock> blockingLock;
    std::optional<juce::ScopedTryLock> tryLock;
    if (offlineMode)
    {
        blockingLock.emplace(projectLock);
    }
    else
    {
        tryLock.emplace(projectLock);
        if (!tryLock->isLocked())
            return;
    }

    ensureRuntimeCount(project.tracks.size());
    drainLiveMidiQueue();

    const bool playing = playingAtomic.load(std::memory_order_relaxed);
    if (!playing && wasPlayingPrevBlock)
    {
        for (auto& rt : runtimes)
        {
            rt->resetAllNotes();
            rt->resetWarpPlayers();
        }
        transportAnchorValid = false;
    }
    const bool justStartedPlaying = playing && !wasPlayingPrevBlock;
    wasPlayingPrevBlock = playing;

    // Advance playhead via sample-anchored TempoMap (zero cumulative drift over 10+ minutes)
    double curBeat = playheadBeatAtomic.load(std::memory_order_relaxed);
    const bool anchorReset = transportAnchorResetAtomic.exchange(false, std::memory_order_relaxed);
    if (playing && (!transportAnchorValid || justStartedPlaying || anchorReset))
    {
        transportAnchorSec = activeTempoMap.beatToSeconds(curBeat);
        transportElapsedSamples = 0;
        transportAnchorValid = true;
    }

    double curSec = 0.0;
    double nextSec = 0.0;
    double rawNextBeat = curBeat;
    if (playing)
    {
        curSec = transportAnchorSec + static_cast<double>(transportElapsedSamples) / currentSampleRate;
        nextSec = transportAnchorSec + static_cast<double>(transportElapsedSamples + numSamples) / currentSampleRate;
        curBeat = activeTempoMap.secondsToBeat(curSec);
        rawNextBeat = activeTempoMap.secondsToBeat(nextSec);
        transportElapsedSamples += numSamples;
    }
    else
    {
        curSec = activeTempoMap.beatToSeconds(curBeat);
        nextSec = curSec;
    }

    const double blockBeats = playing ? std::max(0.0, rawNextBeat - curBeat) : 0.0;
    const double bpm = activeTempoMap.bpmAtBeat(curBeat + 0.5 * blockBeats);
    double nextBeat = rawNextBeat;

    // Handle loop wrap cleanly
    bool wrappedLoop = false;
    if (playing && project.loopEnabled && project.loopEndBeat > project.loopStartBeat + 0.25)
    {
        if (curBeat < project.loopEndBeat && nextBeat >= project.loopEndBeat)
        {
            nextBeat = project.loopStartBeat + (nextBeat - project.loopEndBeat);
            wrappedLoop = true;
            transportAnchorSec = activeTempoMap.beatToSeconds(nextBeat);
            transportElapsedSamples = 0;
        }
    }

    // Handle quantized Session Clip triggering on Beat / Bar boundary
    if (playing)
    {
        const double qInterval = (project.launchQuantize == LaunchQuantize::OneBeat)
            ? 1.0
            : static_cast<double>(std::max(1, project.timeSigNumerator));
        const int prevQ = static_cast<int>(std::floor(curBeat / qInterval));
        const int nextQ = static_cast<int>(std::floor((curBeat + blockBeats) / qInterval));
        if (nextQ != prevQ || wrappedLoop)
        {
            for (size_t i = 0; i < project.tracks.size(); ++i)
            {
                auto& tr = project.tracks[i];
                if (tr.queuedSessionSlot >= 0)
                {
                    tr.activeSessionSlot = tr.queuedSessionSlot;
                    tr.queuedSessionSlot = -1;
                    runtimes[i]->sessionPlayBeat = 0.0;
                    runtimes[i]->resetAllNotes();
                    runtimes[i]->sessionWarpPlayer.resetPlaybackState();
                }
                else if (tr.queuedSessionSlot == -2)
                {
                    tr.activeSessionSlot = -1;
                    tr.queuedSessionSlot = -1;
                    runtimes[i]->resetAllNotes();
                    runtimes[i]->sessionWarpPlayer.resetPlaybackState();
                }
            }
        }
    }

    // Capture live microphone/line-in when recording
    if (recordingActiveInternal && recordingAtomic.load(std::memory_order_relaxed)
        && inputChannelData != nullptr && numInputChannels > 0)
    {
        const float* inL = inputChannelData[0];
        const float* inR = (numInputChannels > 1 && inputChannelData[1] != nullptr) ? inputChannelData[1] : inL;
        if (inL != nullptr && recLeft.size() < static_cast<size_t>(currentSampleRate * 300.0))
        {
            recLeft.insert(recLeft.end(), inL, inL + numSamples);
            recRight.insert(recRight.end(), inR, inR + numSamples);
        }
    }

    // Scrub state check (when stopped and user drags playhead / WarpEditor scrub ruler)
    int scrubRem = (!playing) ? scrubRemainingSamplesAtomic.load(std::memory_order_acquire) : 0;
    const int scrubTotal = scrubTotalSamplesAtomic.load(std::memory_order_relaxed);
    const double scrubBeat = scrubBeatAtomic.load(std::memory_order_relaxed);
    const int scrubAge = std::max(0, scrubTotal - scrubRem);

    SourceRenderContext srcCtx;
    srcCtx.engine = this;
    srcCtx.inputChannelData = inputChannelData;
    srcCtx.numInputChannels = numInputChannels;
    srcCtx.playing = playing;
    srcCtx.offlineMode = offlineMode;
    srcCtx.wrappedLoop = wrappedLoop;
    srcCtx.curBeat = curBeat;
    srcCtx.blockBeats = blockBeats;
    srcCtx.scrubRem = scrubRem;
    srcCtx.scrubAge = scrubAge;
    srcCtx.scrubTotal = scrubTotal;
    srcCtx.scrubBeat = scrubBeat;

    MetronomeRenderContext metroCtx { this, curBeat, blockBeats };
    MixerEngine::MetronomeFn metroFn = (playing && !offlineMode) ? &AudioEngine::renderMetronomeCallback : nullptr;

    const int mixerLatency = mixerEngine.processBlock(
        project,
        curBeat,
        bpm,
        outputChannelData,
        numOutputChannels,
        numSamples,
        &AudioEngine::renderTrackSourceCallback,
        &srcCtx,
        metroFn,
        &metroCtx,
        listenOut);

    if (!offlineMode && outputChannelData != nullptr && outputChannelData[0] != nullptr)
    {
        const float* outR = (numOutputChannels > 1 && outputChannelData[1] != nullptr)
            ? outputChannelData[1]
            : outputChannelData[0];
        pushSpectrumSamples(outputChannelData[0], outR, numSamples);
    }

    if (playing)
        playheadBeatAtomic.store(nextBeat, std::memory_order_relaxed);
    else if (scrubRem > 0)
        scrubRemainingSamplesAtomic.store(std::max(0, scrubRem - numSamples), std::memory_order_release);

    reportedWarpLatencyAtomic.store(srcCtx.maxReportedWarpLatency.load(std::memory_order_relaxed), std::memory_order_relaxed);
    reportedMixerLatencyAtomic.store(mixerLatency, std::memory_order_relaxed);
    hqCacheActiveCountAtomic.store(srcCtx.activeHqCacheCount.load(std::memory_order_relaxed), std::memory_order_relaxed);

    const double elapsedMs = juce::Time::getMillisecondCounterHiRes() - tStart;
    const double budgetMs = (static_cast<double>(numSamples) / currentSampleRate) * 1000.0;
    const float load = budgetMs > 0.0 ? static_cast<float>(elapsedMs / budgetMs) : 0.0f;
    cpuLoadAtomic.store(cpuLoadAtomic.load(std::memory_order_relaxed) * 0.85f + load * 0.15f, std::memory_order_relaxed);
}

void AudioEngine::pushSpectrumSamples(const float* left, const float* right, int numSamples)
{
    for (int s = 0; s < numSamples; ++s)
    {
        fftFifo[static_cast<size_t>(fftFifoIndex++)] = 0.5f * (left[s] + right[s]);
        if (fftFifoIndex >= kFftSize)
        {
            fftFifoIndex = 0;
            std::array<float, kFftSize * 2> work {};
            std::copy(fftFifo.begin(), fftFifo.end(), work.begin());
            fftWindow.multiplyWithWindowingTable(work.data(), kFftSize);
            forwardFft.performFrequencyOnlyForwardTransform(work.data());

            const juce::SpinLock::ScopedTryLockType sl(fftLock);
            if (sl.isLocked())
            {
                for (int i = 0; i < kFftSize / 2; ++i)
                {
                    const float mag = work[static_cast<size_t>(i)] / static_cast<float>(kFftSize * 0.5f);
                    const float db = 20.0f * std::log10(std::max(1e-5f, mag));
                    const float norm = std::clamp((db + 64.0f) / 64.0f, 0.0f, 1.0f);
                    spectrumBins[static_cast<size_t>(i)] = std::max(norm, spectrumBins[static_cast<size_t>(i)] * 0.78f);
                }
            }
        }
    }
}

void AudioEngine::copySpectrumMagnitudes(std::array<float, kFftSize / 2>& outMagnitudes) const
{
    const juce::SpinLock::ScopedLockType sl(fftLock);
    outMagnitudes = spectrumBins;
}

EngineTelemetry AudioEngine::getTelemetry() const
{
    // 100% LOCK-FREE telemetry snapshot (never acquires projectLock — safe at 60 fps with 100 channels!)
    EngineTelemetry t;
    t.playing = playingAtomic.load(std::memory_order_relaxed);
    t.recording = recordingAtomic.load(std::memory_order_relaxed);
    t.playheadBeat = playheadBeatAtomic.load(std::memory_order_relaxed);
    t.sampleRate = currentSampleRate;
    t.bufferSize = currentBlockSize;
    t.warpLatencySamples = reportedWarpLatencyAtomic.load(std::memory_order_relaxed);
    t.mixerLatencySamples = reportedMixerLatencyAtomic.load(std::memory_order_relaxed);
    t.hqCacheActiveCount = hqCacheActiveCountAtomic.load(std::memory_order_relaxed);
    t.hqCachePendingJobs = stretchCache.getPendingJobsCount();
    t.cpuLoad = cpuLoadAtomic.load(std::memory_order_relaxed);
    t.anySoloActive = anySoloActiveAtomic.load(std::memory_order_relaxed);

    const auto mainM = mixerEngine.readMainMeter();
    t.masterMeter.peakL = mainM.peakL;
    t.masterMeter.peakR = mainM.peakR;
    t.masterMeter.rmsL = mainM.rmsL;
    t.masterMeter.rmsR = mainM.rmsR;
    t.masterMeter.clipL = mainM.clipL;
    t.masterMeter.clipR = mainM.clipR;
    t.limiterGrDb = mainM.limiterGrDb;
    t.masterLufsMomentary = mainM.lufsMomentary;
    t.masterLufsShortTerm = mainM.lufsShortTerm;
    t.masterLufsIntegrated = mainM.lufsIntegrated;

    const auto listenM = mixerEngine.readListenBusMeter();
    t.listenBusMeter.peakL = listenM.peakL;
    t.listenBusMeter.peakR = listenM.peakR;
    t.listenBusMeter.rmsL = listenM.rmsL;
    t.listenBusMeter.rmsR = listenM.rmsR;
    t.listenBusMeter.clipL = listenM.clipL;
    t.listenBusMeter.clipR = listenM.clipR;

    if (auto* dev = deviceManager.getCurrentAudioDevice())
        t.activeDeviceName = dev->getTypeName() + ": " + dev->getName();
    else
        t.activeDeviceName = "Offline / Virtual Engine";

    const size_t nCh = mixerEngine.getMeterChannelCount();
    t.trackMeters.resize(nCh);
    for (size_t i = 0; i < nCh; ++i)
    {
        const auto m = mixerEngine.readChannelMeter(i);
        t.trackMeters[i].peakL = m.peakL;
        t.trackMeters[i].peakR = m.peakR;
        t.trackMeters[i].rmsL = m.rmsL;
        t.trackMeters[i].rmsR = m.rmsR;
        t.trackMeters[i].compGrDb = m.compGrDb;
        t.trackMeters[i].clipL = m.clipL;
        t.trackMeters[i].clipR = m.clipR;
    }
    return t;
}

// =============================================================================
// JUCE AudioIODeviceCallback hooks
// =============================================================================
void AudioEngine::audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                                   int numInputChannels,
                                                   float* const* outputChannelData,
                                                   int numOutputChannels,
                                                   int numSamples,
                                                   const juce::AudioIODeviceCallbackContext&)
{
    renderBlock(inputChannelData, numInputChannels, outputChannelData, numOutputChannels, numSamples, false);
}

void AudioEngine::audioDeviceAboutToStart(juce::AudioIODevice* device)
{
    if (device)
    {
        const double rawSr = device->getCurrentSampleRate();
        const int rawBs = device->getCurrentBufferSizeSamples();
        const double safeSr = (std::isfinite(rawSr) && rawSr >= 8000.0 && rawSr <= 384000.0) ? rawSr : 48000.0;
        const int safeBs = std::clamp(rawBs > 0 ? rawBs : 512, 32, 8192);
        prepareOffline(safeSr, safeBs, StretchQualityMode::RealTime);
    }
}

void AudioEngine::audioDeviceStopped()
{
    const juce::ScopedLock sl(projectLock);
    for (auto& rt : runtimes)
        rt->resetAllNotes();
}

} // namespace sluga
