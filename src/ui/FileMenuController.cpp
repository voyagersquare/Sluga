#include "ui/FileMenuController.h"
#include "services/FileUtils.h"
#include "ui/FileDialogs.h"

namespace sluga
{

namespace
{
enum MenuIds
{
    kNewProject = 100,
    kOpenProject,
    kCloseProject,
    kSave,
    kSaveAs,
    kSaveNewVersion,
    kSaveCopyWithMedia,
    kSaveAsTemplate,
    kRevertToLastSaved,
    kRestoreFromBackup,

    kImportAudio = 200,
    kImportMidi,
    kImportTracksFromProject,
    kImportAudioFromVideo,

    kExportMixdown = 300,
    kExportStems,
    kExportRangeOrLoop,
    kExportMidi,

    kProjectSettings = 400,
    kProjectMediaCleanup,
    kAudioAsioSettings,
    kPreferences,
    kExit,

    kClearRecent = 500,
    kRecentBase = 1000,   // 1000..1009
    kTemplateBase = 2000  // 2000..2099
};
} // namespace

FileMenuController::FileMenuController(AudioEngine& engine,
                                       std::function<void(const juce::String&)> onStatusCb,
                                       std::function<void()> onUiRefreshCb,
                                       std::function<void()> onQuitRequestedCb)
    : audioEngine(engine),
      projectManager(audioEngine, preferencesManager, recentFilesManager),
      autoSaveService(audioEngine, projectManager, preferencesManager),
      importService(audioEngine, projectManager, preferencesManager),
      exportService(audioEngine, preferencesManager),
      onStatus(std::move(onStatusCb)),
      onUiRefresh(std::move(onUiRefreshCb)),
      onQuitRequested(std::move(onQuitRequestedCb))
{
    audioEngine.setStretchCacheDirectory(preferencesManager.getStretchCacheDirectory());
    audioEngine.setStretchCacheMaxSizeMb(preferencesManager.get().stretchCacheMaxSizeMb);
    autoSaveService.onAutoSaveStatus = [this](const juce::String& msg) {
        if (onStatus) onStatus(msg);
    };
    autoSaveService.start();
}

FileMenuController::~FileMenuController()
{
    autoSaveService.stop();
}

bool FileMenuController::projectHasAnyMidiNotes() const
{
    const auto p = audioEngine.getProjectCopy();
    for (const auto& t : p.tracks)
    {
        for (const auto& c : t.arrangementClips)
            if (c.type == ClipType::Midi && !c.notes.empty())
                return true;
        for (const auto& opt : t.sessionClips)
            if (opt && opt->type == ClipType::Midi && !opt->notes.empty())
                return true;
    }
    return false;
}

juce::File FileMenuController::getDefaultExportsDirectory() const
{
    const auto projDir = projectManager.getCurrentProjectDirectory();
    if (projDir != juce::File() && projDir.isDirectory())
    {
        auto exp = projDir.getChildFile("Exports");
        exp.createDirectory();
        return exp;
    }
    return juce::File::getSpecialLocation(juce::File::userMusicDirectory);
}

juce::String FileMenuController::buildWindowTitle() const
{
    if (!projectManager.hasOpenProject())
        return "Sluga DAW " + juce::String(SLUGA_VERSION_STRING) + " - No Project Open";

    const auto title = audioEngine.getProjectCopy().title;
    const juce::String dirtyStar = projectManager.isDirty() ? "*" : "";
    return "Sluga DAW " + juce::String(SLUGA_VERSION_STRING) + " - " + title + dirtyStar;
}

void FileMenuController::checkAndOfferCrashRecovery()
{
    const auto info = autoSaveService.checkCrashRecovery();
    if (!info.available)
        return;

    FileDialogs::showCrashRecoveryDialog(info, [this, info](bool recover) {
        if (recover)
        {
            OpenProjectResult res;
            if (projectManager.restoreFromBackup(info.backupFile, res))
            {
                if (onStatus) onStatus("Sesija oporavljena iz backupa: " + info.backupFile.getFileName());
                if (onUiRefresh) onUiRefresh();
                if (!res.missingAudio.empty() || !res.missingPlugins.empty())
                    FileDialogs::showMissingAssetsDialog(res, projectManager, onUiRefresh);
            }
            else
            {
                FileDialogs::showError("Oporavak nije uspio", res.errorMessage);
            }
        }
        autoSaveService.clearCrashRecoveryMarker();
    });
}

void FileMenuController::markCleanShutdown()
{
    autoSaveService.stop();
    autoSaveService.markCleanShutdown();
}

void FileMenuController::guardUnsavedChanges(const juce::String& actionName, std::function<void()> proceed)
{
    if (!projectManager.hasOpenProject() || !projectManager.isDirty())
    {
        if (proceed) proceed();
        return;
    }

    const auto title = audioEngine.getProjectCopy().title;
    FileDialogs::showUnsavedChangesPrompt(actionName, title, [this, proceed = std::move(proceed)](UnsavedChoice choice) {
        if (choice == UnsavedChoice::Cancel)
        {
            if (onStatus) onStatus("Radnja otkazana.");
            return;
        }
        if (choice == UnsavedChoice::DontSave)
        {
            if (proceed) proceed();
            return;
        }
        // Save first, then proceed ONLY if save succeeded
        actionSave([proceed = std::move(proceed)](bool savedOk) {
            if (savedOk && proceed)
                proceed();
        });
    });
}

// =============================================================================
// Exact File Menu Structure & Disabled State Logic
// =============================================================================
void FileMenuController::showFileMenu(juce::Component* targetButton)
{
    const bool hasOpen = projectManager.hasOpenProject();
    const bool hasSaved = projectManager.hasSavedFile();
    const bool dirty = projectManager.isDirty();
    const auto proj = audioEngine.getProjectCopy();
    const auto backups = hasOpen ? projectManager.listBackups() : std::vector<BackupEntry>{};
    const auto templates = projectManager.listTemplates();
    const auto recent = recentFilesManager.getRecentFiles();

    juce::PopupMenu fileMenu;

    fileMenu.addItem(kNewProject, "New Project...\tCtrl+N", true);

    juce::PopupMenu templateSub;
    if (templates.empty())
    {
        templateSub.addItem(-1, "(No Templates)", false);
    }
    else
    {
        for (size_t i = 0; i < templates.size() && i < 80; ++i)
        {
            const auto label = templates[i].isBuiltIn
                ? templates[i].name
                : (templates[i].name + "  [User]");
            templateSub.addItem(kTemplateBase + static_cast<int>(i), label, true);
        }
    }
    fileMenu.addSubMenu("New from Template", templateSub, true);

    fileMenu.addItem(kOpenProject, "Open Project...\tCtrl+O", true);

    juce::PopupMenu recentSub;
    if (recent.empty())
    {
        recentSub.addItem(-1, "(No Recent Projects)", false);
    }
    else
    {
        for (size_t i = 0; i < recent.size(); ++i)
        {
            const auto label = juce::String(static_cast<int>(i) + 1) + ". "
                             + recent[i].getFileNameWithoutExtension()
                             + "  [" + recent[i].getParentDirectory().getFileName() + "]";
            recentSub.addItem(kRecentBase + static_cast<int>(i), label, true);
        }
    }
    recentSub.addSeparator();
    recentSub.addItem(kClearRecent, "Clear List", !recent.empty());
    fileMenu.addSubMenu("Open Recent", recentSub, true);

    fileMenu.addSeparator();

    fileMenu.addItem(kCloseProject, "Close Project\tCtrl+W", hasOpen);
    fileMenu.addItem(kSave, "Save\tCtrl+S", hasOpen && (dirty || !hasSaved));
    fileMenu.addItem(kSaveAs, "Save As...\tCtrl+Shift+S", hasOpen);
    fileMenu.addItem(kSaveNewVersion, "Save New Version\tCtrl+Alt+S", hasOpen && hasSaved);
    fileMenu.addItem(kSaveCopyWithMedia, "Save Copy with Media...", hasOpen);
    fileMenu.addItem(kSaveAsTemplate, "Save as Template...", hasOpen);
    fileMenu.addItem(kRevertToLastSaved, "Revert to Last Saved", hasOpen && hasSaved && dirty);
    fileMenu.addItem(kRestoreFromBackup, "Restore from Backup...", hasOpen && !backups.empty());

    fileMenu.addSeparator();

    juce::PopupMenu importSub;
    importSub.addItem(kImportAudio, "Audio Files...\tCtrl+I", hasOpen);
    importSub.addItem(kImportMidi, "MIDI File...\tCtrl+Shift+I", hasOpen);
    importSub.addItem(kImportTracksFromProject, "Tracks from Another Project...", hasOpen);
    importSub.addItem(kImportAudioFromVideo, "Audio from Video...", hasOpen);
    fileMenu.addSubMenu("Import", importSub, hasOpen);

    juce::PopupMenu exportSub;
    const bool hasTracks = !proj.tracks.empty();
    const bool hasLoopRange = proj.loopEndBeat > proj.loopStartBeat + 0.25;
    exportSub.addItem(kExportMixdown, "Audio Mixdown...\tCtrl+Shift+E", hasOpen && hasTracks && !exportService.isExportRunning());
    exportSub.addItem(kExportStems, "Stems / Individual Tracks...", hasOpen && hasTracks && !exportService.isExportRunning());
    exportSub.addItem(kExportRangeOrLoop, "Selected Range or Loop...", hasOpen && hasTracks && hasLoopRange && !exportService.isExportRunning());
    exportSub.addItem(kExportMidi, "MIDI File...", hasOpen && projectHasAnyMidiNotes());
    fileMenu.addSubMenu("Export", exportSub, hasOpen);

    fileMenu.addSeparator();

    fileMenu.addItem(kProjectSettings, "Project Settings...", hasOpen);
    fileMenu.addItem(kProjectMediaCleanup, "Project Media and Cleanup...", hasOpen && projectManager.getCurrentProjectDirectory().isDirectory());
    fileMenu.addItem(kAudioAsioSettings, "Audio / ASIO Settings...\tCtrl+Alt+,", true);
    fileMenu.addItem(kPreferences, "Preferences...\tCtrl+,", true);

    fileMenu.addSeparator();

    fileMenu.addItem(kExit, "Exit\tAlt+F4", true);

    juce::PopupMenu::Options menuOpts = targetButton
        ? juce::PopupMenu::Options().withTargetComponent(targetButton)
        : juce::PopupMenu::Options().withTargetScreenArea({ 110, 50, 1, 1 });

    fileMenu.showMenuAsync(menuOpts, [this, templates, recent](int id) {
        if (id <= 0) return;

        if (id >= kTemplateBase && id < kTemplateBase + static_cast<int>(templates.size()))
        {
            actionNewFromTemplate(templates[static_cast<size_t>(id - kTemplateBase)]);
            return;
        }
        if (id >= kRecentBase && id < kRecentBase + static_cast<int>(recent.size()))
        {
            actionOpenSpecificProject(recent[static_cast<size_t>(id - kRecentBase)]);
            return;
        }

        switch (id)
        {
            case kNewProject:              actionNewProject(); break;
            case kOpenProject:             actionOpenProject(); break;
            case kClearRecent:
                recentFilesManager.clear();
                if (onStatus) onStatus("Popis nedavnih projekata je ociscen.");
                break;
            case kCloseProject:            actionCloseProject(); break;
            case kSave:                    actionSave(); break;
            case kSaveAs:                  actionSaveAs(); break;
            case kSaveNewVersion:          actionSaveNewVersion(); break;
            case kSaveCopyWithMedia:       actionSaveCopyWithMedia(); break;
            case kSaveAsTemplate:          actionSaveAsTemplate(); break;
            case kRevertToLastSaved:       actionRevertToLastSaved(); break;
            case kRestoreFromBackup:       actionRestoreFromBackup(); break;
            case kImportAudio:             actionImportAudioFiles(); break;
            case kImportMidi:              actionImportMidiFile(); break;
            case kImportTracksFromProject: actionImportTracksFromAnotherProject(); break;
            case kImportAudioFromVideo:    actionImportAudioFromVideo(); break;
            case kExportMixdown:           actionExportAudio(ExportScope::FullSong); break;
            case kExportStems:             actionExportAudio(ExportScope::StemsIndividualTracks); break;
            case kExportRangeOrLoop:       actionExportAudio(ExportScope::LoopOrRange); break;
            case kExportMidi:              actionExportMidiFile(); break;
            case kProjectSettings:         actionProjectSettings(); break;
            case kProjectMediaCleanup:     actionProjectMediaAndCleanup(); break;
            case kAudioAsioSettings:       actionAudioAsioSettings(); break;
            case kPreferences:             actionPreferences(); break;
            case kExit:                    actionExit(); break;
            default: break;
        }
    });
}

// =============================================================================
// Keyboard Shortcuts (Alt+F, Ctrl+N/O/W/S/I/E/,, Ctrl+Alt+,, Alt+F4)
// =============================================================================
bool FileMenuController::handleKeyPress(const juce::KeyPress& key, juce::Component* fileButtonAnchor)
{
    const auto mods = key.getModifiers();
    const auto keyCode = key.getKeyCode();
    const auto lowerChar = juce::CharacterFunctions::toLowerCase(key.getTextCharacter());

    // Alt+F -> Open File Menu with keyboard navigation!
    if (mods.isAltDown() && !mods.isCommandDown() && !mods.isCtrlDown() && (keyCode == 'F' || keyCode == 'f' || lowerChar == 'f'))
    {
        showFileMenu(fileButtonAnchor);
        return true;
    }

    // Alt+F4 -> Exit with unsaved changes prompt!
    if (mods.isAltDown() && keyCode == juce::KeyPress::F4Key)
    {
        actionExit();
        return true;
    }

    if (mods.isCommandDown() || mods.isCtrlDown())
    {
        if (keyCode == ',' || lowerChar == ',')
        {
            if (mods.isAltDown())
                actionAudioAsioSettings();
            else
                actionPreferences();
            return true;
        }
        if (keyCode == 'N' || keyCode == 'n' || lowerChar == 'n')
        {
            actionNewProject();
            return true;
        }
        if (keyCode == 'O' || keyCode == 'o' || lowerChar == 'o')
        {
            actionOpenProject();
            return true;
        }
        if (keyCode == 'W' || keyCode == 'w' || lowerChar == 'w')
        {
            if (projectManager.hasOpenProject()) actionCloseProject();
            return true;
        }
        if (keyCode == 'S' || keyCode == 's' || lowerChar == 's')
        {
            if (!projectManager.hasOpenProject()) return true;
            if (mods.isAltDown()) actionSaveNewVersion();
            else if (mods.isShiftDown()) actionSaveAs();
            else actionSave();
            return true;
        }
        if (keyCode == 'I' || keyCode == 'i' || lowerChar == 'i')
        {
            if (!projectManager.hasOpenProject()) return true;
            if (mods.isShiftDown()) actionImportMidiFile();
            else actionImportAudioFiles();
            return true;
        }
        if (mods.isShiftDown() && (keyCode == 'E' || keyCode == 'e' || lowerChar == 'e'))
        {
            if (projectManager.hasOpenProject()) actionExportAudio(ExportScope::FullSong);
            return true;
        }
    }

    return false;
}

// =============================================================================
// Actions: New / Template / Open / Close / Save / Version / Copy / Revert / Backup
// =============================================================================
void FileMenuController::actionNewProject()
{
    guardUnsavedChanges("New Project", [this] {
        FileDialogs::showNewProjectDialog(preferencesManager, [this](const NewProjectOptions& opts) {
            juce::String err;
            if (projectManager.createNewProject(opts, err))
            {
                autoSaveService.markSessionActive(projectManager.getCurrentProjectFile());
                if (onStatus) onStatus("Stvoren novi projekt: " + projectManager.getCurrentProjectFile().getFullPathName());
                if (onUiRefresh) onUiRefresh();
            }
            else
            {
                FileDialogs::showError("Greska pri stvaranju projekta", err);
            }
        });
    });
}

void FileMenuController::actionNewFromTemplate(const TemplateEntry& tmpl)
{
    guardUnsavedChanges("New from Template", [this, tmpl] {
        FileDialogs::showTextInputDialog(
            "New Project from Template",
            "Naziv novog projekta (predlozak: " + tmpl.name + "):",
            tmpl.name, "Create",
            [this, tmpl](const juce::String& name) {
                juce::String err;
                if (projectManager.createFromTemplate(tmpl, preferencesManager.getDefaultProjectsRoot(), name, err))
                {
                    autoSaveService.markSessionActive(projectManager.getCurrentProjectFile());
                    if (onStatus) onStatus("Stvoren projekt iz predloska '" + tmpl.name + "': " + projectManager.getCurrentProjectFile().getFileName());
                    if (onUiRefresh) onUiRefresh();
                }
                else
                {
                    FileDialogs::showError("Greska pri stvaranju iz predloska", err);
                }
            });
    });
}

void FileMenuController::actionOpenProject()
{
    guardUnsavedChanges("Open Project", [this] {
        activeChooser = std::make_unique<juce::FileChooser>(
            "Open Sluga Project",
            preferencesManager.getDefaultProjectsRoot(),
            "*.sluga",
            true); // native OS file dialog!
        activeChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [this](const juce::FileChooser& fc) {
                const auto f = fc.getResult();
                if (f != juce::File())
                    actionOpenSpecificProject(f);
            });
    });
}

void FileMenuController::actionOpenSpecificProject(const juce::File& file)
{
    guardUnsavedChanges("Open Project", [this, file] {
        if (!file.existsAsFile())
        {
            recentFilesManager.removeRecentFile(file);
            FileDialogs::showError("Datoteka nije pronadjena", "Projekt vise ne postoji na putanji:\n" + file.getFullPathName());
            return;
        }
        if (onStatus) onStatus("Ucitavanje projekta: " + file.getFileName() + "...");

        projectManager.openProjectAsync(file, [this](OpenProjectResult res) {
            if (!res.ok)
            {
                FileDialogs::showError("Otvaranje projekta nije uspjelo", res.errorMessage);
                return;
            }
            autoSaveService.markSessionActive(res.projectFile);
            if (onStatus) onStatus("Otvoren projekt: " + res.projectFile.getFileName());
            if (onUiRefresh) onUiRefresh();

            if (!res.missingAudio.empty() || !res.missingPlugins.empty())
                FileDialogs::showMissingAssetsDialog(res, projectManager, onUiRefresh);
        });
    });
}

void FileMenuController::actionCloseProject()
{
    guardUnsavedChanges("Close Project", [this] {
        projectManager.closeProject();
        autoSaveService.clearCrashRecoveryMarker();
        if (onStatus) onStatus("Projekt zatvoren.");
        if (onUiRefresh) onUiRefresh();
    });
}

void FileMenuController::actionSave(std::function<void(bool)> onDone)
{
    if (!projectManager.hasOpenProject())
    {
        if (onDone) onDone(false);
        return;
    }
    if (!projectManager.hasSavedFile())
    {
        actionSaveAs(std::move(onDone));
        return;
    }

    if (onStatus) onStatus("Spremanje projekta...");
    projectManager.saveCurrentProjectAsync([this, cb = std::move(onDone)](bool ok, const juce::String& err) {
        if (ok)
        {
            autoSaveService.markSessionActive(projectManager.getCurrentProjectFile());
            if (onStatus) onStatus("Spremljeno: " + projectManager.getCurrentProjectFile().getFileName());
            if (onUiRefresh) onUiRefresh();
        }
        else
        {
            FileDialogs::showError("Spremanje nije uspjelo", err);
        }
        if (cb) cb(ok);
    });
}

void FileMenuController::actionSaveAs(std::function<void(bool)> onDone)
{
    if (!projectManager.hasOpenProject())
    {
        if (onDone) onDone(false);
        return;
    }

    const auto cleanTitle = FileUtils::sanitizeFileName(audioEngine.getProjectCopy().title);
    const auto startFile = projectManager.hasSavedFile()
        ? projectManager.getCurrentProjectFile()
        : preferencesManager.getDefaultProjectsRoot().getChildFile(cleanTitle).getChildFile(cleanTitle + ".sluga");

    activeChooser = std::make_unique<juce::FileChooser>("Save Sluga Project As", startFile, "*.sluga", true);
    activeChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                   | juce::FileBrowserComponent::warnAboutOverwriting,
        [this, cb = std::move(onDone)](const juce::FileChooser& fc) {
            const auto f = fc.getResult();
            if (f == juce::File())
            {
                if (cb) cb(false);
                return;
            }
            if (onStatus) onStatus("Spremanje projekta...");
            projectManager.saveProjectAsAsync(f, [this, cb](bool ok, const juce::String& err) {
                if (ok)
                {
                    autoSaveService.markSessionActive(projectManager.getCurrentProjectFile());
                    if (onStatus) onStatus("Projekt spremljen kao: " + projectManager.getCurrentProjectFile().getFileName());
                    if (onUiRefresh) onUiRefresh();
                }
                else
                {
                    FileDialogs::showError("Save As nije uspio", err);
                }
                if (cb) cb(ok);
            });
        });
}

void FileMenuController::actionSaveNewVersion()
{
    if (!projectManager.hasOpenProject() || !projectManager.hasSavedFile())
    {
        actionSaveAs();
        return;
    }

    if (onStatus) onStatus("Spremanje nove verzije...");
    projectManager.saveNewVersionAsync([this](bool ok, const juce::File& newFile, const juce::String& err) {
        if (ok)
        {
            autoSaveService.markSessionActive(newFile);
            if (onStatus) onStatus("Spremljena nova verzija: " + newFile.getFileName());
            if (onUiRefresh) onUiRefresh();
        }
        else
        {
            FileDialogs::showError("Save New Version nije uspio", err);
        }
    });
}

void FileMenuController::actionSaveCopyWithMedia()
{
    if (!projectManager.hasOpenProject()) return;

    activeChooser = std::make_unique<juce::FileChooser>(
        "Odaberi odredisnu mapu za kopiju projekta s medijima",
        preferencesManager.getDefaultProjectsRoot(), "", true);

    activeChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [this](const juce::FileChooser& fc) {
            const auto dir = fc.getResult();
            if (!dir.isDirectory()) return;

            const auto defaultName = audioEngine.getProjectCopy().title + " Copy";
            FileDialogs::showTextInputDialog("Save Copy with Media", "Naziv kopiranog projekta:", defaultName, "Save Copy",
                [this, dir](const juce::String& name) {
                    const auto targetFolder = dir.getChildFile(FileUtils::sanitizeFileName(name));
                    if (onStatus) onStatus("Kopiranje projekta i audio medija...");
                    projectManager.saveCopyWithMediaAsync(targetFolder, name,
                        [this](bool ok, const juce::File& outFile, const juce::String& err) {
                            if (ok)
                            {
                                if (onStatus) onStatus("Kopija s medijima spremljena: " + outFile.getFullPathName());
                                FileDialogs::showInfo("Save Copy with Media", "Projekt i sve koristene audio datoteke spremljene su u:\n" + outFile.getParentDirectory().getFullPathName());
                            }
                            else
                            {
                                FileDialogs::showError("Save Copy with Media nije uspio", err);
                            }
                        });
                });
        });
}

void FileMenuController::actionSaveAsTemplate()
{
    if (!projectManager.hasOpenProject()) return;

    FileDialogs::showTextInputDialog(
        "Save as Template", "Naziv predloska (Template):",
        audioEngine.getProjectCopy().title, "Save Template",
        [this](const juce::String& name) {
            juce::String err;
            if (projectManager.saveAsTemplate(name, err))
            {
                if (onStatus) onStatus("Predlozak spremljen: " + name);
            }
            else
            {
                FileDialogs::showError("Save as Template nije uspio", err);
            }
        });
}

void FileMenuController::actionRevertToLastSaved()
{
    if (!projectManager.hasOpenProject() || !projectManager.hasSavedFile()) return;

    // Strict spec rule: Revert offers ONLY Revert / Cancel!
    FileDialogs::showRevertConfirmPrompt(audioEngine.getProjectCopy().title, [this](bool confirmed) {
        if (!confirmed) return;
        OpenProjectResult res;
        if (projectManager.revertToLastSaved(res))
        {
            if (onStatus) onStatus("Projekt vracen na zadnju spremljenu verziju.");
            if (onUiRefresh) onUiRefresh();
        }
        else
        {
            FileDialogs::showError("Revert nije uspio", res.errorMessage);
        }
    });
}

void FileMenuController::actionRestoreFromBackup()
{
    const auto backups = projectManager.listBackups();
    if (backups.empty())
    {
        FileDialogs::showInfo("Restore from Backup", "Trenutno nema dostupnih sigurnosnih kopija u mapi Backups.");
        return;
    }

    FileDialogs::showRestoreBackupDialog(backups, [this](const juce::File& backupFile) {
        OpenProjectResult res;
        if (projectManager.restoreFromBackup(backupFile, res))
        {
            if (onStatus) onStatus("Vraceno iz backupa: " + backupFile.getFileName() + " (spremi s Ctrl+S za zamjenu glavne datoteke)");
            if (onUiRefresh) onUiRefresh();
            if (!res.missingAudio.empty() || !res.missingPlugins.empty())
                FileDialogs::showMissingAssetsDialog(res, projectManager, onUiRefresh);
        }
        else
        {
            FileDialogs::showError("Restore from Backup nije uspio", res.errorMessage);
        }
    });
}

// =============================================================================
// Actions: Import (Audio, MIDI, Tracks from Another Project, Audio from Video)
// =============================================================================
void FileMenuController::actionImportAudioFiles(const std::vector<juce::File>& preselectedFiles)
{
    if (!projectManager.hasOpenProject()) return;

    auto promptAndImport = [this](const std::vector<juce::File>& files) {
        if (files.empty()) return;
        const double sr = audioEngine.getProjectCopy().sampleRate;
        FileDialogs::showImportAudioOptionsDialog(static_cast<int>(files.size()), sr,
            [this, files](const ImportAudioOptions& chosen) {
                ImportAudioOptions opts = chosen;
                opts.targetTrackIndex = audioEngine.getSelectedTrackIndex();
                opts.insertAtBeat = audioEngine.getPlayheadBeat();
                if (onStatus) onStatus("Uvoz audio datoteka u tijeku...");
                importService.importAudioFilesAsync(files, opts, [this](ImportResult res) {
                    if (res.ok)
                    {
                        if (onStatus) onStatus(res.summary);
                        if (onUiRefresh) onUiRefresh();
                    }
                    else
                    {
                        FileDialogs::showError("Import Audio nije uspio", res.errorMessage);
                    }
                });
            });
    };

    if (!preselectedFiles.empty())
    {
        promptAndImport(preselectedFiles);
        return;
    }

    activeChooser = std::make_unique<juce::FileChooser>(
        "Import Audio Files (WAV, AIFF, FLAC, MP3, OGG)",
        juce::File::getSpecialLocation(juce::File::userMusicDirectory),
        "*.wav;*.aiff;*.aif;*.flac;*.mp3;*.ogg", true);

    activeChooser->launchAsync(juce::FileBrowserComponent::openMode
                                   | juce::FileBrowserComponent::canSelectFiles
                                   | juce::FileBrowserComponent::canSelectMultipleItems,
        [promptAndImport](const juce::FileChooser& fc) {
            std::vector<juce::File> files;
            for (const auto& f : fc.getResults())
                if (f.existsAsFile()) files.push_back(f);
            promptAndImport(files);
        });
}

void FileMenuController::actionImportMidiFile(const juce::File& preselectedFile)
{
    if (!projectManager.hasOpenProject()) return;

    auto promptAndImport = [this](const juce::File& f) {
        if (!f.existsAsFile()) return;
        FileDialogs::showImportMidiOptionsDialog(f.getFileName(), [this, f](const ImportMidiOptions& chosen) {
            ImportMidiOptions opts = chosen;
            opts.targetTrackIndex = audioEngine.getSelectedTrackIndex();
            opts.insertAtBeat = audioEngine.getPlayheadBeat();
            if (onStatus) onStatus("Uvoz MIDI datoteke...");
            importService.importMidiFileAsync(f, opts, [this](ImportResult res) {
                if (res.ok)
                {
                    if (onStatus) onStatus(res.summary);
                    if (onUiRefresh) onUiRefresh();
                }
                else
                {
                    FileDialogs::showError("Import MIDI nije uspio", res.errorMessage);
                }
            });
        });
    };

    if (preselectedFile.existsAsFile())
    {
        promptAndImport(preselectedFile);
        return;
    }

    activeChooser = std::make_unique<juce::FileChooser>(
        "Import MIDI File",
        juce::File::getSpecialLocation(juce::File::userMusicDirectory),
        "*.mid;*.midi", true);

    activeChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [promptAndImport](const juce::FileChooser& fc) {
            if (fc.getResult().existsAsFile())
                promptAndImport(fc.getResult());
        });
}

void FileMenuController::actionImportTracksFromAnotherProject()
{
    if (!projectManager.hasOpenProject()) return;

    activeChooser = std::make_unique<juce::FileChooser>(
        "Odaberi Sluga projekt iz kojeg zelis uvesti trake",
        preferencesManager.getDefaultProjectsRoot(),
        "*.sluga", true);

    activeChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            const auto f = fc.getResult();
            if (!f.existsAsFile()) return;

            std::vector<ExternalTrackSummary> tracks;
            juce::String err;
            if (!importService.inspectExternalProjectTracks(f, tracks, err))
            {
                FileDialogs::showError("Nije moguce procitati projekt", err);
                return;
            }
            if (tracks.empty())
            {
                FileDialogs::showInfo("Import Tracks", "Odabrani projekt ne sadrzi nijednu traku.");
                return;
            }

            FileDialogs::showImportTracksDialog(f, tracks, [this, f](const std::vector<int>& selected, bool copyMedia) {
                if (selected.empty()) return;
                if (onStatus) onStatus("Uvoz traka iz drugog projekta...");
                importService.importTracksFromProjectAsync(f, selected, copyMedia, [this](ImportResult res) {
                    if (res.ok)
                    {
                        if (onStatus) onStatus(res.summary);
                        if (onUiRefresh) onUiRefresh();
                    }
                    else
                    {
                        FileDialogs::showError("Import Tracks nije uspio", res.errorMessage);
                    }
                });
            });
        });
}

void FileMenuController::actionImportAudioFromVideo()
{
    if (!projectManager.hasOpenProject()) return;

    activeChooser = std::make_unique<juce::FileChooser>(
        "Import Audio from Video (MP4, MKV, MOV, AVI, WEBM)",
        juce::File::getSpecialLocation(juce::File::userMoviesDirectory),
        "*.mp4;*.mkv;*.mov;*.avi;*.webm;*.m4v", true);

    activeChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            const auto f = fc.getResult();
            if (!f.existsAsFile()) return;
            ImportAudioOptions opts;
            opts.targetTrackIndex = audioEngine.getSelectedTrackIndex();
            opts.insertAtBeat = audioEngine.getPlayheadBeat();
            opts.separateTrackPerFile = true;
            if (onStatus) onStatus("Izvlacenje audija iz videa: " + f.getFileName() + "...");
            importService.importAudioFromVideoAsync(f, opts, [this](ImportResult res) {
                if (res.ok)
                {
                    if (onStatus) onStatus(res.summary);
                    if (onUiRefresh) onUiRefresh();
                }
                else
                {
                    FileDialogs::showError("Import Audio from Video nije uspio", res.errorMessage);
                }
            });
        });
}

// =============================================================================
// Actions: Export (Audio Mixdown, Stems, Range/Loop, MIDI)
// =============================================================================
void FileMenuController::actionExportAudio(ExportScope initialScope)
{
    if (!projectManager.hasOpenProject()) return;

    FileDialogs::showExportAudioDialog(
        audioEngine.getProjectCopy(),
        initialScope,
        getDefaultExportsDirectory(),
        exportService,
        [this](const ExportResult& res) {
            if (res.ok)
            {
                if (onStatus) onStatus(res.summary);
                FileDialogs::showInfo("Export zavrsen", res.summary);
            }
            else if (res.cancelled && onStatus)
            {
                onStatus(res.summary);
            }
        });
}

void FileMenuController::actionExportMidiFile()
{
    if (!projectManager.hasOpenProject()) return;

    const auto cleanTitle = FileUtils::sanitizeFileName(audioEngine.getProjectCopy().title);
    const auto startFile = getDefaultExportsDirectory().getChildFile(cleanTitle + ".mid");

    activeChooser = std::make_unique<juce::FileChooser>("Export MIDI File", startFile, "*.mid", true);
    activeChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                   | juce::FileBrowserComponent::warnAboutOverwriting,
        [this](const juce::FileChooser& fc) {
            const auto f = fc.getResult();
            if (f == juce::File()) return;
            juce::String err;
            if (ExportService::exportMidiFile(audioEngine.getProjectCopy(), f, err))
            {
                if (onStatus) onStatus("MIDI eksportiran: " + f.getFullPathName());
            }
            else
            {
                FileDialogs::showError("Export MIDI nije uspio", err);
            }
        });
}

// =============================================================================
// Actions: Project Settings, Media Cleanup, Preferences, Exit & Drag-and-Drop
// =============================================================================
void FileMenuController::actionProjectSettings()
{
    if (!projectManager.hasOpenProject()) return;

    FileDialogs::showProjectSettingsDialog(audioEngine.getProjectCopy(), [this](const Project& updated) {
        audioEngine.mutateProject([updated](Project& p) {
            p.title = updated.title;
            p.author = updated.author;
            p.notes = updated.notes;
            p.sampleRate = updated.sampleRate;
            p.bitDepth = updated.bitDepth;
            p.bpm = updated.bpm;
            p.timeSigNumerator = updated.timeSigNumerator;
            p.timeSigDenominator = updated.timeSigDenominator;
            if (!p.tempoMap.empty()) p.tempoMap.front().bpm = updated.bpm;
        });
        audioEngine.applyProjectSampleRate(updated.sampleRate);
        if (onStatus) onStatus("Postavke projekta azurirane (" + juce::String(updated.sampleRate / 1000.0, 1) + " kHz / " + juce::String(updated.bitDepth) + "-bit).");
        if (onUiRefresh) onUiRefresh();
    });
}

void FileMenuController::actionProjectMediaAndCleanup()
{
    if (!projectManager.hasOpenProject()) return;
    FileDialogs::showProjectMediaCleanupDialog(projectManager, onStatus);
}

void FileMenuController::actionAudioAsioSettings()
{
    FileDialogs::showAudioAsioSettingsDialog(
        audioEngine,
        preferencesManager,
        [this](const juce::String& statusMsg) {
            if (onStatus && statusMsg.isNotEmpty())
                onStatus(statusMsg);
            if (onUiRefresh)
                onUiRefresh();
        });
}

void FileMenuController::actionPreferences()
{
    FileDialogs::showPreferencesDialog(
        preferencesManager,
        [this] {
            autoSaveService.refreshScheduleFromPreferences();
            audioEngine.setStretchCacheMaxSizeMb(preferencesManager.get().stretchCacheMaxSizeMb);
            if (onStatus) onStatus("Postavke (Preferences) su spremljene.");
        },
        &audioEngine.getStretchCache());
}

void FileMenuController::actionExit()
{
    guardUnsavedChanges("Exit", [this] {
        markCleanShutdown();
        if (onQuitRequested) onQuitRequested();
    });
}

void FileMenuController::handleDroppedFiles(const juce::StringArray& files)
{
    std::vector<juce::File> audioFiles;
    for (const auto& path : files)
    {
        const juce::File f(path);
        const auto ext = f.getFileExtension().toLowerCase();
        if (ext == ".sluga")
        {
            actionOpenSpecificProject(f);
            return;
        }
        if (ext == ".mid" || ext == ".midi")
        {
            actionImportMidiFile(f);
            return;
        }
        if (ext == ".wav" || ext == ".aiff" || ext == ".aif" || ext == ".flac" || ext == ".mp3" || ext == ".ogg")
        {
            audioFiles.push_back(f);
        }
    }
    if (!audioFiles.empty())
        actionImportAudioFiles(audioFiles);
}

} // namespace sluga
