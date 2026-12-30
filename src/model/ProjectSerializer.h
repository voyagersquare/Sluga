#pragma once

#include "model/DawModel.h"

namespace sluga
{

class ProjectSerializer
{
public:
    static juce::String toJson(const Project& project, const juce::File& relativeBaseDir = {});
    static bool fromJson(const juce::String& jsonText, Project& outProject, juce::String* errorMessage = nullptr);

    // Atomic save (temp file + replace) with full error reporting
    static bool saveToFile(const Project& project, const juce::File& file, juce::String* errorMessage = nullptr);
    static bool loadFromFile(const juce::File& file, Project& outProject, juce::String* errorMessage = nullptr);
};

} // namespace sluga
