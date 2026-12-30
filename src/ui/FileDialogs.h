#pragma once

#include "services/AutoSaveService.h"
#include "services/ExportService.h"
#include "services/ImportService.h"
#include "services/PreferencesManager.h"
#include "services/ProjectManager.h"
#include "warp/StretchCache.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace sluga
{

enum class UnsavedChoice
{
    Save = 0,
    DontSave,
    Cancel
};

class FileDialogs
{
public:
    static void showError(const juce::String& title, const juce::String& message);
    static void showInfo(const juce::String& title, const juce::String& message);

    // Save / Don't Save / Cancel prompt (New, Open, Close, Exit)
    static void showUnsavedChangesPrompt(const juce::String& actionName,
                                         const juce::String& projectTitle,
                                         std::function<void(UnsavedChoice)> onChoice);

    // Revert / Cancel ONLY prompt (Revert to Last Saved)
    static void showRevertConfirmPrompt(const juce::String& projectTitle,
                                        std::function<void(bool confirmed)> onChoice);

    // Crash recovery prompt at startup
    static void showCrashRecoveryDialog(const CrashRecoveryInfo& info,
                                        std::function<void(bool recover)> onChoice);

    // Simple text input dialog (Save as Template, Save Copy name)
    static void showTextInputDialog(const juce::String& title,
                                    const juce::String& label,
                                    const juce::String& initialValue,
                                    const juce::String& okText,
                                    std::function<void(const juce::String&)> onConfirmed);

    // 1. New Project dialog (Name, Location, SR, Bit Depth, Tempo, Time Sig, Key/Scale)
    static void showNewProjectDialog(const PreferencesManager& prefs,
                                     std::function<void(const NewProjectOptions&)> onCreate);

    // 2. Missing Audio & Plugins dialog with manual audio relink
    static void showMissingAssetsDialog(const OpenProjectResult& openResult,
                                        ProjectManager& projectManager,
                                        std::function<void()> onAssetsChanged);

    // 3. Restore from Backup dialog
    static void showRestoreBackupDialog(const std::vector<BackupEntry>& backups,
                                        std::function<void(const juce::File&)> onRestore);

    // 4. Import Audio options dialog
    static void showImportAudioOptionsDialog(int fileCount,
                                             double projectSampleRate,
                                             std::function<void(const ImportAudioOptions&)> onConfirm);

    // 5. Import MIDI options dialog
    static void showImportMidiOptionsDialog(const juce::String& fileName,
                                            std::function<void(const ImportMidiOptions&)> onConfirm);

    // 6. Import Tracks from Another Project dialog
    static void showImportTracksDialog(const juce::File& sourceProjectFile,
                                       const std::vector<ExternalTrackSummary>& tracks,
                                       std::function<void(const std::vector<int>&, bool copyMedia)> onConfirm);

    // 7. Export Audio dialog with progress bar & Cancel button
    static void showExportAudioDialog(const Project& project,
                                      ExportScope initialScope,
                                      const juce::File& defaultExportsDir,
                                      ExportService& exportService,
                                      std::function<void(const ExportResult&)> onComplete);

    // 8. Project Settings dialog
    static void showProjectSettingsDialog(const Project& currentProject,
                                          std::function<void(const Project& updated)> onApply);

    // 9. Project Media and Cleanup dialog (with Recycle Bin confirmation)
    static void showProjectMediaCleanupDialog(ProjectManager& projectManager,
                                              std::function<void(const juce::String&)> onStatus);

    // 10. Preferences dialog (Ctrl+,)
    static void showPreferencesDialog(PreferencesManager& prefsManager,
                                      std::function<void()> onSaved,
                                      StretchCache* stretchCache = nullptr);

    // 11. Audio / ASIO Settings dialog (File Menu -> Audio / ASIO Settings..., Ctrl+Alt+,)
    static void showAudioAsioSettingsDialog(class AudioEngine& audioEngine,
                                            PreferencesManager& prefsManager,
                                            std::function<void(const juce::String&)> onStatus);
};

} // namespace sluga
