#pragma once

#include <juce_core/juce_core.h>
#include <vector>

namespace sluga
{

class RecentFilesManager
{
public:
    static constexpr size_t kMaxRecentFiles = 10;

    explicit RecentFilesManager(const juce::File& storageFileOverride = {});

    void addRecentFile(const juce::File& file);
    void removeRecentFile(const juce::File& file);
    void clear();
    std::vector<juce::File> getRecentFiles() const;

private:
    void load();
    void save() const;

    juce::File storageFile;
    mutable juce::CriticalSection lock;
    std::vector<juce::File> recentFiles;
};

} // namespace sluga
