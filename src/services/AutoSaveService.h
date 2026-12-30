#pragma once

#include "engine/AudioEngine.h"
#include "services/PreferencesManager.h"
#include "services/ProjectManager.h"

#include <juce_events/juce_events.h>
#include <functional>

namespace sluga
{

struct CrashRecoveryInfo
{
    bool available = false;
    juce::File backupFile;
    juce::File originalProjectFile;
    juce::String projectTitle;
    juce::Time backupTime;
};

class AutoSaveService : private juce::Timer
{
public:
    AutoSaveService(AudioEngine& engine,
                    ProjectManager& projectManager,
                    PreferencesManager& preferences,
                    const juce::File& sessionLockOverride = {});
    ~AutoSaveService() override;

    void start();
    void stop();
    void refreshScheduleFromPreferences();

    // Runs an auto-save snapshot immediately (background thread for async, or sync for unit tests)
    bool triggerAutoSaveNowSync(juce::File* outBackupFile = nullptr, juce::String* errorOut = nullptr);
    void triggerAutoSaveAsync();

    // Crash detection & clean shutdown lifecycle
    void markSessionActive(const juce::File& currentProjectFile, const juce::File& latestBackup = {});
    void markCleanShutdown();
    CrashRecoveryInfo checkCrashRecovery() const;
    void clearCrashRecoveryMarker();

    std::function<void(const juce::String&)> onAutoSaveStatus;

private:
    void timerCallback() override;
    void pruneOldBackups(const juce::File& backupsDir, int maxToKeep) const;
    juce::File resolveBackupsDirectory() const;

    AudioEngine& audioEngine;
    ProjectManager& projectManager;
    PreferencesManager& preferences;
    juce::File sessionLockFile;
    juce::ThreadPool savePool { 1 };
    uint64_t lastAutoSavedRevision = 0;
};

} // namespace sluga
