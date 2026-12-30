#pragma once

#include <juce_core/juce_core.h>

namespace sluga
{

struct AppPreferences
{
    bool autoSaveEnabled = true;
    int autoSaveIntervalMinutes = 5;
    int maxBackupCount = 10;
    double defaultSampleRate = 48000.0;
    int defaultBitDepth = 24;
    int stretchCacheMaxSizeMb = 512;
    juce::String defaultProjectsRoot;
    juce::String ffmpegExecutablePath;

    // Audio / ASIO hardware settings (persisted across launches)
    juce::String audioDeviceType;         // e.g. "ASIO", "Windows Audio", "DirectSound", "ALSA"
    juce::String audioOutputDeviceName;
    juce::String audioInputDeviceName;
    double audioSampleRate = 0.0;         // 0 = use device default
    int audioBufferSize = 0;              // 0 = use device default
};

class PreferencesManager
{
public:
    explicit PreferencesManager(const juce::File& storageFileOverride = {});

    AppPreferences get() const;
    bool set(const AppPreferences& prefs, juce::String* errorOut = nullptr);
    void reload();

    juce::File getDefaultProjectsRoot() const;
    juce::File getTemplatesDirectory() const;
    juce::File getRecoveryDirectory() const;
    juce::File getStretchCacheDirectory() const;

private:
    juce::File storageFile;
    mutable juce::CriticalSection lock;
    AppPreferences current;
};

} // namespace sluga
