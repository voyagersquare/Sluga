#pragma once

#include "engine/AudioEngine.h"
#include "services/AutoSaveService.h"
#include "services/ExportService.h"
#include "services/ImportService.h"
#include "services/PreferencesManager.h"
#include "services/ProjectManager.h"
#include "services/RecentFilesManager.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>

namespace sluga
{

class FileMenuController
{
public:
    FileMenuController(AudioEngine& engine,
                       std::function<void(const juce::String&)> onStatusCb,
                       std::function<void()> onUiRefreshCb,
                       std::function<void()> onQuitRequestedCb);
    ~FileMenuController();

    // Builds and shows the exact specified File Menu with disabled states and shortcut hints
    void showFileMenu(juce::Component* targetButton);

    // Keyboard shortcut handler (Alt+F, Ctrl+N/O/W/S/Shift+S/Alt+S/I/Shift+I/Shift+E/,, Alt+F4)
    bool handleKeyPress(const juce::KeyPress& key, juce::Component* fileButtonAnchor);

    // Actions (public so Main.cpp, drag-and-drop, and menu items share one single codepath)
    void actionNewProject();
    void actionNewFromTemplate(const TemplateEntry& tmpl);
    void actionOpenProject();
    void actionOpenSpecificProject(const juce::File& file);
    void actionCloseProject();
    void actionSave(std::function<void(bool)> onDone = nullptr);
    void actionSaveAs(std::function<void(bool)> onDone = nullptr);
    void actionSaveNewVersion();
    void actionSaveCopyWithMedia();
    void actionSaveAsTemplate();
    void actionRevertToLastSaved();
    void actionRestoreFromBackup();

    void actionImportAudioFiles(const std::vector<juce::File>& preselectedFiles = {});
    void actionImportMidiFile(const juce::File& preselectedFile = {});
    void actionImportTracksFromAnotherProject();
    void actionImportAudioFromVideo();

    void actionExportAudio(ExportScope initialScope);
    void actionExportMidiFile();

    void actionProjectSettings();
    void actionProjectMediaAndCleanup();
    void actionAudioAsioSettings();
    void actionPreferences();
    void actionExit();

    // Crash recovery check on startup & clean shutdown marker on exit
    void checkAndOfferCrashRecovery();
    void markCleanShutdown();

    // Window title with '*' on unsaved changes
    juce::String buildWindowTitle() const;

    // File Drag-and-Drop routing (.sluga, .mid/.midi, audio, video)
    void handleDroppedFiles(const juce::StringArray& files);

    // Direct service accessors
    ProjectManager& getProjectManager() { return projectManager; }
    PreferencesManager& getPreferencesManager() { return preferencesManager; }
    RecentFilesManager& getRecentFilesManager() { return recentFilesManager; }
    AutoSaveService& getAutoSaveService() { return autoSaveService; }
    ImportService& getImportService() { return importService; }
    ExportService& getExportService() { return exportService; }

private:
    void guardUnsavedChanges(const juce::String& actionName, std::function<void()> proceed);
    bool projectHasAnyMidiNotes() const;
    juce::File getDefaultExportsDirectory() const;

    AudioEngine& audioEngine;
    PreferencesManager preferencesManager;
    RecentFilesManager recentFilesManager;
    ProjectManager projectManager;
    AutoSaveService autoSaveService;
    ImportService importService;
    ExportService exportService;

    std::function<void(const juce::String&)> onStatus;
    std::function<void()> onUiRefresh;
    std::function<void()> onQuitRequested;

    std::unique_ptr<juce::FileChooser> activeChooser;
};

} // namespace sluga
