#pragma once

#include "warp/ClipWarpPlayer.h"
#include "warp/TempoMap.h"
#include "warp/WarpMap.h"
#include "warp/WarpTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <unordered_map>

namespace sluga
{

struct StretchCacheKey
{
    uint64_t hi = 0;
    uint64_t lo = 0;

    bool isValid() const noexcept { return hi != 0 || lo != 0; }
    bool operator==(const StretchCacheKey& other) const noexcept { return hi == other.hi && lo == other.lo; }
    bool operator!=(const StretchCacheKey& other) const noexcept { return !(*this == other); }

    juce::String toHexString() const;

    // Deterministic 128-bit content key combining:
    // source audio hash, WarpMap, effective WarpMode, all WarpParameters,
    // clip-local TempoMap span, output sample rate, and kStretchAlgorithmVersion.
    static StretchCacheKey compute(const ClipWarpConfig& clipConfig,
                                   const TempoMap& tempoMap,
                                   double outputSampleRate) noexcept;
};

struct StretchCacheKeyHash
{
    size_t operator()(const StretchCacheKey& k) const noexcept
    {
        return static_cast<size_t>(k.hi ^ (k.lo + 0x9e3779b97f4a7c15ULL + (k.hi << 6) + (k.hi >> 2)));
    }
};

struct StretchCacheRequest
{
    juce::String ownerTag; // Per-clip slot tag so newer edits cancel superseded in-flight renders
    ClipWarpConfig clipConfig;
    TempoMap tempoMap;
    double outputSampleRate = 48000.0;
    uint64_t playerConfigHash = 0;
    std::function<void(std::shared_ptr<const juce::AudioBuffer<float>> buffer,
                       double sampleRate,
                       uint64_t playerConfigHash,
                       StretchCacheKey cacheKey)> onReady;
};

struct StretchCacheStats
{
    uint64_t diskBytesUsed = 0;
    uint64_t maxDiskBytes = 512ULL * 1024ULL * 1024ULL;
    int diskFileCount = 0;
    uint64_t memoryBytesUsed = 0;
    uint64_t maxMemoryBytes = 128ULL * 1024ULL * 1024ULL;
    int memoryEntries = 0;
    int pendingJobs = 0;
    uint64_t completedRenders = 0;
    uint64_t memoryHits = 0;
    uint64_t diskHits = 0;
};

// Background high-quality offline stretch renderer with two-tier (RAM + Disk) LRU caching.
//
// Threading & RT guarantees:
// - Never called from the audio thread.
// - Background juce::ThreadPool renders dry HQ buffers (unity 0 dB, no fades) using
//   StretchQualityMode::HighQualityOffline while the user hears real-time playback.
// - On completion (or instant RAM/Disk hit), invokes onReady so AudioEngine publishes
//   the immutable shared_ptr buffer lock-free into ClipWarpPlayer for a 10 ms equal-power crossfade.
// - Atomic temp-file writes and checksum validation protect against truncated/corrupted disk files.
// - Enforces configurable maximum disk cache size via LRU eviction.
class StretchCache
{
public:
    static constexpr uint64_t kDefaultMaxDiskBytes = 512ULL * 1024ULL * 1024ULL;
    static constexpr uint64_t kDefaultMaxMemoryBytes = 128ULL * 1024ULL * 1024ULL;

    explicit StretchCache(const juce::File& cacheDirectoryOverride = {},
                          uint64_t maxDiskSizeBytes = kDefaultMaxDiskBytes,
                          int numWorkerThreads = 0);
    ~StretchCache();

    StretchCache(const StretchCache&) = delete;
    StretchCache& operator=(const StretchCache&) = delete;

    // Lifecycle & configuration
    void setEnabled(bool shouldBeEnabled);
    bool isEnabled() const noexcept { return enabledAtomic.load(std::memory_order_relaxed); }

    void setCacheDirectory(const juce::File& newDir);
    juce::File getCacheDirectory() const;

    void setMaxDiskSizeBytes(uint64_t maxBytes);
    void setMaxDiskSizeMb(int maxMb);
    uint64_t getMaxDiskSizeBytes() const noexcept { return maxDiskBytesAtomic.load(std::memory_order_relaxed); }

    void setMaxMemorySizeBytes(uint64_t maxBytes);

    // Submits a clip for HQ background rendering (or serves immediately from RAM/disk cache).
    // Returns the computed StretchCacheKey (invalid if request was skipped/disabled).
    StretchCacheKey requestRender(const StretchCacheRequest& request);

    // Cancels any pending/running job for a specific clip slot tag, or all jobs.
    void cancelOwner(const juce::String& ownerTag);
    void cancelAllJobs();

    // Waits until all queued/running jobs complete (for tests & clean teardown).
    bool waitForAllJobs(int timeoutMs = 15000);

    // Explicit shutdown (cancels jobs and joins worker pool before owner destroys targets).
    void shutdown();

    // Deletes all in-memory and on-disk cache entries.
    void clearAll();

    // Enforces maxDiskBytes by evicting least-recently-used .scache files on disk.
    void pruneDiskCache();

    // Synchronous lookup in RAM/disk (off-RT only).
    std::shared_ptr<const juce::AudioBuffer<float>> lookupMemory(const StretchCacheKey& key);
    std::shared_ptr<const juce::AudioBuffer<float>> lookupDisk(const StretchCacheKey& key, double& outSampleRate);

    // Synchronous deterministic HQ offline render helper (dry 0 dB, no clip fades).
    static std::shared_ptr<const juce::AudioBuffer<float>> renderHqBufferSync(
        const ClipWarpConfig& clipConfig,
        const TempoMap& tempoMap,
        double outputSampleRate,
        const std::atomic<bool>* cancelFlag = nullptr,
        const std::atomic<bool>* secondaryCancelFlag = nullptr);

    StretchCacheStats getStats() const;
    int getPendingJobsCount() const noexcept { return std::max(0, pendingJobsAtomic.load(std::memory_order_relaxed)); }

private:
    class RenderJob;

    struct MemoryEntry
    {
        StretchCacheKey key;
        std::shared_ptr<const juce::AudioBuffer<float>> buffer;
        double sampleRate = 48000.0;
        uint64_t sizeBytes = 0;
    };

    void ensurePoolCreated();
    void insertMemory(const StretchCacheKey& key,
                      std::shared_ptr<const juce::AudioBuffer<float>> buffer,
                      double sampleRate);
    bool writeDiskEntry(const StretchCacheKey& key,
                        const juce::AudioBuffer<float>& buffer,
                        double sampleRate);
    juce::File getFileForKey(const StretchCacheKey& key) const;
    void notifyJobFinished(const juce::String& ownerTag, uint64_t generation);

    mutable juce::CriticalSection stateLock;
    juce::File cacheDir;
    std::atomic<bool> enabledAtomic { true };
    std::atomic<bool> shuttingDownAtomic { false };
    std::atomic<uint64_t> maxDiskBytesAtomic { kDefaultMaxDiskBytes };
    uint64_t maxMemoryBytes = kDefaultMaxMemoryBytes;
    int workerCount = 2;

    std::unique_ptr<juce::ThreadPool> threadPool;

    // In-memory LRU (front = most recently used)
    std::list<MemoryEntry> memLruList;
    std::unordered_map<StretchCacheKey, std::list<MemoryEntry>::iterator, StretchCacheKeyHash> memLookup;
    uint64_t memoryBytesUsed = 0;

    // Per-owner cancellation tokens for coalescing rapid UI edits
    struct OwnerState
    {
        uint64_t generation = 0;
        std::shared_ptr<std::atomic<bool>> cancelFlag;
    };
    std::unordered_map<juce::String, OwnerState> ownerStates;
    uint64_t nextGeneration = 1;

    // Stats counters
    std::atomic<int> pendingJobsAtomic { 0 };
    std::atomic<uint64_t> completedRendersAtomic { 0 };
    std::atomic<uint64_t> memoryHitsAtomic { 0 };
    std::atomic<uint64_t> diskHitsAtomic { 0 };
};

} // namespace sluga
