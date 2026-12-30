#pragma once

#include <juce_core/juce_core.h>
#include <vector>

namespace sluga
{

class FileUtils
{
public:
    // Converts a JUCE File path to a Windows extended-length path (\\?\) when > 240 chars,
    // preserving full UTF-8 Unicode (č, ć, š, ž, đ).
    static juce::String toPlatformLongPath(const juce::File& file);

    // Sanitizes a user-supplied filename while preserving Croatian/Unicode letters (č, ć, š, ž, đ).
    static juce::String sanitizeFileName(const juce::String& rawName);

    // Writes UTF-8 text atomically: writes temp file in target directory, verifies completeness,
    // and replaces destination atomically so a crash/power-loss never corrupts the saved project.
    static bool atomicWriteTextFile(const juce::File& targetFile,
                                    const juce::String& utf8Content,
                                    juce::String& errorOut);

    // Atomically replaces targetFile with tempFile (MoveFileExW on Windows, rename on POSIX).
    // Deletes tempFile on failure and sets a user-friendly error message.
    static bool atomicReplaceFile(const juce::File& tempFile,
                                  const juce::File& targetFile,
                                  juce::String& errorOut);

    // Writes binary data atomically (used for MIDI files and cache files).
    static bool atomicWriteBinaryFile(const juce::File& targetFile,
                                      const void* data,
                                      size_t numBytes,
                                      juce::String& errorOut);

    // Copies a file safely using temp-file-then-replace and returns clear error messages
    // (disk full, permission denied, file locked/missing).
    static bool safeCopyFile(const juce::File& sourceFile,
                             const juce::File& destFile,
                             juce::String& errorOut);

    // Moves a file to the Windows Recycle Bin (or OS Trash on Linux/macOS).
    static bool moveToRecycleBin(const juce::File& file, juce::String& errorOut);

    // Resolves a stored relative or absolute path against a project root directory.
    static juce::File resolveMediaPath(const juce::String& storedPath, const juce::File& projectDir);

    // Returns a relative path (using '/' separators) if mediaFile lies inside projectDir, else full path.
    static juce::String makeRelativeIfInside(const juce::File& mediaFile, const juce::File& projectDir);

    // Produces a human-readable error message diagnosing disk full, permissions, read-only, or lock issues.
    static juce::String diagnoseWriteFailure(const juce::File& targetFile, juce::int64 bytesNeeded = 0);

    // Returns Sluga's per-user app data directory (%APPDATA%/SlugaDAW on Windows).
    static juce::File getAppDataDirectory();

    // Generates a non-colliding file inside dir (e.g. Vocal.wav -> Vocal_2.wav if Vocal.wav exists).
    static juce::File makeUniqueChildFile(const juce::File& dir, const juce::String& baseName, const juce::String& extensionWithDot);
};

} // namespace sluga
