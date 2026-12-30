#include "services/RecentFilesManager.h"
#include "services/FileUtils.h"

#include <algorithm>

namespace sluga
{

RecentFilesManager::RecentFilesManager(const juce::File& storageFileOverride)
{
    if (storageFileOverride != juce::File())
        storageFile = storageFileOverride;
    else
        storageFile = FileUtils::getAppDataDirectory().getChildFile("recent_projects.json");
    load();
}

void RecentFilesManager::addRecentFile(const juce::File& file)
{
    if (file == juce::File())
        return;

    const juce::ScopedLock sl(lock);
    recentFiles.erase(
        std::remove_if(recentFiles.begin(), recentFiles.end(),
                       [&](const juce::File& existing) { return existing == file; }),
        recentFiles.end());

    recentFiles.insert(recentFiles.begin(), file);
    if (recentFiles.size() > kMaxRecentFiles)
        recentFiles.resize(kMaxRecentFiles);
    save();
}

void RecentFilesManager::removeRecentFile(const juce::File& file)
{
    const juce::ScopedLock sl(lock);
    recentFiles.erase(
        std::remove_if(recentFiles.begin(), recentFiles.end(),
                       [&](const juce::File& existing) { return existing == file; }),
        recentFiles.end());
    save();
}

void RecentFilesManager::clear()
{
    const juce::ScopedLock sl(lock);
    recentFiles.clear();
    save();
}

std::vector<juce::File> RecentFilesManager::getRecentFiles() const
{
    const juce::ScopedLock sl(lock);
    return recentFiles;
}

void RecentFilesManager::load()
{
    const juce::ScopedLock sl(lock);
    recentFiles.clear();
    if (!storageFile.existsAsFile())
        return;

    juce::var parsed;
    if (juce::JSON::parse(storageFile.loadFileAsString(), parsed).failed())
        return;

    if (auto* arr = parsed.getProperty("recent", {}).getArray())
    {
        for (const auto& item : *arr)
        {
            const auto path = item.toString();
            if (path.isNotEmpty() && recentFiles.size() < kMaxRecentFiles)
                recentFiles.emplace_back(path);
        }
    }
}

void RecentFilesManager::save() const
{
    auto* root = new juce::DynamicObject();
    juce::Array<juce::var> arr;
    for (const auto& f : recentFiles)
        arr.add(f.getFullPathName());
    root->setProperty("recent", arr);

    juce::String ignored;
    FileUtils::atomicWriteTextFile(storageFile, juce::JSON::toString(juce::var(root), false), ignored);
}

} // namespace sluga
