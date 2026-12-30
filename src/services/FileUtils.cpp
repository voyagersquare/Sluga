#include "services/FileUtils.h"

#include <random>
#include <string>

#if JUCE_WINDOWS
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
#else
  #include <cerrno>
  #include <cstdio>
  #include <cstring>
  #include <unistd.h>
#endif

namespace sluga
{

juce::String FileUtils::toPlatformLongPath(const juce::File& file)
{
    const auto full = file.getFullPathName();
#if JUCE_WINDOWS
    const auto normalized = full.replaceCharacter('/', '\\');
    if (normalized.length() >= 240 && !normalized.startsWith("\\\\?\\"))
    {
        if (normalized.startsWith("\\\\"))
            return "\\\\?\\UNC\\" + normalized.substring(2);
        return "\\\\?\\" + normalized;
    }
    return normalized;
#else
    return full;
#endif
}

juce::String FileUtils::sanitizeFileName(const juce::String& rawName)
{
    juce::String out;
    const juce::String illegal = "<>:\"/\\|?*";
    for (auto ptr = rawName.getCharPointer(); !ptr.isEmpty(); ++ptr)
    {
        const juce::juce_wchar ch = *ptr;
        if (ch < 32 || illegal.containsChar(ch))
            out << '_';
        else
            out << ch;
    }
    out = out.trim();
    while (out.endsWithChar('.'))
        out = out.dropLastCharacters(1).trim();
    if (out.isEmpty())
        out = "Untitled";
    return out;
}

juce::String FileUtils::diagnoseWriteFailure(const juce::File& targetFile, juce::int64 bytesNeeded)
{
    const auto parent = targetFile.getParentDirectory();
    if (!parent.exists())
        return "Odredisna mapa ne postoji: " + parent.getFullPathName();

    const juce::int64 freeBytes = parent.getBytesFreeOnVolume();
    if (freeBytes >= 0 && bytesNeeded > 0 && freeBytes < bytesNeeded + 65536)
        return "Nedovoljno slobodnog prostora na disku (" + juce::File::descriptionOfSizeInBytes(freeBytes) + " dostupno).";

    if (targetFile.existsAsFile() && !targetFile.hasWriteAccess())
        return "Nema dozvole za pisanje ili je datoteka zasticena od pisanja (read-only): " + targetFile.getFileName();

    if (!parent.hasWriteAccess())
        return "Nema dozvole za pisanje u mapu: " + parent.getFullPathName();

    return "Datoteka je mozda zakljucana u drugom programu ili disk nije dostupan: " + targetFile.getFullPathName();
}

bool FileUtils::atomicReplaceFile(const juce::File& tempFile,
                                  const juce::File& targetFile,
                                  juce::String& errorOut)
{
#if JUCE_WINDOWS
    const juce::String srcLongPath = toPlatformLongPath(tempFile);
    const juce::String dstLongPath = toPlatformLongPath(targetFile);
    const std::wstring srcW(srcLongPath.toWideCharPointer());
    const std::wstring dstW(dstLongPath.toWideCharPointer());
    if (!MoveFileExW(srcW.c_str(), dstW.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        const DWORD errCode = GetLastError();
        tempFile.deleteFile();
        if (errCode == ERROR_SHARING_VIOLATION || errCode == ERROR_LOCK_VIOLATION)
            errorOut = "Datoteka je zakljucana u drugom programu: " + targetFile.getFileName();
        else if (errCode == ERROR_ACCESS_DENIED)
            errorOut = "Pristup odbijen (nema dozvole za zamjenu datoteke): " + targetFile.getFullPathName();
        else if (errCode == ERROR_DISK_FULL || errCode == ERROR_HANDLE_DISK_FULL)
            errorOut = "Disk je pun pri zamjeni datoteke: " + targetFile.getFullPathName();
        else
            errorOut = "Zamjena datoteke nije uspjela (Windows error " + juce::String(static_cast<int>(errCode)) + ").";
        return false;
    }
    return true;
#else
    if (std::rename(tempFile.getFullPathName().toRawUTF8(), targetFile.getFullPathName().toRawUTF8()) != 0)
    {
        const int err = errno;
        tempFile.deleteFile();
        if (err == ENOSPC)
            errorOut = "Disk je pun pri spremanju datoteke: " + targetFile.getFullPathName();
        else if (err == EACCES || err == EPERM || err == EROFS)
            errorOut = "Nema dozvole za pisanje ili je disk samo za citanje: " + targetFile.getFullPathName();
        else
            errorOut = "Atomska zamjena datoteke nije uspjela: " + juce::String(std::strerror(err));
        return false;
    }
    return true;
#endif
}

bool FileUtils::atomicWriteBinaryFile(const juce::File& targetFile,
                                      const void* data,
                                      size_t numBytes,
                                      juce::String& errorOut)
{
    const auto parent = targetFile.getParentDirectory();
    if (!parent.exists())
    {
        const auto res = parent.createDirectory();
        if (res.failed())
        {
            errorOut = "Nije moguce stvoriti mapu '" + parent.getFullPathName() + "': " + res.getErrorMessage();
            return false;
        }
    }

    const juce::int64 freeBytes = parent.getBytesFreeOnVolume();
    if (freeBytes >= 0 && static_cast<juce::int64>(numBytes) + 65536 > freeBytes)
    {
        errorOut = "Disk je pun! Potrebno: " + juce::File::descriptionOfSizeInBytes(static_cast<juce::int64>(numBytes))
                 + ", slobodno: " + juce::File::descriptionOfSizeInBytes(freeBytes);
        return false;
    }

    std::random_device rd;
    const auto suffix = juce::String::toHexString(static_cast<int>(rd() & 0x7fffffff));
    const juce::File tempFile = parent.getChildFile("." + targetFile.getFileName() + ".tmp_" + suffix);

    {
        auto stream = tempFile.createOutputStream();
        if (!stream || !stream->openedOk())
        {
            errorOut = diagnoseWriteFailure(targetFile, static_cast<juce::int64>(numBytes));
            tempFile.deleteFile();
            return false;
        }

        if (numBytes > 0 && !stream->write(data, numBytes))
        {
            errorOut = "Greska pri pisanju privremene datoteke (moguc pun disk): " + tempFile.getFullPathName();
            stream.reset();
            tempFile.deleteFile();
            return false;
        }
        stream->flush();
    }

    if (tempFile.getSize() != static_cast<juce::int64>(numBytes))
    {
        errorOut = "Nepotpuno pisanje na disk (ocekivano " + juce::String(numBytes) + " B, zapisano "
                 + juce::String(tempFile.getSize()) + " B).";
        tempFile.deleteFile();
        return false;
    }

    return atomicReplaceFile(tempFile, targetFile, errorOut);
}

bool FileUtils::atomicWriteTextFile(const juce::File& targetFile,
                                    const juce::String& utf8Content,
                                    juce::String& errorOut)
{
    const char* raw = utf8Content.toRawUTF8();
    const size_t len = utf8Content.getNumBytesAsUTF8();
    return atomicWriteBinaryFile(targetFile, raw, len, errorOut);
}

bool FileUtils::safeCopyFile(const juce::File& sourceFile,
                             const juce::File& destFile,
                             juce::String& errorOut)
{
    if (!sourceFile.existsAsFile())
    {
        errorOut = "Izvorna datoteka ne postoji: " + sourceFile.getFullPathName();
        return false;
    }
    if (sourceFile == destFile)
        return true;

    const auto parent = destFile.getParentDirectory();
    if (!parent.exists() && parent.createDirectory().failed())
    {
        errorOut = "Nije moguce stvoriti mapu: " + parent.getFullPathName();
        return false;
    }

    const juce::int64 srcSize = sourceFile.getSize();
    const juce::int64 freeBytes = parent.getBytesFreeOnVolume();
    if (freeBytes >= 0 && srcSize + 65536 > freeBytes)
    {
        errorOut = "Nedovoljno prostora na disku za kopiranje '" + sourceFile.getFileName() + "'.";
        return false;
    }

    juce::MemoryBlock data;
    if (!sourceFile.loadFileAsData(data))
    {
        errorOut = "Nije moguce procitati datoteku (mozda je zakljucana): " + sourceFile.getFullPathName();
        return false;
    }

    return atomicWriteBinaryFile(destFile, data.getData(), data.getSize(), errorOut);
}

bool FileUtils::moveToRecycleBin(const juce::File& file, juce::String& errorOut)
{
    if (!file.exists())
        return true;
    if (!file.moveToTrash())
    {
        errorOut = "Nije moguce premjestiti u Recycle Bin (provjeri dozvole ili je li datoteka otvorena): " + file.getFullPathName();
        return false;
    }
    return true;
}

juce::File FileUtils::resolveMediaPath(const juce::String& storedPath, const juce::File& projectDir)
{
    if (storedPath.isEmpty())
        return {};
    if (juce::File::isAbsolutePath(storedPath))
        return juce::File(storedPath);
    if (projectDir != juce::File())
        return projectDir.getChildFile(storedPath);
    return juce::File::getCurrentWorkingDirectory().getChildFile(storedPath);
}

juce::String FileUtils::makeRelativeIfInside(const juce::File& mediaFile, const juce::File& projectDir)
{
    if (mediaFile == juce::File())
        return {};
    if (projectDir != juce::File() && mediaFile.isAChildOf(projectDir))
        return mediaFile.getRelativePathFrom(projectDir).replaceCharacter('\\', '/');
    return mediaFile.getFullPathName();
}

juce::File FileUtils::getAppDataDirectory()
{
    auto dir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("SlugaDAW");
    dir.createDirectory();
    return dir;
}

juce::File FileUtils::makeUniqueChildFile(const juce::File& dir, const juce::String& baseName, const juce::String& extensionWithDot)
{
    const auto cleanBase = sanitizeFileName(baseName);
    auto candidate = dir.getChildFile(cleanBase + extensionWithDot);
    int suffix = 2;
    while (candidate.exists())
        candidate = dir.getChildFile(cleanBase + "_" + juce::String(suffix++) + extensionWithDot);
    return candidate;
}

} // namespace sluga
