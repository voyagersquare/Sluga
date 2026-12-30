#pragma once

#include "engine/AudioEngine.h"
#include "model/DawModel.h"
#include "services/PreferencesManager.h"
#include "services/RecentFilesManager.h"

#include <juce_core/juce_core.h>
#include <functional>
#include <vector>

namespace sluga
{

struct NewProjectOptions
{
    juce::String name = "Nova Pjesma";
    juce::File parentDirectory;
    double sampleRate = 48000.0;
    int bitDepth = 24;
    double bpm = 120.0;
    int timeSigNumerator = 4;
    int timeSigDenominator = 4;
    int keyRoot = 0;
    ScaleType keyScale = ScaleType::NaturalMinor;
};

struct TemplateEntry
{
    juce::String name;
    bool isBuiltIn = true;
    juce::File templateFile; // populated when isBuiltIn == false
};

struct MissingAudioAsset
{
    int trackIndex = 0;
    juce::String trackName;
    juce::String clipName;
    juce::String storedPath;
};

struct MissingPluginAsset
{
    int trackIndex = 0;
    juce::String trackName;
    juce::String deviceName;
    juce::String pluginIdentifier;
};

struct OpenProjectResult
{
    bool ok = false;
    juce::String errorMessage;
    Project project;
    juce::File projectFile;
    std::vector<MissingAudioAsset> missingAudio;
    std::vector<MissingPluginAsset> missingPlugins;
};

struct BackupEntry
{
    juce::File file;
    juce::Time modifiedTime;
    juce::int64 sizeBytes = 0;
    juce::String displayLabel;
};

struct MediaFileEntry
{
    juce::File file;
    juce::String relativePath;
    juce::int64 sizeBytes = 0;
    bool used = false;
};

struct MediaAuditResult
{
    std::vector<MediaFileEntry> usedFiles;
    std::vector<MediaFileEntry> unusedFiles;
    juce::int64 totalUnusedBytes = 0;
};

class ProjectManager
{
public:
    ProjectManager(AudioEngine& engine,
                   PreferencesManager& prefs,
                   RecentFilesManager& recent);

    bool hasOpenProject() const { return projectOpen; }
    bool hasSavedFile() const { return currentProjectFile != juce::File(); }
    juce::File getCurrentProjectFile() const { return currentProjectFile; }
    juce::File getCurrentProjectDirectory() const;
    bool isDirty() const { return projectOpen && audioEngine.isDirty(); }

    // 1. Project folder structure: Audio, MIDI, Backups, Exports
    static bool createProjectFolderStructure(const juce::File& projectDir, juce::String& errorOut);

    // 2. Synchronous core operations (safe to run from worker thread or unit tests)
    bool createNewProject(const NewProjectOptions& opts, juce::String& errorOut);
    bool createFromTemplate(const TemplateEntry& tmpl,
                            const juce::File& targetParentDir,
                            const juce::String& newProjectName,
                            juce::String& errorOut);
    std::vector<TemplateEntry> listTemplates() const;
    bool saveAsTemplate(const juce::String& templateName, juce::String& errorOut);

    OpenProjectResult loadProjectFromDisk(const juce::File& file) const;
    void applyLoadedProject(const OpenProjectResult& loaded, bool addToRecent = true);
    bool relinkMissingAudio(const juce::String& missingStoredPath, const juce::File& newAudioFile, juce::String& errorOut);

    bool saveCurrentProject(juce::String& errorOut);
    bool saveProjectAs(const juce::File& destinationSlugaFile, juce::String& errorOut);
    static juce::File computeNextVersionFile(const juce::File& currentFile);
    bool saveNewVersion(juce::File& outNewFile, juce::String& errorOut);
    bool saveCopyWithMedia(const juce::File& destinationDir,
                           const juce::String& newProjectName,
                           juce::File& outNewProjectFile,
                           juce::String& errorOut);

    bool revertToLastSaved(OpenProjectResult& outResult);
    std::vector<BackupEntry> listBackups() const;
    bool restoreFromBackup(const juce::File& backupFile, OpenProjectResult& outResult);

    void closeProject();
    void initializeWithDemoSession();

    // Media audit & Recycle Bin cleanup
    MediaAuditResult auditProjectMedia() const;
    int moveUnusedMediaToRecycleBin(const std::vector<juce::File>& files, juce::StringArray& errorsOut);

    // Non-blocking async wrappers (never block UI thread!)
    void saveCurrentProjectAsync(std::function<void(bool, const juce::String&)> onDone);
    void saveProjectAsAsync(const juce::File& destFile, std::function<void(bool, const juce::String&)> onDone);
    void saveNewVersionAsync(std::function<void(bool, const juce::File&, const juce::String&)> onDone);
    void saveCopyWithMediaAsync(const juce::File& destDir,
                                const juce::String& newName,
                                std::function<void(bool, const juce::File&, const juce::String&)> onDone);
    void openProjectAsync(const juce::File& file, std::function<void(OpenProjectResult)> onDone);

private:
    bool writeProjectSnapshotAtomically(Project snapshot, const juce::File& targetFile, juce::String& errorOut);
    static juce::StringArray collectReferencedMediaPaths(const Project& p, const juce::File& projectDir);

    AudioEngine& audioEngine;
    PreferencesManager& preferences;
    RecentFilesManager& recentFiles;
    juce::ThreadPool ioPool { 2 };

    bool projectOpen = true;
    juce::File currentProjectFile;
};

} // namespace sluga
