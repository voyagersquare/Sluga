#include "warp/WarpMap.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sluga
{

namespace
{
inline double clampSafeBpm(double bpm) noexcept
{
    if (!std::isfinite(bpm) || bpm <= 0.0)
        return 120.0;
    return std::clamp(bpm, kMinProjectBpm, kMaxProjectBpm);
}

inline double clampSafeSampleRate(double sr) noexcept
{
    if (!std::isfinite(sr) || sr <= 0.0)
        return 48000.0;
    return std::clamp(sr, 8000.0, 384000.0);
}

inline uint64_t fnvMixBytes(uint64_t h, const void* ptr, size_t len) noexcept
{
    const auto* bytes = static_cast<const uint8_t*>(ptr);
    for (size_t i = 0; i < len; ++i)
    {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 1099511628211ull;
    }
    return h;
}
} // namespace

WarpMap::WarpMap()
{
    initializeLinear(48000 * 2, 48000.0, 120.0, 0.0, false);
}

WarpMap::WarpMap(int64_t totalSamples, double sr, double bpm)
{
    initializeLinear(totalSamples, sr, bpm, 0.0, false);
}

void WarpMap::initializeLinear(int64_t totalSamples,
                               double sr,
                               double bpm,
                               double startBeatOffset,
                               bool lockBounds)
{
    sourceSampleRate = clampSafeSampleRate(sr);
    nominalBpm = clampSafeBpm(bpm);
    totalSourceSamples = std::max<int64_t>(0, totalSamples);
    boundsLocked = lockBounds;

    markers.clear();
    const double startBeat = std::isfinite(startBeatOffset) ? startBeatOffset : 0.0;
    markers.push_back({ 0, startBeat, boundsLocked });

    if (totalSourceSamples >= kMinSampleSeparation)
    {
        const double totalBeats = (static_cast<double>(totalSourceSamples) / sourceSampleRate) * (nominalBpm / 60.0);
        const double endBeat = startBeat + std::max(kMinBeatSeparation, totalBeats);
        markers.push_back({ totalSourceSamples, endBeat, boundsLocked });
    }

    clearHistory();
}

bool WarpMap::setMarkers(const std::vector<WarpMarker>& newMarkers,
                         double sr,
                         double bpm,
                         bool pushUndo)
{
    if (newMarkers.empty())
        return false;

    std::vector<WarpMarker> sorted = newMarkers;
    for (const auto& m : sorted)
    {
        if (!std::isfinite(m.beatPosition) || m.sourceSample < 0)
            return false;
    }

    std::sort(sorted.begin(), sorted.end(), [](const WarpMarker& a, const WarpMarker& b) {
        if (a.sourceSample != b.sourceSample)
            return a.sourceSample < b.sourceSample;
        return a.beatPosition < b.beatPosition;
    });

    // Enforce strict monotonicity in both sourceSample and beatPosition
    for (size_t i = 1; i < sorted.size(); ++i)
    {
        if (sorted[i].sourceSample <= sorted[i - 1].sourceSample)
            return false;
        if (sorted[i].beatPosition <= sorted[i - 1].beatPosition + 1e-12)
            return false;
    }

    if (pushUndo)
        pushUndoSnapshot();

    sourceSampleRate = clampSafeSampleRate(sr);
    nominalBpm = clampSafeBpm(bpm);
    markers = std::move(sorted);
    if (!markers.empty())
        totalSourceSamples = std::max(totalSourceSamples, markers.back().sourceSample);
    applyBoundsLockFlags();
    return true;
}

void WarpMap::setBoundsLocked(bool locked, bool pushUndo)
{
    if (boundsLocked == locked)
        return;
    if (pushUndo)
        pushUndoSnapshot();
    boundsLocked = locked;
    applyBoundsLockFlags();
}

void WarpMap::applyBoundsLockFlags() noexcept
{
    if (markers.empty())
        return;
    markers.front().locked = boundsLocked;
    if (markers.size() > 1)
        markers.back().locked = boundsLocked;
}

bool WarpMap::isMarkerLocked(size_t index) const noexcept
{
    if (index >= markers.size())
        return true;
    if (boundsLocked && (index == 0 || index + 1 == markers.size()))
        return true;
    return markers[index].locked;
}

bool WarpMap::isValid() const noexcept
{
    if (markers.empty())
        return false;
    if (!std::isfinite(sourceSampleRate) || sourceSampleRate <= 0.0)
        return false;
    if (!std::isfinite(nominalBpm) || nominalBpm <= 0.0)
        return false;

    for (size_t i = 0; i < markers.size(); ++i)
    {
        if (!std::isfinite(markers[i].beatPosition) || markers[i].sourceSample < 0)
            return false;
        if (i > 0)
        {
            if (markers[i].sourceSample <= markers[i - 1].sourceSample)
                return false;
            if (markers[i].beatPosition <= markers[i - 1].beatPosition)
                return false;
        }
    }
    return true;
}

double WarpMap::nominalSamplesPerBeat() const noexcept
{
    return (60.0 / nominalBpm) * sourceSampleRate;
}

double WarpMap::segmentSlopeBeatsPerSample(size_t leftIndex) const noexcept
{
    if (markers.size() < 2 || leftIndex + 1 >= markers.size())
        return 1.0 / nominalSamplesPerBeat();

    const double ds = static_cast<double>(markers[leftIndex + 1].sourceSample - markers[leftIndex].sourceSample);
    const double db = markers[leftIndex + 1].beatPosition - markers[leftIndex].beatPosition;
    if (ds <= 0.0 || db <= 0.0)
        return 1.0 / nominalSamplesPerBeat();
    return db / ds;
}

double WarpMap::sourceToBeat(double sourceSample) const noexcept
{
    if (!std::isfinite(sourceSample))
        return markers.empty() ? 0.0 : markers.front().beatPosition;

    if (markers.empty())
        return sourceSample / nominalSamplesPerBeat();

    if (markers.size() == 1)
    {
        const double ds = sourceSample - static_cast<double>(markers[0].sourceSample);
        return markers[0].beatPosition + ds / nominalSamplesPerBeat();
    }

    if (sourceSample <= static_cast<double>(markers.front().sourceSample))
    {
        const double ds = sourceSample - static_cast<double>(markers.front().sourceSample);
        return markers.front().beatPosition + ds * segmentSlopeBeatsPerSample(0);
    }

    if (sourceSample >= static_cast<double>(markers.back().sourceSample))
    {
        const double ds = sourceSample - static_cast<double>(markers.back().sourceSample);
        return markers.back().beatPosition + ds * segmentSlopeBeatsPerSample(markers.size() - 2);
    }

    auto it = std::upper_bound(markers.begin(), markers.end(), sourceSample,
                               [](double s, const WarpMarker& m) { return s < static_cast<double>(m.sourceSample); });
    const size_t idx = (it == markers.begin()) ? 0 : static_cast<size_t>(std::distance(markers.begin(), it) - 1);

    const double s0 = static_cast<double>(markers[idx].sourceSample);
    const double s1 = static_cast<double>(markers[idx + 1].sourceSample);
    const double b0 = markers[idx].beatPosition;
    const double b1 = markers[idx + 1].beatPosition;
    const double denom = s1 - s0;
    if (denom <= 0.0)
        return b0;
    const double t = (sourceSample - s0) / denom;
    return b0 + t * (b1 - b0);
}

double WarpMap::beatToSource(double beatPosition) const noexcept
{
    if (!std::isfinite(beatPosition))
        return markers.empty() ? 0.0 : static_cast<double>(markers.front().sourceSample);

    if (markers.empty())
        return beatPosition * nominalSamplesPerBeat();

    if (markers.size() == 1)
    {
        const double db = beatPosition - markers[0].beatPosition;
        return static_cast<double>(markers[0].sourceSample) + db * nominalSamplesPerBeat();
    }

    if (beatPosition <= markers.front().beatPosition)
    {
        const double db = beatPosition - markers.front().beatPosition;
        return static_cast<double>(markers.front().sourceSample) + db / segmentSlopeBeatsPerSample(0);
    }

    if (beatPosition >= markers.back().beatPosition)
    {
        const double db = beatPosition - markers.back().beatPosition;
        return static_cast<double>(markers.back().sourceSample) + db / segmentSlopeBeatsPerSample(markers.size() - 2);
    }

    auto it = std::upper_bound(markers.begin(), markers.end(), beatPosition,
                               [](double b, const WarpMarker& m) { return b < m.beatPosition; });
    const size_t idx = (it == markers.begin()) ? 0 : static_cast<size_t>(std::distance(markers.begin(), it) - 1);

    const double s0 = static_cast<double>(markers[idx].sourceSample);
    const double s1 = static_cast<double>(markers[idx + 1].sourceSample);
    const double b0 = markers[idx].beatPosition;
    const double b1 = markers[idx + 1].beatPosition;
    const double denom = b1 - b0;
    if (denom <= 0.0)
        return s0;
    const double t = (beatPosition - b0) / denom;
    return s0 + t * (s1 - s0);
}

int64_t WarpMap::beatToSourceRounded(double beatPosition) const noexcept
{
    const double s = beatToSource(beatPosition);
    if (!std::isfinite(s))
        return 0;
    const double clamped = std::clamp(s, -4.0e15, 4.0e15);
    return static_cast<int64_t>(std::llround(clamped));
}

double WarpMap::localSourceBpmAtSource(double sourceSample) const noexcept
{
    if (markers.size() < 2 || !std::isfinite(sourceSample))
        return nominalBpm;

    size_t idx = 0;
    if (sourceSample <= static_cast<double>(markers.front().sourceSample))
    {
        idx = 0;
    }
    else if (sourceSample >= static_cast<double>(markers.back().sourceSample))
    {
        idx = markers.size() - 2;
    }
    else
    {
        auto it = std::upper_bound(markers.begin(), markers.end(), sourceSample,
                                   [](double s, const WarpMarker& m) { return s < static_cast<double>(m.sourceSample); });
        idx = (it == markers.begin()) ? 0 : static_cast<size_t>(std::distance(markers.begin(), it) - 1);
    }

    const double slopeBeatsPerSample = segmentSlopeBeatsPerSample(idx);
    const double bpm = slopeBeatsPerSample * sourceSampleRate * 60.0;
    return std::isfinite(bpm) && bpm > 0.0 ? bpm : nominalBpm;
}

double WarpMap::localTimeRatioAtSource(double sourceSample, double targetProjectBpm) const noexcept
{
    const double safeTargetBpm = clampSafeBpm(targetProjectBpm);
    const double srcBpm = localSourceBpmAtSource(sourceSample);
    // timeRatio = outputDuration / inputDuration
    // Example: source 120 BPM played at target 60 BPM -> 120 / 60 = 2.0 (output is 2x longer).
    return srcBpm / safeTargetBpm;
}

double WarpMap::localSampleRatioAtSource(double sourceSample,
                                         double targetProjectBpm,
                                         double outputSampleRate) const noexcept
{
    const double safeOutSr = clampSafeSampleRate(outputSampleRate);
    return localTimeRatioAtSource(sourceSample, targetProjectBpm) * (safeOutSr / sourceSampleRate);
}

std::optional<size_t> WarpMap::addMarkerAtSource(int64_t sourceSample, bool pushUndo)
{
    if (sourceSample < 0)
        return std::nullopt;

    const double beat = sourceToBeat(static_cast<double>(sourceSample));
    return addMarker(sourceSample, beat, pushUndo);
}

std::optional<size_t> WarpMap::ensureMarkerAtSource(int64_t sourceSample, int64_t mergeToleranceSamples, bool pushUndo)
{
    if (sourceSample < 0)
        return std::nullopt;

    const int64_t tol = std::max<int64_t>(0, mergeToleranceSamples);
    if (auto existing = findNearestMarkerBySource(sourceSample, tol))
        return existing;

    return addMarkerAtSource(sourceSample, pushUndo);
}

std::optional<size_t> WarpMap::addMarker(int64_t sourceSample, double beatPosition, bool pushUndo)
{
    if (sourceSample < 0 || !std::isfinite(beatPosition))
        return std::nullopt;

    auto it = std::lower_bound(markers.begin(), markers.end(), sourceSample,
                               [](const WarpMarker& m, int64_t s) { return m.sourceSample < s; });

    // Reject duplicate sourceSample
    if (it != markers.end() && it->sourceSample == sourceSample)
        return std::nullopt;

    // Validate strict beat monotonicity relative to left and right neighbors
    if (it != markers.begin())
    {
        const auto& prev = *(it - 1);
        if (beatPosition <= prev.beatPosition + kMinBeatSeparation)
            return std::nullopt;
    }
    if (it != markers.end())
    {
        const auto& next = *it;
        if (beatPosition >= next.beatPosition - kMinBeatSeparation)
            return std::nullopt;
    }

    if (pushUndo)
        pushUndoSnapshot();

    const size_t insertIdx = static_cast<size_t>(std::distance(markers.begin(), it));
    markers.insert(it, { sourceSample, beatPosition, false });
    if (sourceSample > totalSourceSamples)
        totalSourceSamples = sourceSample;
    applyBoundsLockFlags();
    return insertIdx;
}

bool WarpMap::moveMarkerBeat(size_t index, double newBeatPosition, double gridSnapBeats, bool pushUndo)
{
    if (index >= markers.size() || !std::isfinite(newBeatPosition))
        return false;
    if (isMarkerLocked(index))
        return false;

    double targetBeat = (gridSnapBeats > 0.0) ? snapBeatToGrid(newBeatPosition, gridSnapBeats) : newBeatPosition;

    if (index > 0)
        targetBeat = std::max(targetBeat, markers[index - 1].beatPosition + kMinBeatSeparation);
    if (index + 1 < markers.size())
        targetBeat = std::min(targetBeat, markers[index + 1].beatPosition - kMinBeatSeparation);

    // Ensure strict separation still holds if neighbors were extremely close
    if (index > 0 && targetBeat <= markers[index - 1].beatPosition)
        return false;
    if (index + 1 < markers.size() && targetBeat >= markers[index + 1].beatPosition)
        return false;

    if (std::abs(targetBeat - markers[index].beatPosition) < 1e-12)
        return false;

    if (pushUndo)
        pushUndoSnapshot();

    markers[index].beatPosition = targetBeat;
    return true;
}

bool WarpMap::moveMarkerSource(size_t index, int64_t newSourceSample, bool pushUndo)
{
    if (index >= markers.size())
        return false;
    if (isMarkerLocked(index))
        return false;

    int64_t minSample = 0;
    if (index > 0)
        minSample = markers[index - 1].sourceSample + kMinSampleSeparation;

    int64_t maxSample = (totalSourceSamples > 0) ? totalSourceSamples : std::max<int64_t>(newSourceSample, minSample);
    if (index + 1 < markers.size())
        maxSample = markers[index + 1].sourceSample - kMinSampleSeparation;

    if (minSample > maxSample)
        return false;

    const int64_t clamped = std::clamp(newSourceSample, minSample, maxSample);
    if (clamped == markers[index].sourceSample)
        return false;

    if (pushUndo)
        pushUndoSnapshot();

    markers[index].sourceSample = clamped;
    return true;
}

bool WarpMap::resetMarkerBeatToLinear(size_t index, bool pushUndo)
{
    if (index == 0 || index + 1 >= markers.size() || isMarkerLocked(index))
        return false;

    const auto& prev = markers[index - 1];
    const auto& next = markers[index + 1];
    const double ds = static_cast<double>(next.sourceSample - prev.sourceSample);
    if (ds <= 0.0)
        return false;

    const double frac = static_cast<double>(markers[index].sourceSample - prev.sourceSample) / ds;
    const double linearBeat = prev.beatPosition + frac * (next.beatPosition - prev.beatPosition);
    return moveMarkerBeat(index, linearBeat, 0.0, pushUndo);
}

bool WarpMap::removeMarker(size_t index, bool pushUndo)
{
    if (index >= markers.size())
        return false;
    if (isMarkerLocked(index))
        return false;

    const size_t minRequired = boundsLocked ? 2 : 1;
    if (markers.size() <= minRequired)
        return false;

    if (pushUndo)
        pushUndoSnapshot();

    markers.erase(markers.begin() + static_cast<std::ptrdiff_t>(index));
    applyBoundsLockFlags();
    return true;
}

std::optional<size_t> WarpMap::findNearestMarkerByBeat(double beatPosition, double maxDistanceBeats) const noexcept
{
    if (markers.empty())
        return std::nullopt;

    size_t bestIdx = 0;
    double bestDist = std::abs(markers[0].beatPosition - beatPosition);
    for (size_t i = 1; i < markers.size(); ++i)
    {
        const double d = std::abs(markers[i].beatPosition - beatPosition);
        if (d < bestDist)
        {
            bestDist = d;
            bestIdx = i;
        }
    }
    return (bestDist <= maxDistanceBeats) ? std::optional<size_t>(bestIdx) : std::nullopt;
}

std::optional<size_t> WarpMap::findNearestMarkerBySource(int64_t sourceSample, int64_t maxDistanceSamples) const noexcept
{
    if (markers.empty())
        return std::nullopt;

    size_t bestIdx = 0;
    int64_t bestDist = std::abs(markers[0].sourceSample - sourceSample);
    for (size_t i = 1; i < markers.size(); ++i)
    {
        const int64_t d = std::abs(markers[i].sourceSample - sourceSample);
        if (d < bestDist)
        {
            bestDist = d;
            bestIdx = i;
        }
    }
    return (bestDist <= maxDistanceSamples) ? std::optional<size_t>(bestIdx) : std::nullopt;
}

bool WarpMap::warpFromHere(size_t markerIndex, double newBpm, bool pushUndo)
{
    if (markerIndex >= markers.size())
        return false;

    const double safeBpm = clampSafeBpm(newBpm);
    if (pushUndo)
        pushUndoSnapshot();

    const int64_t anchorSample = markers[markerIndex].sourceSample;
    const double anchorBeat = markers[markerIndex].beatPosition;
    const double beatsPerSample = (safeBpm / 60.0) / sourceSampleRate;

    // Keep markers [0..markerIndex] untouched, remove intermediate tail warp markers,
    // and place an end marker at totalSourceSamples using newBpm.
    markers.resize(markerIndex + 1);
    nominalBpm = safeBpm;

    if (totalSourceSamples > anchorSample)
    {
        const double tailBeats = static_cast<double>(totalSourceSamples - anchorSample) * beatsPerSample;
        markers.push_back({ totalSourceSamples, anchorBeat + std::max(kMinBeatSeparation, tailBeats), boundsLocked });
    }
    applyBoundsLockFlags();
    return true;
}

bool WarpMap::set111Here(size_t markerIndex, bool pushUndo)
{
    if (markerIndex >= markers.size())
        return false;

    const double shift = markers[markerIndex].beatPosition;
    if (std::abs(shift) < 1e-12)
        return false;

    if (pushUndo)
        pushUndoSnapshot();

    for (auto& m : markers)
        m.beatPosition -= shift;

    return true;
}

bool WarpMap::halveBpm(bool pushUndo)
{
    if (markers.empty())
        return false;

    const double nextNominal = nominalBpm * 0.5;
    if (nextNominal < kMinProjectBpm * 0.5)
        return false;

    if (pushUndo)
        pushUndoSnapshot();

    const double anchorBeat = markers.front().beatPosition;
    for (size_t i = 1; i < markers.size(); ++i)
    {
        const double scaled = anchorBeat + (markers[i].beatPosition - anchorBeat) * 0.5;
        markers[i].beatPosition = std::max(markers[i - 1].beatPosition + kMinBeatSeparation, scaled);
    }
    nominalBpm = clampSafeBpm(nextNominal);
    return true;
}

bool WarpMap::doubleBpm(bool pushUndo)
{
    if (markers.empty())
        return false;

    const double nextNominal = nominalBpm * 2.0;
    if (nextNominal > kMaxProjectBpm * 2.0)
        return false;

    if (pushUndo)
        pushUndoSnapshot();

    const double anchorBeat = markers.front().beatPosition;
    for (size_t i = 1; i < markers.size(); ++i)
        markers[i].beatPosition = anchorBeat + (markers[i].beatPosition - anchorBeat) * 2.0;

    nominalBpm = clampSafeBpm(nextNominal);
    return true;
}

void WarpMap::resetWarp(int64_t totalSamples, double sr, double originalBpm, bool pushUndo)
{
    if (pushUndo)
        pushUndoSnapshot();

    const bool keepLocked = boundsLocked;
    sourceSampleRate = clampSafeSampleRate(sr);
    nominalBpm = clampSafeBpm(originalBpm);
    totalSourceSamples = std::max<int64_t>(0, totalSamples);
    boundsLocked = keepLocked;

    markers.clear();
    markers.push_back({ 0, 0.0, boundsLocked });
    if (totalSourceSamples >= kMinSampleSeparation)
    {
        const double totalBeats = (static_cast<double>(totalSourceSamples) / sourceSampleRate) * (nominalBpm / 60.0);
        markers.push_back({ totalSourceSamples, std::max(kMinBeatSeparation, totalBeats), boundsLocked });
    }
    applyBoundsLockFlags();
}

WarpMap::Snapshot WarpMap::captureSnapshot() const
{
    return { markers, sourceSampleRate, nominalBpm, totalSourceSamples, boundsLocked };
}

void WarpMap::restoreSnapshot(const Snapshot& snap)
{
    markers = snap.markers;
    sourceSampleRate = snap.sourceSampleRate;
    nominalBpm = snap.nominalBpm;
    totalSourceSamples = snap.totalSourceSamples;
    boundsLocked = snap.boundsLocked;
}

void WarpMap::pushUndoSnapshot()
{
    undoStack.push_back(captureSnapshot());
    if (undoStack.size() > kMaxUndoHistory)
        undoStack.erase(undoStack.begin());
    redoStack.clear();
}

void WarpMap::beginDragEdit()
{
    pushUndoSnapshot();
}

void WarpMap::clearHistory()
{
    undoStack.clear();
    redoStack.clear();
}

bool WarpMap::undo()
{
    if (undoStack.empty())
        return false;
    redoStack.push_back(captureSnapshot());
    restoreSnapshot(undoStack.back());
    undoStack.pop_back();
    return true;
}

bool WarpMap::redo()
{
    if (redoStack.empty())
        return false;
    undoStack.push_back(captureSnapshot());
    restoreSnapshot(redoStack.back());
    redoStack.pop_back();
    return true;
}

double WarpMap::snapBeatToGrid(double beat, double gridBeats, float swingPercent) noexcept
{
    if (!std::isfinite(beat) || !std::isfinite(gridBeats) || gridBeats <= 1e-9)
        return beat;

    const double clampedSwing = std::clamp(static_cast<double>(swingPercent), 0.0, 100.0) / 100.0;
    if (clampedSwing <= 1e-6)
        return std::round(beat / gridBeats) * gridBeats;

    // Pair grid slots into (even, odd): odd subdivisions shift late by up to 1/3 of a grid pair (triplet feel at 100%).
    const double pairLen = gridBeats * 2.0;
    const double pairIndex = std::floor(beat / pairLen);
    const double pairBase = pairIndex * pairLen;
    const double swingOffset = gridBeats + clampedSwing * (gridBeats / 3.0);

    const double cand0 = pairBase;
    const double cand1 = pairBase + swingOffset;
    const double cand2 = pairBase + pairLen;

    const double d0 = std::abs(beat - cand0);
    const double d1 = std::abs(beat - cand1);
    const double d2 = std::abs(beat - cand2);

    if (d0 <= d1 && d0 <= d2)
        return cand0;
    if (d1 <= d2)
        return cand1;
    return cand2;
}

uint64_t WarpMap::computeContentHash() const noexcept
{
    uint64_t h = 14695981039346656037ull;
    h = fnvMixBytes(h, &sourceSampleRate, sizeof(sourceSampleRate));
    h = fnvMixBytes(h, &nominalBpm, sizeof(nominalBpm));
    h = fnvMixBytes(h, &totalSourceSamples, sizeof(totalSourceSamples));
    const uint8_t lockedByte = boundsLocked ? 1 : 0;
    h = fnvMixBytes(h, &lockedByte, sizeof(lockedByte));
    for (const auto& m : markers)
    {
        h = fnvMixBytes(h, &m.sourceSample, sizeof(m.sourceSample));
        h = fnvMixBytes(h, &m.beatPosition, sizeof(m.beatPosition));
    }
    return h;
}

} // namespace sluga
