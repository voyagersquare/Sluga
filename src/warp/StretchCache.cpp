#include "warp/StretchCache.h"
#include "services/FileUtils.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace sluga
{

namespace
{

constexpr uint64_t kDiskMagic = 0x534C475343303031ULL; // "SLGSC001"
constexpr double kMaxCacheRenderSeconds = 600.0;       // Cap single cached clip render at 10 minutes
constexpr int64_t kMaxCacheRenderSamples = 48000LL * 600LL * 4LL; // Safety ceiling (~115M samples @ 192 kHz)

struct DiskHeader
{
    uint64_t magic = kDiskMagic;
    uint32_t algorithmVersion = kStretchAlgorithmVersion;
    uint32_t numChannels = 0;
    uint32_t numSamples = 0;
    uint32_t reserved = 0;
    double sampleRate = 48000.0;
    uint64_t payloadChecksum = 0;
};

static_assert(sizeof(DiskHeader) == 40, "DiskHeader layout must stay packed at 40 bytes");

inline uint64_t fnvMixBytes(uint64_t h, const void* data, size_t len) noexcept
{
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i)
    {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

template <typename T>
inline void dualMix(uint64_t& hi, uint64_t& lo, const T& value) noexcept
{
    uint64_t bits = 0;
    if constexpr (sizeof(T) == 8)
        std::memcpy(&bits, &value, 8);
    else if constexpr (sizeof(T) == 4)
    {
        uint32_t b32 = 0;
        std::memcpy(&b32, &value, 4);
        bits = static_cast<uint64_t>(b32);
    }
    else
    {
        bits = static_cast<uint64_t>(value);
    }

    lo = fnvMixBytes(lo, &bits, sizeof(bits));
    // Independent SplitMix64 lane for upper 64 bits
    uint64_t z = bits + 0x9e3779b97f4a7c15ULL + (hi * 0xbf58476d1ce4e5b9ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    hi ^= z ^ (z >> 31);
}

inline double computeRenderBeatsForClip(const ClipWarpConfig& cfg) noexcept
{
    if (cfg.looping && cfg.loopLengthBeats > 0.05)
        return std::clamp(cfg.loopLengthBeats, 0.05, 16384.0);
    return std::clamp(cfg.lengthBeats, 0.05, 16384.0);
}

uint64_t computeBufferPayloadChecksum(const juce::AudioBuffer<float>& buf) noexcept
{
    uint64_t h = 14695981039346656037ULL;
    const int chCount = buf.getNumChannels();
    const int nSamp = buf.getNumSamples();
    for (int ch = 0; ch < chCount; ++ch)
    {
        const float* ptr = buf.getReadPointer(ch);
        h = fnvMixBytes(h, ptr, static_cast<size_t>(nSamp) * sizeof(float));
    }
    return h;
}

} // namespace

// =============================================================================
// StretchCacheKey
// =============================================================================
juce::String StretchCacheKey::toHexString() const
{
    return juce::String::toHexString(hi).paddedLeft('0', 16).toLowerCase()
         + juce::String::toHexString(lo).paddedLeft('0', 16).toLowerCase();
}

StretchCacheKey StretchCacheKey::compute(const ClipWarpConfig& clipConfig,
                                         const TempoMap& tempoMap,
                                         double outputSampleRate) noexcept
{
    StretchCacheKey key;
    if (!clipConfig.sourceBuffer || clipConfig.sourceBuffer->getNumSamples() <= 0)
        return key;

    uint64_t hi = 0x243f6a8885a308d3ULL;
    uint64_t lo = 14695981039346656037ULL;

    // 1. Algorithm version & output sample rate
    dualMix(hi, lo, kStretchAlgorithmVersion);
    dualMix(hi, lo, std::llround(outputSampleRate * 100.0));
    dualMix(hi, lo, std::llround(clipConfig.sourceSampleRate * 100.0));

    // 2. Source audio content hash (all channels, full-buffer stride 1 up to 1M samples)
    const auto& src = *clipConfig.sourceBuffer;
    const int srcCh = src.getNumChannels();
    const int srcSamples = src.getNumSamples();
    dualMix(hi, lo, static_cast<uint32_t>(srcCh));
    dualMix(hi, lo, static_cast<uint32_t>(srcSamples));

    const int stride = (srcSamples <= 1048576) ? 1 : std::max(1, srcSamples / 262144);
    for (int ch = 0; ch < srcCh; ++ch)
    {
        const float* p = src.getReadPointer(ch);
        for (int i = 0; i < srcSamples; i += stride)
        {
            // Canonicalize -0.0f to +0.0f for cross-platform bit stability
            const float s = (p[i] == 0.0f) ? 0.0f : p[i];
            dualMix(hi, lo, s);
        }
        // Always include the tail sample
        const float tail = (p[srcSamples - 1] == 0.0f) ? 0.0f : p[srcSamples - 1];
        dualMix(hi, lo, tail);
    }

    // 3. WarpMap content hash
    dualMix(hi, lo, clipConfig.warpMap.computeContentHash());

    // 4. Effective WarpMode & all WarpParameters
    const auto& wp = clipConfig.params;
    dualMix(hi, lo, static_cast<uint32_t>(wp.getEffectiveMode()));
    dualMix(hi, lo, std::llround(wp.pitchSemitones * 1e6));
    dualMix(hi, lo, std::llround(wp.pitchCents * 1e6));
    dualMix(hi, lo, static_cast<uint32_t>(wp.beatsPreserve));
    dualMix(hi, lo, static_cast<uint32_t>(wp.beatsLoopMode));
    dualMix(hi, lo, std::llround(static_cast<double>(wp.beatsEnvelope) * 1e4));
    dualMix(hi, lo, std::llround(static_cast<double>(wp.tonesGrainSizeMs) * 1e4));
    dualMix(hi, lo, std::llround(static_cast<double>(wp.textureGrainSizeMs) * 1e4));
    dualMix(hi, lo, std::llround(static_cast<double>(wp.textureFluctuation) * 1e4));
    dualMix(hi, lo, std::llround(static_cast<double>(wp.formantsPercent) * 1e4));
    dualMix(hi, lo, std::llround(static_cast<double>(wp.formantEnvelope) * 1e4));
    dualMix(hi, lo, std::llround(clipConfig.sourceBpm * 1e6));

    // Transient markers used by Beats mode
    if (wp.getEffectiveMode() == WarpMode::Beats)
    {
        dualMix(hi, lo, static_cast<uint64_t>(clipConfig.transientSamples.size()));
        for (int64_t t : clipConfig.transientSamples)
            dualMix(hi, lo, t);
    }

    // 5. Clip-local TempoMap slice across [startBeat, startBeat + renderBeats]
    const double renderBeats = computeRenderBeatsForClip(clipConfig);
    const double startBeat = clipConfig.startBeat;
    const double endBeat = startBeat + renderBeats;
    dualMix(hi, lo, std::llround(renderBeats * 1e6));
    dualMix(hi, lo, std::llround(tempoMap.bpmAtBeat(startBeat) * 1e6));
    dualMix(hi, lo, std::llround(tempoMap.bpmAtBeat(endBeat) * 1e6));
    const double durationSec = std::max(0.0, tempoMap.beatToSeconds(endBeat) - tempoMap.beatToSeconds(startBeat));
    dualMix(hi, lo, std::llround(durationSec * 1e9));

    for (const auto& pt : tempoMap.getPoints())
    {
        if (pt.beat >= startBeat - 1e-6 && pt.beat <= endBeat + 1e-6)
        {
            dualMix(hi, lo, std::llround((pt.beat - startBeat) * 1e6));
            dualMix(hi, lo, std::llround(pt.bpm * 1e6));
            dualMix(hi, lo, static_cast<uint32_t>(pt.linearRampToNext ? 1u : 0u));
        }
    }

    if (hi == 0 && lo == 0)
        lo = 1;
    key.hi = hi;
    key.lo = lo;
    return key;
}

// =============================================================================
// Background Render Job
// =============================================================================
class StretchCache::RenderJob : public juce::ThreadPoolJob
{
public:
    RenderJob(StretchCache& ownerRef,
              StretchCacheRequest req,
              StretchCacheKey key,
              uint64_t gen,
              std::shared_ptr<std::atomic<bool>> cancel)
        : juce::ThreadPoolJob("SlugaHqStretch_" + key.toHexString().substring(0, 8)),
          owner(ownerRef),
          request(std::move(req)),
          cacheKey(key),
          generation(gen),
          cancelFlag(std::move(cancel))
    {
    }

    JobStatus runJob() override
    {
        struct FinishGuard
        {
            StretchCache& cache;
            juce::String tag;
            uint64_t gen;
            ~FinishGuard() { cache.notifyJobFinished(tag, gen); }
        } guard { owner, request.ownerTag, generation };

        auto isCancelled = [&]() noexcept -> bool
        {
            return shouldExit()
                || owner.shuttingDownAtomic.load(std::memory_order_acquire)
                || (cancelFlag && cancelFlag->load(std::memory_order_acquire));
        };

        if (isCancelled())
            return jobHasFinished;

        try
        {
            // 1. Check in-memory cache first (another job may have just finished the same key)
            if (auto memBuf = owner.lookupMemory(cacheKey))
            {
                if (!isCancelled() && request.onReady)
                    request.onReady(memBuf, request.outputSampleRate, request.playerConfigHash, cacheKey);
                return jobHasFinished;
            }

            // 2. Check on-disk cache
            double diskSr = request.outputSampleRate;
            if (auto diskBuf = owner.lookupDisk(cacheKey, diskSr))
            {
                if (std::abs(diskSr - request.outputSampleRate) <= 1.0)
                {
                    owner.insertMemory(cacheKey, diskBuf, diskSr);
                    if (!isCancelled() && request.onReady)
                        request.onReady(diskBuf, diskSr, request.playerConfigHash, cacheKey);
                    return jobHasFinished;
                }
            }

            if (isCancelled())
                return jobHasFinished;

            // 3. Render fresh HQ offline buffer
            auto rendered = StretchCache::renderHqBufferSync(
                request.clipConfig,
                request.tempoMap,
                request.outputSampleRate,
                cancelFlag.get(),
                &owner.shuttingDownAtomic);

            if (!rendered || rendered->getNumSamples() <= 0 || isCancelled())
                return jobHasFinished;

            owner.completedRendersAtomic.fetch_add(1, std::memory_order_relaxed);
            owner.insertMemory(cacheKey, rendered, request.outputSampleRate);
            owner.writeDiskEntry(cacheKey, *rendered, request.outputSampleRate);

            if (!isCancelled() && request.onReady)
                request.onReady(rendered, request.outputSampleRate, request.playerConfigHash, cacheKey);
        }
        catch (...)
        {
        }

        return jobHasFinished;
    }

private:
    StretchCache& owner;
    StretchCacheRequest request;
    StretchCacheKey cacheKey;
    uint64_t generation = 0;
    std::shared_ptr<std::atomic<bool>> cancelFlag;
};

// =============================================================================
// StretchCache Implementation
// =============================================================================
StretchCache::StretchCache(const juce::File& cacheDirectoryOverride,
                           uint64_t maxDiskSizeBytes,
                           int numWorkerThreads)
{
    if (cacheDirectoryOverride != juce::File())
        cacheDir = cacheDirectoryOverride;
    else
        cacheDir = FileUtils::getAppDataDirectory().getChildFile("StretchCache");

    maxDiskBytesAtomic.store(std::max<uint64_t>(64ULL * 1024ULL, maxDiskSizeBytes), std::memory_order_relaxed);

    if (numWorkerThreads > 0)
        workerCount = std::clamp(numWorkerThreads, 1, 8);
    else
        workerCount = std::clamp(juce::SystemStats::getNumCpus() / 2, 1, 4);
}

StretchCache::~StretchCache()
{
    shutdown();
}

void StretchCache::ensurePoolCreated()
{
    if (!threadPool && !shuttingDownAtomic.load(std::memory_order_acquire))
    {
        juce::ThreadPoolOptions opts;
        opts = opts.withThreadName("SlugaStretchCache")
                   .withNumberOfThreads(workerCount);
        threadPool = std::make_unique<juce::ThreadPool>(opts);
    }
}

void StretchCache::setEnabled(bool shouldBeEnabled)
{
    enabledAtomic.store(shouldBeEnabled, std::memory_order_release);
    if (!shouldBeEnabled)
        cancelAllJobs();
}

void StretchCache::setCacheDirectory(const juce::File& newDir)
{
    const juce::ScopedLock sl(stateLock);
    if (newDir != juce::File())
    {
        cacheDir = newDir;
        cacheDir.createDirectory();
    }
}

juce::File StretchCache::getCacheDirectory() const
{
    const juce::ScopedLock sl(stateLock);
    return cacheDir;
}

void StretchCache::setMaxDiskSizeBytes(uint64_t maxBytes)
{
    const uint64_t clamped = std::max<uint64_t>(64ULL * 1024ULL, maxBytes);
    maxDiskBytesAtomic.store(clamped, std::memory_order_release);
    pruneDiskCache();
}

void StretchCache::setMaxDiskSizeMb(int maxMb)
{
    const uint64_t mb = static_cast<uint64_t>(std::clamp(maxMb, 1, 16384));
    setMaxDiskSizeBytes(mb * 1024ULL * 1024ULL);
}

void StretchCache::setMaxMemorySizeBytes(uint64_t maxBytes)
{
    const juce::ScopedLock sl(stateLock);
    maxMemoryBytes = std::max<uint64_t>(1024ULL * 1024ULL, maxBytes);
    while (memoryBytesUsed > maxMemoryBytes && !memLruList.empty())
    {
        const auto& oldest = memLruList.back();
        memoryBytesUsed = (memoryBytesUsed >= oldest.sizeBytes) ? (memoryBytesUsed - oldest.sizeBytes) : 0;
        memLookup.erase(oldest.key);
        memLruList.pop_back();
    }
}

StretchCacheKey StretchCache::requestRender(const StretchCacheRequest& request)
{
    if (!enabledAtomic.load(std::memory_order_acquire)
        || shuttingDownAtomic.load(std::memory_order_acquire)
        || !request.clipConfig.sourceBuffer
        || request.clipConfig.sourceBuffer->getNumSamples() <= 0
        || !request.clipConfig.warpEnabled
        || request.clipConfig.tempoMode != TrackTempoMode::Timestretch)
    {
        return {};
    }

    const StretchCacheKey key = StretchCacheKey::compute(
        request.clipConfig, request.tempoMap, request.outputSampleRate);
    if (!key.isValid())
        return {};

    // Fast path: immediate RAM hit (no worker job needed)
    if (auto memBuf = lookupMemory(key))
    {
        cancelOwner(request.ownerTag);
        if (request.onReady)
            request.onReady(memBuf, request.outputSampleRate, request.playerConfigHash, key);
        return key;
    }

    // Schedule background job (handles both disk hit and full HQ offline render off UI/audio threads)
    std::shared_ptr<std::atomic<bool>> cancelFlag;
    uint64_t gen = 0;
    {
        const juce::ScopedLock sl(stateLock);
        if (shuttingDownAtomic.load(std::memory_order_acquire))
            return {};

        ensurePoolCreated();

        if (request.ownerTag.isNotEmpty())
        {
            auto it = ownerStates.find(request.ownerTag);
            if (it != ownerStates.end() && it->second.cancelFlag)
                it->second.cancelFlag->store(true, std::memory_order_release);

            gen = nextGeneration++;
            cancelFlag = std::make_shared<std::atomic<bool>>(false);
            ownerStates[request.ownerTag] = OwnerState { gen, cancelFlag };
        }
        else
        {
            gen = nextGeneration++;
            cancelFlag = std::make_shared<std::atomic<bool>>(false);
        }

        pendingJobsAtomic.fetch_add(1, std::memory_order_relaxed);
        threadPool->addJob(new RenderJob(*this, request, key, gen, cancelFlag), true);
    }

    return key;
}

void StretchCache::cancelOwner(const juce::String& ownerTag)
{
    if (ownerTag.isEmpty())
        return;
    const juce::ScopedLock sl(stateLock);
    auto it = ownerStates.find(ownerTag);
    if (it != ownerStates.end() && it->second.cancelFlag)
        it->second.cancelFlag->store(true, std::memory_order_release);
}

void StretchCache::cancelAllJobs()
{
    std::unique_ptr<juce::ThreadPool>* poolPtr = nullptr;
    {
        const juce::ScopedLock sl(stateLock);
        for (auto& kv : ownerStates)
            if (kv.second.cancelFlag)
                kv.second.cancelFlag->store(true, std::memory_order_release);
        ownerStates.clear();
        poolPtr = &threadPool;
    }
    if (poolPtr && *poolPtr)
        (*poolPtr)->removeAllJobs(true, 5000);
}

bool StretchCache::waitForAllJobs(int timeoutMs)
{
    juce::ThreadPool* pool = nullptr;
    {
        const juce::ScopedLock sl(stateLock);
        pool = threadPool.get();
    }
    if (pool == nullptr)
        return true;

    const auto deadline = juce::Time::getMillisecondCounterHiRes() + static_cast<double>(std::max(10, timeoutMs));
    while (pool->getNumJobs() > 0 || pendingJobsAtomic.load(std::memory_order_acquire) > 0)
    {
        if (juce::Time::getMillisecondCounterHiRes() >= deadline)
            return false;
        juce::Thread::sleep(5);
    }
    return true;
}

void StretchCache::shutdown()
{
    shuttingDownAtomic.store(true, std::memory_order_release);
    std::unique_ptr<juce::ThreadPool> poolToDestroy;
    {
        const juce::ScopedLock sl(stateLock);
        for (auto& kv : ownerStates)
            if (kv.second.cancelFlag)
                kv.second.cancelFlag->store(true, std::memory_order_release);
        ownerStates.clear();
        poolToDestroy = std::move(threadPool);
    }
    if (poolToDestroy)
    {
        poolToDestroy->removeAllJobs(true, 8000);
        poolToDestroy.reset();
    }
}

void StretchCache::clearAll()
{
    cancelAllJobs();

    juce::File dirCopy;
    {
        const juce::ScopedLock sl(stateLock);
        memLookup.clear();
        memLruList.clear();
        memoryBytesUsed = 0;
        dirCopy = cacheDir;
    }

    if (dirCopy.isDirectory())
    {
        for (const auto& f : dirCopy.findChildFiles(juce::File::findFiles, false, "*.scache"))
            f.deleteFile();
        for (const auto& f : dirCopy.findChildFiles(juce::File::findFiles, false, "*.tmp_scache"))
            f.deleteFile();
    }
}

void StretchCache::notifyJobFinished(const juce::String& ownerTag, uint64_t generation)
{
    const juce::ScopedLock sl(stateLock);
    const int prev = pendingJobsAtomic.fetch_sub(1, std::memory_order_acq_rel);
    if (prev <= 0)
        pendingJobsAtomic.store(0, std::memory_order_relaxed);

    if (ownerTag.isNotEmpty())
    {
        auto it = ownerStates.find(ownerTag);
        if (it != ownerStates.end() && it->second.generation == generation)
            ownerStates.erase(it);
    }
}

std::shared_ptr<const juce::AudioBuffer<float>> StretchCache::lookupMemory(const StretchCacheKey& key)
{
    if (!key.isValid())
        return nullptr;

    const juce::ScopedLock sl(stateLock);
    auto it = memLookup.find(key);
    if (it == memLookup.end())
        return nullptr;

    // Move to front (MRU)
    memLruList.splice(memLruList.begin(), memLruList, it->second);
    memoryHitsAtomic.fetch_add(1, std::memory_order_relaxed);
    return it->second->buffer;
}

void StretchCache::insertMemory(const StretchCacheKey& key,
                                std::shared_ptr<const juce::AudioBuffer<float>> buffer,
                                double sampleRate)
{
    if (!key.isValid() || !buffer)
        return;

    const uint64_t bytes = static_cast<uint64_t>(buffer->getNumChannels())
                         * static_cast<uint64_t>(buffer->getNumSamples())
                         * sizeof(float);

    const juce::ScopedLock sl(stateLock);
    if (bytes > maxMemoryBytes)
        return;

    auto it = memLookup.find(key);
    if (it != memLookup.end())
    {
        memoryBytesUsed = (memoryBytesUsed >= it->second->sizeBytes) ? (memoryBytesUsed - it->second->sizeBytes) : 0;
        memLruList.erase(it->second);
        memLookup.erase(it);
    }

    while (memoryBytesUsed + bytes > maxMemoryBytes && !memLruList.empty())
    {
        const auto& oldest = memLruList.back();
        memoryBytesUsed = (memoryBytesUsed >= oldest.sizeBytes) ? (memoryBytesUsed - oldest.sizeBytes) : 0;
        memLookup.erase(oldest.key);
        memLruList.pop_back();
    }

    memLruList.push_front(MemoryEntry { key, std::move(buffer), sampleRate, bytes });
    memLookup[key] = memLruList.begin();
    memoryBytesUsed += bytes;
}

juce::File StretchCache::getFileForKey(const StretchCacheKey& key) const
{
    const juce::ScopedLock sl(stateLock);
    return cacheDir.getChildFile(key.toHexString() + ".scache");
}

std::shared_ptr<const juce::AudioBuffer<float>> StretchCache::lookupDisk(const StretchCacheKey& key, double& outSampleRate)
{
    if (!key.isValid())
        return nullptr;

    const juce::File file = getFileForKey(key);
    if (!file.existsAsFile())
        return nullptr;

    auto in = file.createInputStream();
    if (!in || !in->openedOk())
        return nullptr;

    DiskHeader hdr;
    if (in->read(&hdr, static_cast<int>(sizeof(hdr))) != static_cast<int>(sizeof(hdr)))
    {
        file.deleteFile();
        return nullptr;
    }

    if (hdr.magic != kDiskMagic
        || hdr.algorithmVersion != kStretchAlgorithmVersion
        || hdr.numChannels == 0 || hdr.numChannels > 2
        || hdr.numSamples == 0 || hdr.numSamples > static_cast<uint32_t>(kMaxCacheRenderSamples)
        || hdr.sampleRate < 8000.0 || hdr.sampleRate > 384000.0)
    {
        file.deleteFile();
        return nullptr;
    }

    const int64_t expectedPayloadBytes = static_cast<int64_t>(hdr.numChannels)
                                       * static_cast<int64_t>(hdr.numSamples)
                                       * static_cast<int64_t>(sizeof(float));
    if (in->getTotalLength() != static_cast<int64_t>(sizeof(DiskHeader)) + expectedPayloadBytes)
    {
        file.deleteFile();
        return nullptr;
    }

    auto buf = std::make_shared<juce::AudioBuffer<float>>(static_cast<int>(hdr.numChannels), static_cast<int>(hdr.numSamples));
    for (uint32_t ch = 0; ch < hdr.numChannels; ++ch)
    {
        const int bytesToRead = static_cast<int>(hdr.numSamples * sizeof(float));
        if (in->read(buf->getWritePointer(static_cast<int>(ch)), bytesToRead) != bytesToRead)
        {
            file.deleteFile();
            return nullptr;
        }
    }

    if (computeBufferPayloadChecksum(*buf) != hdr.payloadChecksum)
    {
        file.deleteFile();
        return nullptr;
    }

    // Touch mtime so LRU retains hot disk entries
    file.setLastModificationTime(juce::Time::getCurrentTime());
    outSampleRate = hdr.sampleRate;
    diskHitsAtomic.fetch_add(1, std::memory_order_relaxed);
    return buf;
}

bool StretchCache::writeDiskEntry(const StretchCacheKey& key,
                                  const juce::AudioBuffer<float>& buffer,
                                  double sampleRate)
{
    if (!key.isValid() || buffer.getNumChannels() <= 0 || buffer.getNumSamples() <= 0)
        return false;

    const juce::File destFile = getFileForKey(key);
    const juce::File dir = destFile.getParentDirectory();
    if (!dir.isDirectory() && dir.createDirectory().failed())
        return false;

    const uint64_t payloadBytes = static_cast<uint64_t>(buffer.getNumChannels())
                                * static_cast<uint64_t>(buffer.getNumSamples())
                                * sizeof(float);
    const uint64_t maxDisk = maxDiskBytesAtomic.load(std::memory_order_relaxed);
    if (payloadBytes + sizeof(DiskHeader) > maxDisk)
        return false; // Single entry exceeds entire configured disk cache limit

    const juce::File tmpFile = dir.getChildFile(
        "." + key.toHexString() + "_" + juce::String::toHexString(juce::Random::getSystemRandom().nextInt64()) + ".tmp_scache");

    DiskHeader hdr;
    hdr.magic = kDiskMagic;
    hdr.algorithmVersion = kStretchAlgorithmVersion;
    hdr.numChannels = static_cast<uint32_t>(buffer.getNumChannels());
    hdr.numSamples = static_cast<uint32_t>(buffer.getNumSamples());
    hdr.sampleRate = sampleRate;
    hdr.payloadChecksum = computeBufferPayloadChecksum(buffer);

    {
        auto out = tmpFile.createOutputStream();
        if (!out || !out->openedOk())
            return false;

        if (!out->write(&hdr, sizeof(hdr)))
        {
            tmpFile.deleteFile();
            return false;
        }
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        {
            const size_t chBytes = static_cast<size_t>(buffer.getNumSamples()) * sizeof(float);
            if (!out->write(buffer.getReadPointer(ch), chBytes))
            {
                tmpFile.deleteFile();
                return false;
            }
        }
        out->flush();
    }

    juce::String err;
    if (!FileUtils::atomicReplaceFile(tmpFile, destFile, err))
    {
        tmpFile.deleteFile();
        return false;
    }

    pruneDiskCache();
    return true;
}

void StretchCache::pruneDiskCache()
{
    juce::File dirCopy;
    {
        const juce::ScopedLock sl(stateLock);
        dirCopy = cacheDir;
    }
    if (!dirCopy.isDirectory())
        return;

    const uint64_t maxBytes = maxDiskBytesAtomic.load(std::memory_order_relaxed);
    auto files = dirCopy.findChildFiles(juce::File::findFiles, false, "*.scache");

    struct DiskEntryInfo
    {
        juce::File file;
        int64_t mtimeMs = 0;
        uint64_t sizeBytes = 0;
    };

    std::vector<DiskEntryInfo> entries;
    entries.reserve(static_cast<size_t>(files.size()));
    uint64_t totalBytes = 0;

    for (const auto& f : files)
    {
        const uint64_t sz = static_cast<uint64_t>(std::max<juce::int64>(0, f.getSize()));
        totalBytes += sz;
        entries.push_back({ f, f.getLastModificationTime().toMilliseconds(), sz });
    }

    if (totalBytes <= maxBytes)
        return;

    // Sort oldest modification time first (LRU eviction)
    std::sort(entries.begin(), entries.end(), [](const DiskEntryInfo& a, const DiskEntryInfo& b) {
        if (a.mtimeMs != b.mtimeMs)
            return a.mtimeMs < b.mtimeMs;
        return a.file.getFileName() < b.file.getFileName();
    });

    for (const auto& e : entries)
    {
        if (totalBytes <= maxBytes)
            break;
        if (e.file.deleteFile())
            totalBytes = (totalBytes >= e.sizeBytes) ? (totalBytes - e.sizeBytes) : 0;
    }
}

StretchCacheStats StretchCache::getStats() const
{
    StretchCacheStats stats;
    juce::File dirCopy;
    {
        const juce::ScopedLock sl(stateLock);
        stats.memoryBytesUsed = memoryBytesUsed;
        stats.maxMemoryBytes = maxMemoryBytes;
        stats.memoryEntries = static_cast<int>(memLruList.size());
        dirCopy = cacheDir;
    }

    stats.maxDiskBytes = maxDiskBytesAtomic.load(std::memory_order_relaxed);
    stats.pendingJobs = std::max(0, pendingJobsAtomic.load(std::memory_order_relaxed));
    stats.completedRenders = completedRendersAtomic.load(std::memory_order_relaxed);
    stats.memoryHits = memoryHitsAtomic.load(std::memory_order_relaxed);
    stats.diskHits = diskHitsAtomic.load(std::memory_order_relaxed);

    if (dirCopy.isDirectory())
    {
        auto files = dirCopy.findChildFiles(juce::File::findFiles, false, "*.scache");
        stats.diskFileCount = files.size();
        uint64_t total = 0;
        for (const auto& f : files)
            total += static_cast<uint64_t>(std::max<juce::int64>(0, f.getSize()));
        stats.diskBytesUsed = total;
    }
    return stats;
}

std::shared_ptr<const juce::AudioBuffer<float>> StretchCache::renderHqBufferSync(
    const ClipWarpConfig& clipConfig,
    const TempoMap& tempoMap,
    double outputSampleRate,
    const std::atomic<bool>* cancelFlag,
    const std::atomic<bool>* secondaryCancelFlag)
{
    if (!clipConfig.sourceBuffer || clipConfig.sourceBuffer->getNumSamples() <= 0)
        return nullptr;

    const double sr = std::clamp(std::isfinite(outputSampleRate) ? outputSampleRate : 48000.0, 8000.0, 384000.0);
    const double renderBeats = computeRenderBeatsForClip(clipConfig);
    const double clipStartSec = tempoMap.beatToSeconds(clipConfig.startBeat);
    const double clipEndSec = tempoMap.beatToSeconds(clipConfig.startBeat + renderBeats);
    const double durationSec = std::clamp(clipEndSec - clipStartSec, 0.0, kMaxCacheRenderSeconds);
    const int64_t totalSamples64 = std::clamp<int64_t>(
        static_cast<int64_t>(std::llround(durationSec * sr)),
        1,
        kMaxCacheRenderSamples);
    const int totalSamples = static_cast<int>(totalSamples64);

    // Prepare dry unity-gain HQ offline ClipWarpPlayer (no clip gain or clip fades baked into cache)
    ClipWarpConfig dryCfg = clipConfig;
    dryCfg.muted = false;
    dryCfg.gainDb = 0.0f;
    dryCfg.fadeInBeats = 0.0;
    dryCfg.fadeOutBeats = 0.0;
    dryCfg.looping = false;
    dryCfg.lengthBeats = renderBeats;
    dryCfg.loopLengthBeats = renderBeats;
    dryCfg.configHash = 0; // Ensure isolated HQ player never tries to read another cache slot

    constexpr int kBlockSize = 512;
    ClipWarpPlayer hqPlayer;
    hqPlayer.prepare(sr, kBlockSize, StretchQualityMode::HighQualityOffline);
    hqPlayer.publishConfig(dryCfg);

    auto outBuffer = std::make_shared<juce::AudioBuffer<float>>(2, totalSamples);
    outBuffer->clear();

    float* dstL = outBuffer->getWritePointer(0);
    float* dstR = outBuffer->getWritePointer(1);

    int rendered = 0;
    while (rendered < totalSamples)
    {
        if ((cancelFlag && cancelFlag->load(std::memory_order_acquire))
            || (secondaryCancelFlag && secondaryCancelFlag->load(std::memory_order_acquire)))
        {
            return nullptr;
        }

        const int chunk = std::min(kBlockSize, totalSamples - rendered);
        const double blockSec = clipStartSec + static_cast<double>(rendered) / sr;
        const double blockBeat = tempoMap.secondsToBeat(blockSec);

        hqPlayer.renderBlock(dstL + rendered, dstR + rendered, chunk, blockBeat, tempoMap, false);
        rendered += chunk;
    }

    return outBuffer;
}

} // namespace sluga
