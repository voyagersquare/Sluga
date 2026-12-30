#pragma once

#include "engine/AudioEngine.h"
#include "services/PreferencesManager.h"
#include "services/ProjectManager.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <functional>
#include <vector>

namespace sluga
{

struct ImportAudioOptions
{
    bool copyToProjectAudioFolder = true;
    bool convertSampleRate = true;
    bool separateTrackPerFile = true;
    int targetTrackIndex = 0;
    double insertAtBeat = 0.0;
};

struct ImportMidiOptions
{
    bool importTempoMap = true;
    bool splitChannelsToTracks = true;
    bool copyToProjectMidiFolder = true;
    int targetTrackIndex = 0;
    double insertAtBeat = 0.0;
};

struct ImportResult
{
    bool ok = false;
    int importedCount = 0;
    juce::String summary;
    juce::String errorMessage;
};

struct ExternalTrackSummary
{
    int index = 0;
    juce::String name;
    TrackType type = TrackType::Midi;
    int clipCount = 0;
};

class ImportService
{
public:
    ImportService(AudioEngine& engine,
                  ProjectManager& projectManager,
                  PreferencesManager& preferences);

    // 1. Import Audio Files (WAV, AIFF, FLAC, MP3, OGG) with resampling & optional copy into Audio/
    ImportResult importAudioFilesSync(const std::vector<juce::File>& files, const ImportAudioOptions& opts);
    void importAudioFilesAsync(const std::vector<juce::File>& files,
                               const ImportAudioOptions& opts,
                               std::function<void(ImportResult)> onDone);

    // 2. Import MIDI File (.mid/.midi) with tempo map & channel/track split options
    ImportResult importMidiFileSync(const juce::File& midiFile, const ImportMidiOptions& opts);
    void importMidiFileAsync(const juce::File& midiFile,
                             const ImportMidiOptions& opts,
                             std::function<void(ImportResult)> onDone);

    // 3. Import Tracks from Another .sluga Project
    bool inspectExternalProjectTracks(const juce::File& otherProjectFile,
                                      std::vector<ExternalTrackSummary>& outTracks,
                                      juce::String& errorOut) const;
    ImportResult importTracksFromProjectSync(const juce::File& otherProjectFile,
                                             const std::vector<int>& selectedTrackIndices,
                                             bool copyAudioMedia);
    void importTracksFromProjectAsync(const juce::File& otherProjectFile,
                                      const std::vector<int>& selectedTrackIndices,
                                      bool copyAudioMedia,
                                      std::function<void(ImportResult)> onDone);

    // 4. Import Audio from Video (MP4, MKV, MOV, AVI, WEBM via FFmpeg)
    ImportResult importAudioFromVideoSync(const juce::File& videoFile, const ImportAudioOptions& opts);
    void importAudioFromVideoAsync(const juce::File& videoFile,
                                   const ImportAudioOptions& opts,
                                   std::function<void(ImportResult)> onDone);

    juce::String resolveFfmpegExecutable() const;

private:
    static std::shared_ptr<juce::AudioBuffer<float>> resampleBuffer(const juce::AudioBuffer<float>& source,
                                                                    double sourceRate,
                                                                    double targetRate);
    static bool writeWavFileAtomic(const juce::AudioBuffer<float>& buffer,
                                   double sampleRate,
                                   int bitDepth,
                                   const juce::File& destFile,
                                   juce::String& errorOut);

    AudioEngine& audioEngine;
    ProjectManager& projectManager;
    PreferencesManager& preferences;
    juce::AudioFormatManager formatManager;
    juce::ThreadPool workerPool { 2 };
};

} // namespace sluga
