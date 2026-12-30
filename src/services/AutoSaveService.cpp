#include "services/AutoSaveService.h"
#include "model/ProjectSerializer.h"
#include "services/FileUtils.h"

#include <algorithm>

namespace sluga
{

AutoSaveService::AutoSaveService(AudioEngine& engine,
                                 ProjectManager& pm,
                                 PreferencesManager& prefs,
                                 const juce::File& sessionLockOverride)
    : audioEngine(engine), projectManager(pm), preferences(prefs)
{
    if (sessionLockOverride != juce::File())
        sessionLockFile = sessionLockOverride;
    else
        sessionLockFile = FileUtils::getAppDataDirectory().getChildFile("session_lock.json");
}

AutoSaveService::~AutoSaveService()
{
    stopTimer();
}

void AutoSaveService::start()
{
    refreshScheduleFromPreferences();
}

void AutoSaveService::stop()
{
    stopTimer();
}

void AutoSaveService::refreshScheduleFromPreferences()
{
    stopTimer();
    const auto p = preferences.get();
    if (p.autoSaveEnabled)
    {
        const int intervalMs = std::clamp(p.autoSaveIntervalMinutes, 1, 60) * 60 * 1000;
        startTimer(intervalMs);
    }
}

juce::File AutoSaveService::resolveBackupsDirectory() const
{
    const auto projDir = projectManager.getCurrentProjectDirectory();
    if (projDir != juce::File() && projDir.isDirectory())
    {
        auto b = projDir.getChildFile("Backups");
        b.createDirectory();
        return b;
    }
    return preferences.getRecoveryDirectory();
}

void AutoSaveService::pruneOldBackups(const juce::File& backupsDir, int maxToKeep) const
{
    if (!backupsDir.isDirectory() || maxToKeep <= 0)
        return;

    auto files = backupsDir.findChildFiles(juce::File::findFiles, false, "*_autosave_*.sluga");
    std::vector<juce::File> sorted(files.begin(), files.end());
    std::sort(sorted.begin(), sorted.end(), [](const juce::File& a, const juce::File& b) {
        if (a.getLastModificationTime() != b.getLastModificationTime())
            return a.getLastModificationTime() > b.getLastModificationTime();
        return a.getFileName() > b.getFileName();
    });

    for (size_t i = static_cast<size_t>(maxToKeep); i < sorted.size(); ++i)
        sorted[i].deleteFile();
}

bool AutoSaveService::triggerAutoSaveNowSync(juce::File* outBackupFile, juce::String* errorOut)
{
    if (!projectManager.hasOpenProject())
        return false;

    const auto backupsDir = resolveBackupsDirectory();
    Project snap = audioEngine.getProjectCopy();
    audioEngine.captureAllPluginStates(snap);

    const auto cleanTitle = FileUtils::sanitizeFileName(snap.title.isEmpty() ? "Project" : snap.title);
    const auto stamp = juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S");
    const auto ms = juce::String(juce::Time::getCurrentTime().getMilliseconds()).paddedLeft('0', 3);
    const juce::File backupFile = backupsDir.getChildFile(cleanTitle + "_autosave_" + stamp + "_" + ms + ".sluga");

    // Preserve relative paths against main project directory, not Backups/!
    const juce::File baseDir = projectManager.getCurrentProjectDirectory();
    const auto json = ProjectSerializer::toJson(snap, baseDir);

    juce::String err;
    if (!FileUtils::atomicWriteTextFile(backupFile, json, err))
    {
        if (errorOut) *errorOut = err;
        return false;
    }

    lastAutoSavedRevision = audioEngine.getProjectRevision();
    pruneOldBackups(backupsDir, preferences.get().maxBackupCount);
    markSessionActive(projectManager.getCurrentProjectFile(), backupFile);

    if (outBackupFile)
        *outBackupFile = backupFile;
    return true;
}

void AutoSaveService::triggerAutoSaveAsync()
{
    if (!projectManager.hasOpenProject() || !audioEngine.isDirty())
        return;

    const uint64_t rev = audioEngine.getProjectRevision();
    if (rev == lastAutoSavedRevision)
        return;

    const auto backupsDir = resolveBackupsDirectory();
    const auto baseDir = projectManager.getCurrentProjectDirectory();
    const auto origFile = projectManager.getCurrentProjectFile();
    const int maxKeep = preferences.get().maxBackupCount;

    Project snap = audioEngine.getProjectCopy();
    audioEngine.captureAllPluginStates(snap);

    savePool.addJob([this, snap = std::move(snap), backupsDir, baseDir, origFile, maxKeep, rev]() mutable {
        const auto cleanTitle = FileUtils::sanitizeFileName(snap.title.isEmpty() ? "Project" : snap.title);
        const auto stamp = juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S");
        const juce::File backupFile = backupsDir.getChildFile(cleanTitle + "_autosave_" + stamp + ".sluga");
        const auto json = ProjectSerializer::toJson(snap, baseDir);

        juce::String err;
        const bool ok = FileUtils::atomicWriteTextFile(backupFile, json, err);
        if (ok)
        {
            pruneOldBackups(backupsDir, maxKeep);
            markSessionActive(origFile, backupFile);
        }

        juce::MessageManager::callAsync([this, ok, backupFile, err, rev]() {
            if (ok)
            {
                lastAutoSavedRevision = rev;
                if (onAutoSaveStatus)
                    onAutoSaveStatus("Auto-save spremljen: " + backupFile.getFileName());
            }
            else if (onAutoSaveStatus)
            {
                onAutoSaveStatus("Auto-save greska: " + err);
            }
        });
    });
}

void AutoSaveService::timerCallback()
{
    if (preferences.get().autoSaveEnabled)
        triggerAutoSaveAsync();
}

void AutoSaveService::markSessionActive(const juce::File& currentProjectFile, const juce::File& latestBackup)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty("active", true);
    obj->setProperty("timestampMs", juce::Time::currentTimeMillis());
    obj->setProperty("projectTitle", audioEngine.getProjectCopy().title);
    obj->setProperty("originalProjectFile", currentProjectFile.getFullPathName());
    if (latestBackup != juce::File())
        obj->setProperty("backupFile", latestBackup.getFullPathName());

    juce::String ignored;
    FileUtils::atomicWriteTextFile(sessionLockFile, juce::JSON::toString(juce::var(obj), false), ignored);
}

void AutoSaveService::markCleanShutdown()
{
    sessionLockFile.deleteFile();
}

CrashRecoveryInfo AutoSaveService::checkCrashRecovery() const
{
    CrashRecoveryInfo info;
    if (!sessionLockFile.existsAsFile())
        return info;

    juce::var parsed;
    if (juce::JSON::parse(sessionLockFile.loadFileAsString(), parsed).failed() || !parsed.isObject())
        return info;

    if (!static_cast<bool>(parsed.getProperty("active", false)))
        return info;

    const juce::File backup(parsed.getProperty("backupFile", "").toString());
    if (!backup.existsAsFile())
        return info;

    info.available = true;
    info.backupFile = backup;
    info.originalProjectFile = juce::File(parsed.getProperty("originalProjectFile", "").toString());
    info.projectTitle = parsed.getProperty("projectTitle", backup.getFileNameWithoutExtension()).toString();
    info.backupTime = backup.getLastModificationTime();
    return info;
}

void AutoSaveService::clearCrashRecoveryMarker()
{
    sessionLockFile.deleteFile();
}

} // namespace sluga
