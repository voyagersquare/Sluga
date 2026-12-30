#include "services/PreferencesManager.h"
#include "services/FileUtils.h"

namespace sluga
{

PreferencesManager::PreferencesManager(const juce::File& storageFileOverride)
{
    if (storageFileOverride != juce::File())
        storageFile = storageFileOverride;
    else
        storageFile = FileUtils::getAppDataDirectory().getChildFile("preferences.json");

    current.defaultProjectsRoot = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
        .getChildFile("Sluga Projects").getFullPathName();
    reload();
}

AppPreferences PreferencesManager::get() const
{
    const juce::ScopedLock sl(lock);
    return current;
}

bool PreferencesManager::set(const AppPreferences& prefs, juce::String* errorOut)
{
    const juce::ScopedLock sl(lock);
    current = prefs;
    current.autoSaveIntervalMinutes = std::clamp(current.autoSaveIntervalMinutes, 1, 60);
    current.maxBackupCount = std::clamp(current.maxBackupCount, 1, 50);
    current.defaultSampleRate = (current.defaultSampleRate < 44100.0 || current.defaultSampleRate > 192000.0)
        ? 48000.0 : current.defaultSampleRate;
    if (current.defaultBitDepth != 16 && current.defaultBitDepth != 24 && current.defaultBitDepth != 32)
        current.defaultBitDepth = 24;
    current.stretchCacheMaxSizeMb = std::clamp(current.stretchCacheMaxSizeMb, 32, 8192);
    if (current.audioSampleRate > 0.0)
        current.audioSampleRate = std::clamp(current.audioSampleRate, 8000.0, 384000.0);
    else
        current.audioSampleRate = 0.0;
    if (current.audioBufferSize > 0)
        current.audioBufferSize = std::clamp(current.audioBufferSize, 16, 8192);
    else
        current.audioBufferSize = 0;

    auto* obj = new juce::DynamicObject();
    obj->setProperty("autoSaveEnabled", current.autoSaveEnabled);
    obj->setProperty("autoSaveIntervalMinutes", current.autoSaveIntervalMinutes);
    obj->setProperty("maxBackupCount", current.maxBackupCount);
    obj->setProperty("defaultSampleRate", current.defaultSampleRate);
    obj->setProperty("defaultBitDepth", current.defaultBitDepth);
    obj->setProperty("stretchCacheMaxSizeMb", current.stretchCacheMaxSizeMb);
    obj->setProperty("defaultProjectsRoot", current.defaultProjectsRoot);
    obj->setProperty("ffmpegExecutablePath", current.ffmpegExecutablePath);
    obj->setProperty("audioDeviceType", current.audioDeviceType);
    obj->setProperty("audioOutputDeviceName", current.audioOutputDeviceName);
    obj->setProperty("audioInputDeviceName", current.audioInputDeviceName);
    obj->setProperty("audioSampleRate", current.audioSampleRate);
    obj->setProperty("audioBufferSize", current.audioBufferSize);

    juce::String err;
    const bool ok = FileUtils::atomicWriteTextFile(storageFile, juce::JSON::toString(juce::var(obj), false), err);
    if (!ok && errorOut)
        *errorOut = err;
    return ok;
}

void PreferencesManager::reload()
{
    const juce::ScopedLock sl(lock);
    if (!storageFile.existsAsFile())
        return;

    juce::var parsed;
    if (juce::JSON::parse(storageFile.loadFileAsString(), parsed).failed() || !parsed.isObject())
        return;

    current.autoSaveEnabled = static_cast<bool>(parsed.getProperty("autoSaveEnabled", true));
    current.autoSaveIntervalMinutes = std::clamp(static_cast<int>(parsed.getProperty("autoSaveIntervalMinutes", 5)), 1, 60);
    current.maxBackupCount = std::clamp(static_cast<int>(parsed.getProperty("maxBackupCount", 10)), 1, 50);
    current.defaultSampleRate = std::clamp(static_cast<double>(parsed.getProperty("defaultSampleRate", 48000.0)), 44100.0, 192000.0);
    current.defaultBitDepth = static_cast<int>(parsed.getProperty("defaultBitDepth", 24));
    current.stretchCacheMaxSizeMb = std::clamp(static_cast<int>(parsed.getProperty("stretchCacheMaxSizeMb", 512)), 32, 8192);
    const auto root = parsed.getProperty("defaultProjectsRoot", "").toString();
    if (root.isNotEmpty())
        current.defaultProjectsRoot = root;
    current.ffmpegExecutablePath = parsed.getProperty("ffmpegExecutablePath", "").toString();
    current.audioDeviceType = parsed.getProperty("audioDeviceType", "").toString();
    current.audioOutputDeviceName = parsed.getProperty("audioOutputDeviceName", "").toString();
    current.audioInputDeviceName = parsed.getProperty("audioInputDeviceName", "").toString();
    const double savedSr = static_cast<double>(parsed.getProperty("audioSampleRate", 0.0));
    current.audioSampleRate = (savedSr >= 8000.0 && savedSr <= 384000.0) ? savedSr : 0.0;
    const int savedBuf = static_cast<int>(parsed.getProperty("audioBufferSize", 0));
    current.audioBufferSize = (savedBuf >= 16 && savedBuf <= 8192) ? savedBuf : 0;
}

juce::File PreferencesManager::getDefaultProjectsRoot() const
{
    const juce::ScopedLock sl(lock);
    juce::File dir(current.defaultProjectsRoot);
    if (dir == juce::File())
        dir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("Sluga Projects");
    dir.createDirectory();
    return dir;
}

juce::File PreferencesManager::getTemplatesDirectory() const
{
    auto dir = FileUtils::getAppDataDirectory().getChildFile("Templates");
    dir.createDirectory();
    return dir;
}

juce::File PreferencesManager::getRecoveryDirectory() const
{
    auto dir = FileUtils::getAppDataDirectory().getChildFile("Recovery");
    dir.createDirectory();
    return dir;
}

juce::File PreferencesManager::getStretchCacheDirectory() const
{
    auto dir = FileUtils::getAppDataDirectory().getChildFile("StretchCache");
    dir.createDirectory();
    return dir;
}

} // namespace sluga
