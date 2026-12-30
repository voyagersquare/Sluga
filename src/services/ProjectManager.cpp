#include "services/ProjectManager.h"
#include "model/ProjectSerializer.h"
#include "services/FileUtils.h"

#include <algorithm>
#include <regex>
#include <set>

namespace sluga
{

ProjectManager::ProjectManager(AudioEngine& engine,
                               PreferencesManager& prefs,
                               RecentFilesManager& recent)
    : audioEngine(engine), preferences(prefs), recentFiles(recent)
{
}

juce::File ProjectManager::getCurrentProjectDirectory() const
{
    if (currentProjectFile != juce::File())
        return currentProjectFile.getParentDirectory();
    const auto proj = audioEngine.getProjectCopy();
    if (proj.projectDirectory.isNotEmpty())
        return juce::File(proj.projectDirectory);
    return {};
}

bool ProjectManager::createProjectFolderStructure(const juce::File& projectDir, juce::String& errorOut)
{
    if (projectDir == juce::File())
    {
        errorOut = "Odredisna mapa projekta nije zadana.";
        return false;
    }

    const char* subfolders[4] = { "Audio", "MIDI", "Backups", "Exports" };
    if (projectDir.createDirectory().failed())
    {
        errorOut = "Nije moguce stvoriti mapu projekta: " + projectDir.getFullPathName();
        return false;
    }
    for (const char* sub : subfolders)
    {
        if (projectDir.getChildFile(sub).createDirectory().failed())
        {
            errorOut = "Nije moguce stvoriti podmapu '" + juce::String(sub) + "' u " + projectDir.getFullPathName();
            return false;
        }
    }
    return true;
}

bool ProjectManager::createNewProject(const NewProjectOptions& opts, juce::String& errorOut)
{
    const auto cleanName = FileUtils::sanitizeFileName(opts.name.isEmpty() ? "Nova Pjesma" : opts.name);
    const juce::File parent = (opts.parentDirectory != juce::File())
        ? opts.parentDirectory
        : preferences.getDefaultProjectsRoot();

    const juce::File projectDir = parent.getChildFile(cleanName);
    if (!createProjectFolderStructure(projectDir, errorOut))
        return false;

    const juce::File slugaFile = projectDir.getChildFile(cleanName + ".sluga");

    Project p = Project::createEmptyProject();
    p.formatVersion = kProjectFormatVersion;
    p.title = opts.name.trim().isEmpty() ? cleanName : opts.name.trim();
    p.projectDirectory = projectDir.getFullPathName();
    p.sampleRate = std::clamp(opts.sampleRate, 44100.0, 192000.0);
    p.bitDepth = (opts.bitDepth == 16 || opts.bitDepth == 32) ? opts.bitDepth : 24;
    p.bpm = std::clamp(opts.bpm, 20.0, 300.0);
    p.timeSigNumerator = std::clamp(opts.timeSigNumerator, 1, 16);
    p.timeSigDenominator = opts.timeSigDenominator;
    p.keyRoot = ((opts.keyRoot % 12) + 12) % 12;
    p.keyScale = opts.keyScale;
    p.tempoMap = { { 0.0, p.bpm } };

    if (!ProjectSerializer::saveToFile(p, slugaFile, &errorOut))
        return false;

    audioEngine.stop();
    audioEngine.clearUndoHistory();
    audioEngine.setProject(p, false, true);
    audioEngine.applyProjectSampleRate(p.sampleRate);
    audioEngine.returnToZero();

    currentProjectFile = slugaFile;
    projectOpen = true;
    recentFiles.addRecentFile(slugaFile);
    return true;
}

std::vector<TemplateEntry> ProjectManager::listTemplates() const
{
    std::vector<TemplateEntry> out;
    for (const auto& name : Project::getBuiltInTemplateNames())
        out.push_back({ name, true, {} });

    const auto tmplDir = preferences.getTemplatesDirectory();
    for (const auto& f : tmplDir.findChildFiles(juce::File::findFiles, false, "*.sluga"))
        out.push_back({ f.getFileNameWithoutExtension(), false, f });

    return out;
}

bool ProjectManager::createFromTemplate(const TemplateEntry& tmpl,
                                        const juce::File& targetParentDir,
                                        const juce::String& newProjectName,
                                        juce::String& errorOut)
{
    Project p;
    if (tmpl.isBuiltIn)
    {
        p = Project::createBuiltInTemplate(tmpl.name);
    }
    else
    {
        if (!ProjectSerializer::loadFromFile(tmpl.templateFile, p, &errorOut))
            return false;
    }

    const auto cleanName = FileUtils::sanitizeFileName(newProjectName.isEmpty() ? tmpl.name : newProjectName);
    const juce::File parent = (targetParentDir != juce::File()) ? targetParentDir : preferences.getDefaultProjectsRoot();
    const juce::File projectDir = FileUtils::makeUniqueChildFile(parent, cleanName, "");

    if (!createProjectFolderStructure(projectDir, errorOut))
        return false;

    p.title = newProjectName.trim().isEmpty() ? cleanName : newProjectName.trim();
    p.projectDirectory = projectDir.getFullPathName();
    const juce::File slugaFile = projectDir.getChildFile(cleanName + ".sluga");

    if (!ProjectSerializer::saveToFile(p, slugaFile, &errorOut))
        return false;

    audioEngine.stop();
    audioEngine.clearUndoHistory();
    audioEngine.setProject(p, false, true);
    audioEngine.applyProjectSampleRate(p.sampleRate);
    audioEngine.returnToZero();

    currentProjectFile = slugaFile;
    projectOpen = true;
    recentFiles.addRecentFile(slugaFile);
    return true;
}

bool ProjectManager::saveAsTemplate(const juce::String& templateName, juce::String& errorOut)
{
    if (!projectOpen)
    {
        errorOut = "Nema otvorenog projekta za spremanje kao predlozak.";
        return false;
    }

    const auto clean = FileUtils::sanitizeFileName(templateName);
    const auto destFile = preferences.getTemplatesDirectory().getChildFile(clean + ".sluga");

    Project snap = audioEngine.getProjectCopy();
    audioEngine.captureAllPluginStates(snap);
    snap.title = templateName.trim().isEmpty() ? clean : templateName.trim();

    return ProjectSerializer::saveToFile(snap, destFile, &errorOut);
}

OpenProjectResult ProjectManager::loadProjectFromDisk(const juce::File& file) const
{
    OpenProjectResult result;
    result.projectFile = file;

    juce::String err;
    if (!ProjectSerializer::loadFromFile(file, result.project, &err))
    {
        result.ok = false;
        result.errorMessage = err;
        return result;
    }

    const juce::File projectDir = file.getParentDirectory();
    result.project.projectDirectory = projectDir.getFullPathName();

    // Validate missing audio media & missing VST3 plugins (without failing load!)
    const auto& host = audioEngine.getPluginHost();
    for (size_t ti = 0; ti < result.project.tracks.size(); ++ti)
    {
        auto& tr = result.project.tracks[ti];

        auto checkClipAudio = [&](Clip& c) {
            if (c.type != ClipType::Audio || c.audio.sourceFilePath.isEmpty())
                return;
            const auto resolved = FileUtils::resolveMediaPath(c.audio.sourceFilePath, projectDir);
            if (!resolved.existsAsFile())
            {
                result.missingAudio.push_back({
                    static_cast<int>(ti), tr.name, c.name, c.audio.sourceFilePath
                });
            }
            else
            {
                const auto stored = c.audio.sourceFilePath;
                if (audioEngine.loadAudioFile(resolved, c.audio))
                    c.audio.sourceFilePath = stored;
            }
        };

        for (auto& c : tr.arrangementClips)
            checkClipAudio(c);
        for (auto& opt : tr.sessionClips)
            if (opt.has_value())
                checkClipAudio(*opt);

        for (const auto& dev : tr.devices)
        {
            if (dev.type == DeviceType::Vst3Plugin && dev.pluginIdentifier.isNotEmpty())
            {
                if (!host.hasPluginIdentifier(dev.pluginIdentifier))
                {
                    result.missingPlugins.push_back({
                        static_cast<int>(ti), tr.name, dev.name, dev.pluginIdentifier
                    });
                }
            }
        }
    }

    result.ok = true;
    return result;
}

void ProjectManager::applyLoadedProject(const OpenProjectResult& loaded, bool addToRecent)
{
    if (!loaded.ok)
        return;

    audioEngine.stop();
    audioEngine.clearUndoHistory();
    audioEngine.setProject(loaded.project, false, true);
    audioEngine.restoreAllPluginStates(loaded.project);
    audioEngine.applyProjectSampleRate(loaded.project.sampleRate);
    audioEngine.returnToZero();

    currentProjectFile = loaded.projectFile;
    projectOpen = true;

    if (addToRecent && currentProjectFile != juce::File())
        recentFiles.addRecentFile(currentProjectFile);
}

bool ProjectManager::relinkMissingAudio(const juce::String& missingStoredPath,
                                        const juce::File& newAudioFile,
                                        juce::String& errorOut)
{
    AudioBufferData decoded;
    if (!audioEngine.loadAudioFile(newAudioFile, decoded, &errorOut))
        return false;

    const auto projectDir = getCurrentProjectDirectory();
    const auto relOrAbs = FileUtils::makeRelativeIfInside(newAudioFile, projectDir);
    decoded.sourceFilePath = relOrAbs;

    audioEngine.mutateProject([&](Project& p) {
        for (auto& tr : p.tracks)
        {
            for (auto& c : tr.arrangementClips)
                if (c.type == ClipType::Audio && c.audio.sourceFilePath == missingStoredPath)
                    c.audio = decoded;
            for (auto& opt : tr.sessionClips)
                if (opt && opt->type == ClipType::Audio && opt->audio.sourceFilePath == missingStoredPath)
                    opt->audio = decoded;
        }
    });
    return true;
}

bool ProjectManager::writeProjectSnapshotAtomically(Project snapshot,
                                                    const juce::File& targetFile,
                                                    juce::String& errorOut)
{
    audioEngine.captureAllPluginStates(snapshot);
    snapshot.formatVersion = kProjectFormatVersion;
    snapshot.projectDirectory = targetFile.getParentDirectory().getFullPathName();
    return ProjectSerializer::saveToFile(snapshot, targetFile, &errorOut);
}

bool ProjectManager::saveCurrentProject(juce::String& errorOut)
{
    if (!projectOpen)
    {
        errorOut = "Nema otvorenog projekta.";
        return false;
    }
    if (currentProjectFile == juce::File())
    {
        errorOut = "Projekt jos nema zadanu putanju (koristi Save As...).";
        return false;
    }

    const auto snap = audioEngine.getProjectCopy();
    if (!writeProjectSnapshotAtomically(snap, currentProjectFile, errorOut))
        return false;

    audioEngine.markProjectClean();
    recentFiles.addRecentFile(currentProjectFile);
    return true;
}

bool ProjectManager::saveProjectAs(const juce::File& destinationSlugaFile, juce::String& errorOut)
{
    if (!projectOpen)
    {
        errorOut = "Nema otvorenog projekta.";
        return false;
    }

    const auto target = destinationSlugaFile.hasFileExtension(".sluga")
        ? destinationSlugaFile
        : destinationSlugaFile.withFileExtension(".sluga");

    // Ensure subfolders exist alongside saved project
    createProjectFolderStructure(target.getParentDirectory(), errorOut);

    Project snap = audioEngine.getProjectCopy();
    snap.title = target.getFileNameWithoutExtension();
    snap.projectDirectory = target.getParentDirectory().getFullPathName();

    if (!writeProjectSnapshotAtomically(snap, target, errorOut))
        return false;

    audioEngine.mutateProject([&](Project& p) {
        p.title = snap.title;
        p.projectDirectory = snap.projectDirectory;
    }, false);
    audioEngine.markProjectClean();

    currentProjectFile = target;
    recentFiles.addRecentFile(target);
    return true;
}

juce::File ProjectManager::computeNextVersionFile(const juce::File& currentFile)
{
    const auto parent = currentFile.getParentDirectory();
    const auto stem = currentFile.getFileNameWithoutExtension();

    // Match optional trailing _vNN (e.g. Pjesma_v02 -> base="Pjesma", num=2)
    std::string s = stem.toStdString();
    std::regex re("^(.*)_v([0-9]+)$", std::regex::icase);
    std::smatch m;

    juce::String base = stem;
    int nextVer = 2;
    if (std::regex_match(s, m, re))
    {
        base = juce::String(m[1].str());
        nextVer = std::max(2, std::stoi(m[2].str()) + 1);
    }

    auto formatCandidate = [&](int v) {
        const auto numStr = (v < 10) ? ("0" + juce::String(v)) : juce::String(v);
        return parent.getChildFile(base + "_v" + numStr + ".sluga");
    };

    juce::File candidate = formatCandidate(nextVer);
    while (candidate.existsAsFile())
        candidate = formatCandidate(++nextVer);

    return candidate;
}

bool ProjectManager::saveNewVersion(juce::File& outNewFile, juce::String& errorOut)
{
    if (!projectOpen || currentProjectFile == juce::File())
    {
        errorOut = "Projekt mora biti spremljen barem jednom prije 'Save New Version'.";
        return false;
    }

    outNewFile = computeNextVersionFile(currentProjectFile);
    return saveProjectAs(outNewFile, errorOut);
}

bool ProjectManager::saveCopyWithMedia(const juce::File& destinationDir,
                                       const juce::String& newProjectName,
                                       juce::File& outNewProjectFile,
                                       juce::String& errorOut)
{
    if (!projectOpen)
    {
        errorOut = "Nema otvorenog projekta.";
        return false;
    }

    const auto cleanName = FileUtils::sanitizeFileName(newProjectName.isEmpty() ? audioEngine.getProjectCopy().title : newProjectName);
    if (!createProjectFolderStructure(destinationDir, errorOut))
        return false;

    const juce::File destAudioDir = destinationDir.getChildFile("Audio");
    const juce::File sourceProjectDir = getCurrentProjectDirectory();

    Project copy = audioEngine.getProjectCopy();
    audioEngine.captureAllPluginStates(copy);
    copy.title = newProjectName.trim().isEmpty() ? cleanName : newProjectName.trim();
    copy.projectDirectory = destinationDir.getFullPathName();

    std::map<juce::String, juce::String> copiedMap; // source full path -> relative "Audio/..."
    auto copyClipMedia = [&](Clip& c) -> bool {
        if (c.type != ClipType::Audio || c.audio.sourceFilePath.isEmpty())
            return true;

        const auto srcFile = FileUtils::resolveMediaPath(c.audio.sourceFilePath, sourceProjectDir);
        if (!srcFile.existsAsFile())
            return true; // keep reference so missing check knows

        const auto key = srcFile.getFullPathName();
        if (auto it = copiedMap.find(key); it != copiedMap.end())
        {
            c.audio.sourceFilePath = it->second;
            return true;
        }

        const auto destFile = FileUtils::makeUniqueChildFile(destAudioDir, srcFile.getFileNameWithoutExtension(), srcFile.getFileExtension());
        if (!FileUtils::safeCopyFile(srcFile, destFile, errorOut))
            return false;

        const auto relPath = "Audio/" + destFile.getFileName();
        copiedMap[key] = relPath;
        c.audio.sourceFilePath = relPath;
        return true;
    };

    for (auto& tr : copy.tracks)
    {
        for (auto& c : tr.arrangementClips)
            if (!copyClipMedia(c)) return false;
        for (auto& opt : tr.sessionClips)
            if (opt && !copyClipMedia(*opt)) return false;
    }

    outNewProjectFile = destinationDir.getChildFile(cleanName + ".sluga");
    return ProjectSerializer::saveToFile(copy, outNewProjectFile, &errorOut);
}

bool ProjectManager::revertToLastSaved(OpenProjectResult& outResult)
{
    if (!projectOpen || currentProjectFile == juce::File() || !currentProjectFile.existsAsFile())
    {
        outResult.ok = false;
        outResult.errorMessage = "Nema spremljene verzije za vracanje (Revert).";
        return false;
    }

    outResult = loadProjectFromDisk(currentProjectFile);
    if (outResult.ok)
        applyLoadedProject(outResult, false);
    return outResult.ok;
}

std::vector<BackupEntry> ProjectManager::listBackups() const
{
    std::vector<BackupEntry> entries;
    std::vector<juce::File> dirs;

    const auto projDir = getCurrentProjectDirectory();
    if (projDir != juce::File())
        dirs.push_back(projDir.getChildFile("Backups"));
    dirs.push_back(preferences.getRecoveryDirectory());

    for (const auto& d : dirs)
    {
        if (!d.isDirectory())
            continue;
        for (const auto& f : d.findChildFiles(juce::File::findFiles, false, "*.sluga"))
        {
            BackupEntry be;
            be.file = f;
            be.modifiedTime = f.getLastModificationTime();
            be.sizeBytes = f.getSize();
            be.displayLabel = f.getFileName() + "   (" + be.modifiedTime.formatted("%Y-%m-%d %H:%M:%S")
                            + " | " + juce::File::descriptionOfSizeInBytes(be.sizeBytes) + ")";
            entries.push_back(std::move(be));
        }
    }

    std::sort(entries.begin(), entries.end(), [](const BackupEntry& a, const BackupEntry& b) {
        return a.modifiedTime > b.modifiedTime;
    });
    return entries;
}

bool ProjectManager::restoreFromBackup(const juce::File& backupFile, OpenProjectResult& outResult)
{
    outResult = loadProjectFromDisk(backupFile);
    if (!outResult.ok)
        return false;

    // Preserve current project's original file path if restoring into an open project
    const juce::File preservedFile = currentProjectFile;
    if (preservedFile != juce::File())
        outResult.project.projectDirectory = preservedFile.getParentDirectory().getFullPathName();

    audioEngine.stop();
    audioEngine.clearUndoHistory();
    audioEngine.setProject(outResult.project, false, false); // keep dirty so user can explicitly Save over main file!
    audioEngine.restoreAllPluginStates(outResult.project);
    audioEngine.applyProjectSampleRate(outResult.project.sampleRate);
    audioEngine.returnToZero();
    projectOpen = true;
    return true;
}

void ProjectManager::closeProject()
{
    audioEngine.stop();
    audioEngine.clearUndoHistory();
    Project empty;
    empty.title = "No Project Open";
    empty.tracks.clear();
    audioEngine.setProject(empty, false, true);
    currentProjectFile = juce::File();
    projectOpen = false;
}

void ProjectManager::initializeWithDemoSession()
{
    audioEngine.stop();
    audioEngine.clearUndoHistory();
    audioEngine.setProject(Project::createDefaultDemoProject(), false, true);
    currentProjectFile = juce::File();
    projectOpen = true;
}

juce::StringArray ProjectManager::collectReferencedMediaPaths(const Project& p, const juce::File& projectDir)
{
    juce::StringArray refs;
    for (const auto& tr : p.tracks)
    {
        for (const auto& c : tr.arrangementClips)
        {
            if (c.type == ClipType::Audio && c.audio.sourceFilePath.isNotEmpty())
                refs.addIfNotAlreadyThere(FileUtils::resolveMediaPath(c.audio.sourceFilePath, projectDir).getFullPathName());
        }
        for (const auto& opt : tr.sessionClips)
        {
            if (opt && opt->type == ClipType::Audio && opt->audio.sourceFilePath.isNotEmpty())
                refs.addIfNotAlreadyThere(FileUtils::resolveMediaPath(opt->audio.sourceFilePath, projectDir).getFullPathName());
        }
    }
    return refs;
}

MediaAuditResult ProjectManager::auditProjectMedia() const
{
    MediaAuditResult result;
    const auto projDir = getCurrentProjectDirectory();
    if (projDir == juce::File() || !projDir.isDirectory())
        return result;

    const auto proj = audioEngine.getProjectCopy();
    const auto refs = collectReferencedMediaPaths(proj, projDir);

    std::set<juce::String> usedSet;
    for (const auto& r : refs)
        usedSet.insert(r.toLowerCase());

    const char* mediaDirs[2] = { "Audio", "MIDI" };
    for (const char* sub : mediaDirs)
    {
        const auto folder = projDir.getChildFile(sub);
        if (!folder.isDirectory())
            continue;
        for (const auto& f : folder.findChildFiles(juce::File::findFiles, true))
        {
            MediaFileEntry entry;
            entry.file = f;
            entry.relativePath = FileUtils::makeRelativeIfInside(f, projDir);
            entry.sizeBytes = f.getSize();
            entry.used = usedSet.count(f.getFullPathName().toLowerCase()) > 0;
            if (entry.used)
            {
                result.usedFiles.push_back(std::move(entry));
            }
            else
            {
                result.totalUnusedBytes += entry.sizeBytes;
                result.unusedFiles.push_back(std::move(entry));
            }
        }
    }
    return result;
}

int ProjectManager::moveUnusedMediaToRecycleBin(const std::vector<juce::File>& files, juce::StringArray& errorsOut)
{
    int moved = 0;
    for (const auto& f : files)
    {
        juce::String err;
        if (FileUtils::moveToRecycleBin(f, err))
            ++moved;
        else
            errorsOut.add(err);
    }
    return moved;
}

// =============================================================================
// Non-blocking Async Disk Operations (UI never freezes, audio thread untouched)
// =============================================================================
void ProjectManager::saveCurrentProjectAsync(std::function<void(bool, const juce::String&)> onDone)
{
    if (!projectOpen || currentProjectFile == juce::File())
    {
        if (onDone) onDone(false, "Projekt jos nije spremljen (odaberi Save As...).");
        return;
    }

    Project snap = audioEngine.getProjectCopy();
    audioEngine.captureAllPluginStates(snap);
    const juce::File target = currentProjectFile;

    ioPool.addJob([this, snap = std::move(snap), target, cb = std::move(onDone)]() mutable {
        juce::String err;
        snap.formatVersion = kProjectFormatVersion;
        snap.projectDirectory = target.getParentDirectory().getFullPathName();
        const bool ok = ProjectSerializer::saveToFile(snap, target, &err);

        juce::MessageManager::callAsync([this, ok, target, err, cb = std::move(cb)]() {
            if (ok)
            {
                audioEngine.markProjectClean();
                recentFiles.addRecentFile(target);
            }
            if (cb) cb(ok, err);
        });
    });
}

void ProjectManager::saveProjectAsAsync(const juce::File& destFile, std::function<void(bool, const juce::String&)> onDone)
{
    if (!projectOpen)
    {
        if (onDone) onDone(false, "Nema otvorenog projekta.");
        return;
    }

    const auto target = destFile.hasFileExtension(".sluga") ? destFile : destFile.withFileExtension(".sluga");
    Project snap = audioEngine.getProjectCopy();
    audioEngine.captureAllPluginStates(snap);
    snap.title = target.getFileNameWithoutExtension();
    snap.projectDirectory = target.getParentDirectory().getFullPathName();

    ioPool.addJob([this, snap = std::move(snap), target, cb = std::move(onDone)]() mutable {
        juce::String err;
        createProjectFolderStructure(target.getParentDirectory(), err);
        err.clear();
        const bool ok = ProjectSerializer::saveToFile(snap, target, &err);

        juce::MessageManager::callAsync([this, ok, target, title = snap.title, dir = snap.projectDirectory, err, cb = std::move(cb)]() {
            if (ok)
            {
                audioEngine.mutateProject([&](Project& p) {
                    p.title = title;
                    p.projectDirectory = dir;
                }, false);
                audioEngine.markProjectClean();
                currentProjectFile = target;
                recentFiles.addRecentFile(target);
            }
            if (cb) cb(ok, err);
        });
    });
}

void ProjectManager::saveNewVersionAsync(std::function<void(bool, const juce::File&, const juce::String&)> onDone)
{
    if (!projectOpen || currentProjectFile == juce::File())
    {
        if (onDone) onDone(false, {}, "Projekt mora biti spremljen prije 'Save New Version'.");
        return;
    }

    const auto nextFile = computeNextVersionFile(currentProjectFile);
    saveProjectAsAsync(nextFile, [nextFile, cb = std::move(onDone)](bool ok, const juce::String& err) {
        if (cb) cb(ok, nextFile, err);
    });
}

void ProjectManager::saveCopyWithMediaAsync(const juce::File& destDir,
                                            const juce::String& newName,
                                            std::function<void(bool, const juce::File&, const juce::String&)> onDone)
{
    ioPool.addJob([this, destDir, newName, cb = std::move(onDone)]() mutable {
        juce::File outFile;
        juce::String err;
        const bool ok = saveCopyWithMedia(destDir, newName, outFile, err);
        juce::MessageManager::callAsync([ok, outFile, err, cb = std::move(cb)]() {
            if (cb) cb(ok, outFile, err);
        });
    });
}

void ProjectManager::openProjectAsync(const juce::File& file, std::function<void(OpenProjectResult)> onDone)
{
    ioPool.addJob([this, file, cb = std::move(onDone)]() mutable {
        auto result = loadProjectFromDisk(file);
        juce::MessageManager::callAsync([this, result = std::move(result), cb = std::move(cb)]() mutable {
            if (result.ok)
                applyLoadedProject(result, true);
            if (cb) cb(std::move(result));
        });
    });
}

} // namespace sluga
