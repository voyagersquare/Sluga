#include "engine/AudioEngine.h"
#include "model/ProjectSerializer.h"
#include "services/FileUtils.h"

#include <algorithm>
#include <cmath>

namespace sluga
{

namespace
{
inline float dbToGain(float db)
{
    if (db <= -59.5f)
        return 0.0f;
    return std::pow(10.0f, db / 20.0f);
}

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
    fenderAmp.prepare(sr, blockSize);
    eq.prepare(sr, blockSize);
    compressor.prepare(sr, blockSize);
    verb.prepare(sr, blockSize);
    delay.prepare(sr, blockSize);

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

juce::String AudioEngine::initializeAudioDevice()
{
    if (audioDeviceStarted)
        return {};

    // Try 2 inputs, 2 outputs first; fall back to 0 inputs, 2 outputs if no mic/interface
    auto err = deviceManager.initialiseWithDefaultDevices(2, 2);
    if (err.isNotEmpty())
        err = deviceManager.initialiseWithDefaultDevices(0, 2);

    if (err.isEmpty())
    {
        deviceManager.addAudioCallback(this);
        for (const auto& info : juce::MidiInput::getAvailableDevices())
        {
            deviceManager.setMidiInputDeviceEnabled(info.identifier, true);
            deviceManager.addMidiInputDeviceCallback(info.identifier, this);
        }
        audioDeviceStarted = true;
    }
    return err;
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

    trackScratch.setSize(2, currentBlockSize);
    sendABuffer.setSize(2, currentBlockSize);
    sendBBuffer.setSize(2, currentBlockSize);
    masterScratch.setSize(2, currentBlockSize);

    returnAVerb.prepare(currentSampleRate, currentBlockSize);
    returnBDelay.prepare(currentSampleRate, currentBlockSize);
    masterLimiter.prepare(currentSampleRate, currentBlockSize);
    metroDrumRack.prepare(currentSampleRate, currentBlockSize);
    pluginHost.prepareAllInstances(currentSampleRate, currentBlockSize);

    ensureRuntimeCount(project.tracks.size());
    for (auto& rt : runtimes)
        rt->prepare(currentSampleRate, currentBlockSize, currentWarpQuality);

    rebuildTempoMapFromProject();
    syncWarpPlayersFromProject(currentWarpQuality);
}

void AudioEngine::ensureRuntimeCount(size_t count)
{
    while (runtimes.size() < count)
    {
        auto rt = std::make_unique<TrackRuntime>();
        rt->prepare(currentSampleRate, currentBlockSize, currentWarpQuality);
        runtimes.push_back(std::move(rt));
    }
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
    projectRevisionAtomic.fetch_add(1, std::memory_order_relaxed);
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
    for (auto& track : targetProject.tracks)
    {
        for (auto& dev : track.devices)
        {
            if (dev.type == DeviceType::Vst3Plugin)
            {
                const auto state = pluginHost.getPluginStateBase64(dev.id);
                if (state.isNotEmpty())
                    dev.vst3StateBase64 = state;
            }
        }
    }
}

void AudioEngine::restoreAllPluginStates(const Project& sourceProject)
{
    for (const auto& track : sourceProject.tracks)
    {
        for (const auto& dev : track.devices)
        {
            if (dev.type == DeviceType::Vst3Plugin && dev.pluginIdentifier.isNotEmpty())
            {
                auto inst = pluginHost.getOrCreateInstance(dev.id, dev.pluginIdentifier, currentSampleRate, currentBlockSize);
                if (inst && dev.vst3StateBase64.isNotEmpty())
                    pluginHost.setPluginStateBase64(dev.id, dev.vst3StateBase64);
            }
        }
    }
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

bool AudioEngine::undo()
{
    const juce::ScopedLock sl(projectLock);
    if (!history.canUndo())
        return false;
    const auto prevJson = history.undo(ProjectSerializer::toJson(project));
    Project restored;
    if (!ProjectSerializer::fromJson(prevJson, restored))
        return false;
    project = std::move(restored);
    ensureRuntimeCount(project.tracks.size());
    rebuildTempoMapFromProject();
    syncWarpPlayersFromProject(currentWarpQuality);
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
    project = std::move(restored);
    ensureRuntimeCount(project.tracks.size());
    rebuildTempoMapFromProject();
    syncWarpPlayersFromProject(currentWarpQuality);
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
                                  double blockEndBeat, const Project& p, int numSamples)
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
        DeviceState ds = DeviceState::makeDefault(DeviceType::DrumRack);
        ds.setParam("gain", 0.55f * gain);
        metroDrumRack.process(masterBuf, ds);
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
// Core Stereo Audio Engine Render Block
// =============================================================================
void AudioEngine::renderBlock(const float* const* inputChannelData, int numInputChannels,
                              float* const* outputChannelData, int numOutputChannels,
                              int numSamples, bool offlineMode)
{
    juce::ScopedNoDenormals noDenormals;

    if (numSamples <= 0 || numOutputChannels <= 0)
        return;

    const double tStart = juce::Time::getMillisecondCounterHiRes();

    for (int ch = 0; ch < numOutputChannels; ++ch)
        if (outputChannelData[ch])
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

    if (trackScratch.getNumSamples() < numSamples)
    {
        trackScratch.setSize(2, numSamples, false, false, true);
        sendABuffer.setSize(2, numSamples, false, false, true);
        sendBBuffer.setSize(2, numSamples, false, false, true);
        masterScratch.setSize(2, numSamples, false, false, true);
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

    // Check if any track is soloed (for Fender Studio Pro 8.2 Dim Solo!)
    bool anySolo = false;
    for (const auto& t : project.tracks)
        if (t.soloed) { anySolo = true; break; }

    sendABuffer.clear(0, numSamples);
    sendBBuffer.clear(0, numSamples);
    masterScratch.clear(0, numSamples);

    int maxReportedWarpLatency = 0;

    // -------------------------------------------------------------------------
    // Process Each Track
    // -------------------------------------------------------------------------
    for (size_t ti = 0; ti < project.tracks.size(); ++ti)
    {
        auto& track = project.tracks[ti];
        auto& rt = *runtimes[ti];
        trackScratch.clear(0, numSamples);

        // 1. Live audio input monitoring for armed Audio / Guitar tracks
        if ((track.monitorInput || (track.armed && recordingAtomic.load(std::memory_order_relaxed)))
            && (track.type == TrackType::Audio || track.type == TrackType::Guitar)
            && inputChannelData != nullptr && numInputChannels > 0 && inputChannelData[0] != nullptr)
        {
            trackScratch.addFrom(0, 0, inputChannelData[0], numSamples);
            const float* inR = (numInputChannels > 1 && inputChannelData[1] != nullptr) ? inputChannelData[1] : inputChannelData[0];
            trackScratch.addFrom(1, 0, inR, numSamples);
        }

        // 2. Schedule MIDI & Warped Audio Clips (Session Clip overrides Arrangement per track!)
        if (playing)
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
                const double sEnd = sStart + blockBeats;
                if (clip.type == ClipType::Midi)
                {
                    triggerMidiClip(clip, sStart, sEnd, true, std::max(0.5, clip.loopLengthBeats));
                }
                else if (clip.type == ClipType::Audio && clip.audio.isValid())
                {
                    rt.sessionWarpPlayer.renderBlock(trackScratch.getWritePointer(0),
                                                     trackScratch.getWritePointer(1),
                                                     numSamples,
                                                     sStart,
                                                     activeTempoMap,
                                                     false);
                    maxReportedWarpLatency = std::max(maxReportedWarpLatency,
                                                      rt.sessionWarpPlayer.getReportedEngineLatencySamples());
                }
                rt.sessionPlayBeat = wrapBeat(sEnd, std::max(0.5, clip.loopLengthBeats));
            }
            else
            {
                if (wrappedLoop)
                    rt.resetAllNotes();

                // MIDI arrangement clips
                for (const auto& clip : track.arrangementClips)
                {
                    if (clip.type != ClipType::Midi)
                        continue;
                    const double clipEnd = clip.startBeat + clip.lengthBeats;
                    if (curBeat + blockBeats <= clip.startBeat || curBeat >= clipEnd)
                        continue;

                    const double localStart = std::max(0.0, curBeat - clip.startBeat);
                    const double localEnd = std::min(clip.lengthBeats, (curBeat + blockBeats) - clip.startBeat);
                    triggerMidiClip(clip, localStart, localEnd, clip.looping, clip.loopLengthBeats);
                }

                // Warped / Followed / Unwarped Audio arrangement clips via lock-free ClipWarpPlayer
                float* dstL = trackScratch.getWritePointer(0);
                float* dstR = trackScratch.getWritePointer(1);
                for (int pi = 0; pi < rt.activeArrangementPlayerCount && pi < kMaxArrangementWarpPlayers; ++pi)
                {
                    auto& player = rt.arrangementWarpPlayers[static_cast<size_t>(pi)];
                    if (player.renderBlock(dstL, dstR, numSamples, curBeat, activeTempoMap, wrappedLoop))
                        maxReportedWarpLatency = std::max(maxReportedWarpLatency, player.getReportedEngineLatencySamples());
                }
            }
        }
        else if (scrubRem > 0 && !offlineMode)
        {
            float* dstL = trackScratch.getWritePointer(0);
            float* dstR = trackScratch.getWritePointer(1);
            for (int pi = 0; pi < rt.activeArrangementPlayerCount && pi < kMaxArrangementWarpPlayers; ++pi)
            {
                rt.arrangementWarpPlayers[static_cast<size_t>(pi)].renderScrubBlock(
                    dstL, dstR, numSamples, scrubBeat, scrubAge, scrubTotal);
            }
        }

        // 3. Process Horizontal Device Chain (Instrument -> Amp -> EQ -> Comp -> Verb -> Delay -> VST3)
        juce::AudioBuffer<float> trackSlice(trackScratch.getArrayOfWritePointers(), 2, numSamples);
        for (const auto& dev : track.devices)
        {
            if (dev.bypassed)
                continue;
            switch (dev.type)
            {
                case DeviceType::PolySynth:
                    rt.polySynth.process(trackSlice, dev);
                    break;
                case DeviceType::DrumRack:
                    rt.drumRack.process(trackSlice, dev);
                    break;
                case DeviceType::FenderAmp:
                    rt.fenderAmp.process(trackSlice, dev);
                    break;
                case DeviceType::ParametricEQ:
                    rt.eq.process(trackSlice, dev);
                    break;
                case DeviceType::StudioCompressor:
                    rt.compressor.process(trackSlice, dev);
                    break;
                case DeviceType::StudioVerb:
                    rt.verb.process(trackSlice, dev);
                    break;
                case DeviceType::StereoDelay:
                    rt.delay.process(trackSlice, dev, bpm);
                    break;
                case DeviceType::Vst3Plugin:
                {
                    if (auto inst = pluginHost.getOrCreateInstance(dev.id, dev.pluginIdentifier, currentSampleRate, currentBlockSize))
                    {
                        juce::MidiBuffer emptyMidi;
                        inst->processBlock(trackSlice, emptyMidi);
                    }
                    break;
                }
            }
        }

        // 4. Track Volume + Trim Gain + Volume Automation + Pan + Solo / Fender Dim Solo
        float autoScale = 1.0f;
        if (track.volumeAutomation.enabled)
        {
            const float norm = track.volumeAutomation.evaluateAt(curBeat, 0.78f);
            // Map 0..1 to -48..+6 dB curve (0.78 ~= 0 dB unity)
            const float autoDb = (norm <= 0.01f) ? -60.0f : (-48.0f + norm * 54.0f);
            autoScale = dbToGain(autoDb);
        }

        float totalGain = dbToGain(track.volumeDb + track.trimDb) * autoScale;
        if (track.muted)
        {
            totalGain = 0.0f;
        }
        else if (anySolo && !track.soloed)
        {
            // Fender Studio Pro 8.2 Dim Solo: -12 dB contextual dim instead of hard mute!
            totalGain *= project.dimSoloEnabled ? dbToGain(-12.0f) : 0.0f;
        }

        const float panAngle = (std::clamp(track.pan, -1.0f, 1.0f) + 1.0f) * 0.25f * 3.14159265f;
        const float panL = std::cos(panAngle) * 1.41421356f;
        const float panR = std::sin(panAngle) * 1.41421356f;

        const float gL = totalGain * panL;
        const float gR = totalGain * panR;
        const float sendAG = totalGain * dbToGain(track.sendADb);
        const float sendBG = totalGain * dbToGain(track.sendBDb);

        const float* tL = trackSlice.getReadPointer(0);
        const float* tR = trackSlice.getReadPointer(1);
        float* mL = masterScratch.getWritePointer(0);
        float* mR = masterScratch.getWritePointer(1);
        float* saL = sendABuffer.getWritePointer(0);
        float* saR = sendABuffer.getWritePointer(1);
        float* sbL = sendBBuffer.getWritePointer(0);
        float* sbR = sendBBuffer.getWritePointer(1);

        float pkL = 0.0f, pkR = 0.0f, sqL = 0.0f, sqR = 0.0f;
        for (int s = 0; s < numSamples; ++s)
        {
            const float outL = tL[s] * gL;
            const float outR = tR[s] * gR;
            mL[s] += outL;
            mR[s] += outR;

            if (sendAG > 1e-4f)
            {
                saL[s] += tL[s] * sendAG;
                saR[s] += tR[s] * sendAG;
            }
            if (sendBG > 1e-4f)
            {
                sbL[s] += tL[s] * sendBG;
                sbR[s] += tR[s] * sendBG;
            }

            pkL = std::max(pkL, std::abs(outL));
            pkR = std::max(pkR, std::abs(outR));
            sqL += outL * outL;
            sqR += outR * outR;
        }

        // Smooth meter decay
        rt.peakL = std::max(pkL, rt.peakL * 0.84f);
        rt.peakR = std::max(pkR, rt.peakR * 0.84f);
        rt.rmsL = std::sqrt(sqL / static_cast<float>(numSamples));
        rt.rmsR = std::sqrt(sqR / static_cast<float>(numSamples));
    }

    // -------------------------------------------------------------------------
    // Process Global Return Buses (Return A: Studio Verb, Return B: Sync Delay)
    // -------------------------------------------------------------------------
    {
        juce::AudioBuffer<float> saSlice(sendABuffer.getArrayOfWritePointers(), 2, numSamples);
        DeviceState verbReturn = DeviceState::makeDefault(DeviceType::StudioVerb);
        verbReturn.setParam("size", 0.78f);
        verbReturn.setParam("damping", 0.40f);
        verbReturn.setParam("width", 0.95f);
        verbReturn.setParam("mix", 1.0f);
        returnAVerb.process(saSlice, verbReturn);

        const float retAG = dbToGain(project.returnAVerbDb);
        masterScratch.addFrom(0, 0, saSlice, 0, 0, numSamples, retAG);
        masterScratch.addFrom(1, 0, saSlice, 1, 0, numSamples, retAG);

        juce::AudioBuffer<float> sbSlice(sendBBuffer.getArrayOfWritePointers(), 2, numSamples);
        DeviceState delReturn = DeviceState::makeDefault(DeviceType::StereoDelay);
        delReturn.setParam("divL", 2.0f); // 1/8 Dotted
        delReturn.setParam("divR", 3.0f); // 1/4
        delReturn.setParam("feedback", 0.42f);
        delReturn.setParam("mix", 1.0f);
        returnBDelay.process(sbSlice, delReturn, bpm);

        const float retBG = dbToGain(project.returnBDelayDb);
        masterScratch.addFrom(0, 0, sbSlice, 0, 0, numSamples, retBG);
        masterScratch.addFrom(1, 0, sbSlice, 1, 0, numSamples, retBG);
    }

    // -------------------------------------------------------------------------
    // Metronome + Master Bus Volume + Master Brickwall Limiter
    // -------------------------------------------------------------------------
    juce::AudioBuffer<float> masterSlice(masterScratch.getArrayOfWritePointers(), 2, numSamples);
    if (playing && !offlineMode)
        renderMetronome(masterSlice, curBeat, curBeat + blockBeats, project, numSamples);

    const float masterGain = dbToGain(project.masterVolumeDb);
    masterSlice.applyGain(masterGain);
    masterLimiter.process(masterSlice, project.masterLimiterEnabled);

    // Copy to hardware output + measure Master Peak/RMS + push FFT spectrum
    const float* mL = masterSlice.getReadPointer(0);
    const float* mR = masterSlice.getReadPointer(1);
    float mPkL = 0.0f, mPkR = 0.0f, mSqL = 0.0f, mSqR = 0.0f;
    for (int s = 0; s < numSamples; ++s)
    {
        const float l = std::isfinite(mL[s]) ? mL[s] : 0.0f;
        const float r = std::isfinite(mR[s]) ? mR[s] : 0.0f;
        if (outputChannelData[0]) outputChannelData[0][s] = l;
        if (numOutputChannels > 1 && outputChannelData[1]) outputChannelData[1][s] = r;
        mPkL = std::max(mPkL, std::abs(l));
        mPkR = std::max(mPkR, std::abs(r));
        mSqL += l * l;
        mSqR += r * r;
    }

    masterPeakL.store(std::max(mPkL, masterPeakL.load(std::memory_order_relaxed) * 0.85f), std::memory_order_relaxed);
    masterPeakR.store(std::max(mPkR, masterPeakR.load(std::memory_order_relaxed) * 0.85f), std::memory_order_relaxed);
    masterRmsL.store(std::sqrt(mSqL / static_cast<float>(numSamples)), std::memory_order_relaxed);
    masterRmsR.store(std::sqrt(mSqR / static_cast<float>(numSamples)), std::memory_order_relaxed);

    if (!offlineMode)
        pushSpectrumSamples(mL, mR, numSamples);

    if (playing)
        playheadBeatAtomic.store(nextBeat, std::memory_order_relaxed);
    else if (scrubRem > 0)
        scrubRemainingSamplesAtomic.store(std::max(0, scrubRem - numSamples), std::memory_order_release);

    reportedWarpLatencyAtomic.store(maxReportedWarpLatency, std::memory_order_relaxed);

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
    EngineTelemetry t;
    t.playing = playingAtomic.load(std::memory_order_relaxed);
    t.recording = recordingAtomic.load(std::memory_order_relaxed);
    t.playheadBeat = playheadBeatAtomic.load(std::memory_order_relaxed);
    t.sampleRate = currentSampleRate;
    t.bufferSize = currentBlockSize;
    t.warpLatencySamples = reportedWarpLatencyAtomic.load(std::memory_order_relaxed);
    t.hqCachePendingJobs = stretchCache.getStats().pendingJobs;
    t.cpuLoad = cpuLoadAtomic.load(std::memory_order_relaxed);
    t.masterMeter.peakL = masterPeakL.load(std::memory_order_relaxed);
    t.masterMeter.peakR = masterPeakR.load(std::memory_order_relaxed);
    t.masterMeter.rmsL = masterRmsL.load(std::memory_order_relaxed);
    t.masterMeter.rmsR = masterRmsR.load(std::memory_order_relaxed);
    t.limiterGrDb = masterLimiter.getGainReductionDb();

    if (auto* dev = deviceManager.getCurrentAudioDevice())
        t.activeDeviceName = dev->getTypeName() + ": " + dev->getName();
    else
        t.activeDeviceName = "Offline / Virtual Engine";

    const juce::ScopedTryLock sl(projectLock);
    if (sl.isLocked())
    {
        int cachedActive = 0;
        t.trackMeters.resize(runtimes.size());
        for (size_t i = 0; i < runtimes.size(); ++i)
        {
            t.trackMeters[i].peakL = runtimes[i]->peakL;
            t.trackMeters[i].peakR = runtimes[i]->peakR;
            t.trackMeters[i].rmsL = runtimes[i]->rmsL;
            t.trackMeters[i].rmsR = runtimes[i]->rmsR;
            t.trackMeters[i].compGrDb = runtimes[i]->compressor.getGainReductionDb();

            for (int pi = 0; pi < runtimes[i]->activeArrangementPlayerCount && pi < kMaxArrangementWarpPlayers; ++pi)
                if (runtimes[i]->arrangementWarpPlayers[static_cast<size_t>(pi)].isUsingHqCache())
                    ++cachedActive;
            if (runtimes[i]->sessionWarpPlayer.isUsingHqCache())
                ++cachedActive;
        }
        t.hqCacheActiveCount = cachedActive;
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
        prepareOffline(device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples());
}

void AudioEngine::audioDeviceStopped()
{
    const juce::ScopedLock sl(projectLock);
    for (auto& rt : runtimes)
        rt->resetAllNotes();
}

} // namespace sluga
