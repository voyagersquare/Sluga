#pragma once

#include "engine/AudioEngine.h"
#include "services/PreferencesManager.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

namespace sluga
{

enum class ExportAudioFormat
{
    Wav = 0,
    Aiff,
    Flac,
    Mp3
};

enum class ExportScope
{
    FullSong = 0,
    LoopOrRange,
    CustomRange,
    StemsIndividualTracks
};

struct ExportAudioOptions
{
    ExportAudioFormat format = ExportAudioFormat::Wav;
    ExportScope scope = ExportScope::FullSong;
    juce::File destinationFileOrFolder; // File for Mixdown/Range, Directory for Stems

    double startBeat = 0.0;
    double endBeat = 16.0;
    double sampleRate = 48000.0; // 44100, 48000, 88200, 96000, 192000
    int bitDepth = 24;           // 16, 24, 32 (32-bit float for WAV)
    bool mono = false;
    bool enableDither = false;   // TPDF dither for 16/24-bit
    bool normalize = false;
    float normalizeTargetDb = -0.3f;
    double tailSeconds = 2.0;    // Reverb & delay decay tail
    bool realTimeRender = false; // false = offline fast render, true = 1x real-time render
};

struct ExportResult
{
    bool ok = false;
    bool cancelled = false;
    int filesWritten = 0;
    StretchQualityMode usedWarpQuality = StretchQualityMode::HighQualityOffline;
    juce::String summary;
    juce::String errorMessage;
};

class ExportService
{
public:
    ExportService(AudioEngine& engine, PreferencesManager& preferences);
    ~ExportService();

    // Non-blocking background export with progress & cancellation
    void startExportAsync(const ExportAudioOptions& opts,
                          std::function<void(float progress, const juce::String& status)> onProgress,
                          std::function<void(ExportResult)> onFinished);
    void cancelExport();
    bool isExportRunning() const;

    // Synchronous export (also used directly in automated C++ tests)
    ExportResult runExportSync(const ExportAudioOptions& opts,
                               std::atomic<bool>& cancelFlag,
                               const std::function<void(float, const juce::String&)>& onProgress = nullptr);

    // Export entire project MIDI tracks + tempo map to standard Type-1 .mid file
    static bool exportMidiFile(const Project& project, const juce::File& destMidiFile, juce::String& errorOut);

    static double computeSongEndBeat(const Project& project);
    static juce::String getExtensionForFormat(ExportAudioFormat fmt);

private:
    class WorkerThread;

    bool renderSinglePass(const Project& projectSnapshot,
                          const ExportAudioOptions& opts,
                          const juce::File& destFile,
                          std::atomic<bool>& cancelFlag,
                          const std::function<void(float)>& passProgress,
                          juce::String& errorOut);

    static void applyNormalize(juce::AudioBuffer<float>& buffer, float targetPeakDb);
    static void applyTpdfDither(juce::AudioBuffer<float>& buffer, int bitDepth);
    bool writeEncodedAudioFile(const juce::AudioBuffer<float>& buffer,
                               const ExportAudioOptions& opts,
                               const juce::File& destFile,
                               juce::String& errorOut);

    AudioEngine& audioEngine;
    PreferencesManager& preferences;
    std::unique_ptr<WorkerThread> worker;
    std::atomic<bool> cancelRequested { false };
};

} // namespace sluga
