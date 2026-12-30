#pragma once

#include "warp/WarpTypes.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace sluga
{

// Maps source audio sample positions (int64_t) to musical beat positions (double) via a
// sorted list of WarpMarkers that is strictly increasing in BOTH sourceSample and beatPosition.
// Uses double / int64_t precision throughout with linear interpolation between adjacent markers.
class WarpMap
{
public:
    static constexpr double kMinBeatSeparation = 1e-6;
    static constexpr int64_t kMinSampleSeparation = 1;
    static constexpr size_t kMaxUndoHistory = 128;

    WarpMap();
    WarpMap(int64_t totalSourceSamples, double sourceSampleRate, double nominalBpm = 120.0);

    // Initialization & full reset
    void initializeLinear(int64_t totalSourceSamples,
                          double sourceSampleRate,
                          double nominalBpm = 120.0,
                          double startBeatOffset = 0.0,
                          bool lockBounds = false);

    // Replaces all markers after validating & enforcing strict monotonicity in both dimensions.
    // Returns false if input cannot form a valid strictly monotonic sequence.
    bool setMarkers(const std::vector<WarpMarker>& newMarkers,
                    double sourceSampleRate,
                    double nominalBpm,
                    bool pushUndo = true);

    // Queries
    size_t size() const noexcept { return markers.size(); }
    bool empty() const noexcept { return markers.empty(); }
    const std::vector<WarpMarker>& getMarkers() const noexcept { return markers; }
    const WarpMarker& operator[](size_t index) const noexcept { return markers[index]; }

    double getSourceSampleRate() const noexcept { return sourceSampleRate; }
    double getNominalBpm() const noexcept { return nominalBpm; }
    int64_t getTotalSourceSamples() const noexcept { return totalSourceSamples; }

    void setBoundsLocked(bool locked, bool pushUndo = true);
    bool areBoundsLocked() const noexcept { return boundsLocked; }

    // Checks structural invariants (sorted, strictly increasing in sourceSample & beatPosition, finite).
    bool isValid() const noexcept;

    // Core bidirectional piecewise-linear mapping (double / int64 precision)
    double sourceToBeat(double sourceSample) const noexcept;
    double beatToSource(double beatPosition) const noexcept;
    int64_t beatToSourceRounded(double beatPosition) const noexcept;

    // Local tempo & stretch ratio at a given source sample position.
    // Definition: timeRatio = outputDuration / inputDuration (e.g. 2.0 = twice as long/slower).
    double localSourceBpmAtSource(double sourceSample) const noexcept;
    double localTimeRatioAtSource(double sourceSample, double targetProjectBpm) const noexcept;
    double localSampleRatioAtSource(double sourceSample, double targetProjectBpm, double outputSampleRate) const noexcept;

    // Marker editing operations (moving a single marker only alters the two adjacent segments)
    // Adds a marker at sourceSample using its current interpolated beatPosition (e.g. promoting a transient).
    std::optional<size_t> addMarkerAtSource(int64_t sourceSample, bool pushUndo = true);
    // Returns an existing marker within mergeToleranceSamples, or inserts a new marker at sourceSample.
    std::optional<size_t> ensureMarkerAtSource(int64_t sourceSample, int64_t mergeToleranceSamples, bool pushUndo = true);
    // Adds an explicit (sourceSample, beatPosition) pair if strictly monotonic relative to neighbors.
    std::optional<size_t> addMarker(int64_t sourceSample, double beatPosition, bool pushUndo = true);

    // Moves marker's beatPosition (clamped strictly between previous and next marker beats).
    // Only the segments [index-1, index] and [index, index+1] change.
    bool moveMarkerBeat(size_t index, double newBeatPosition, double gridSnapBeats = 0.0, bool pushUndo = true);

    // Slides the underlying waveform under a fixed beat marker (modifier-drag workflow).
    // Clamped strictly between previous and next marker sourceSample.
    bool moveMarkerSource(size_t index, int64_t newSourceSample, bool pushUndo = true);

    // Resets an interior unlocked marker's beat position to linear interpolation between its immediate neighbors.
    bool resetMarkerBeatToLinear(size_t index, bool pushUndo = true);

    // Removes marker at index (respects locked bounds and keeps >= 1 marker, or >= 2 when locked).
    bool removeMarker(size_t index, bool pushUndo = true);

    // Finds closest marker index within tolerance, or std::nullopt.
    std::optional<size_t> findNearestMarkerByBeat(double beatPosition, double maxDistanceBeats) const noexcept;
    std::optional<size_t> findNearestMarkerBySource(int64_t sourceSample, int64_t maxDistanceSamples) const noexcept;

    // Musical Warp Commands (Section 4)
    // Keeps markers [0..markerIndex] intact and rebuilds beats after markerIndex at newBpm.
    bool warpFromHere(size_t markerIndex, double newBpm, bool pushUndo = true);
    // Shifts all beats so markers[markerIndex] lies at beat 0.0 (bar 1.1.1).
    bool set111Here(size_t markerIndex, bool pushUndo = true);
    // Halves source BPM (beat spans halve relative to marker 0 -> clip plays 2x faster).
    bool halveBpm(bool pushUndo = true);
    // Doubles source BPM (beat spans double relative to marker 0 -> clip plays 2x slower).
    bool doubleBpm(bool pushUndo = true);
    // Resets back to linear warp with clip start/end markers.
    void resetWarp(int64_t totalSourceSamples, double sourceSampleRate, double originalBpm, bool pushUndo = true);

    // Undo / Redo for interactive WarpEditor workflows
    void beginDragEdit(); // Captures one snapshot before continuous mouse-drag edits
    void clearHistory();
    bool canUndo() const noexcept { return !undoStack.empty(); }
    bool canRedo() const noexcept { return !redoStack.empty(); }
    bool undo();
    bool redo();

    // Grid snapping utility (supports straight divisions, triplets, and swing 0..100%)
    static double snapBeatToGrid(double beat, double gridBeats, float swingPercent = 0.0f) noexcept;

    // Deterministic 64-bit FNV-1a hash of the WarpMap state for StretchCache keys
    uint64_t computeContentHash() const noexcept;

private:
    struct Snapshot
    {
        std::vector<WarpMarker> markers;
        double sourceSampleRate = 48000.0;
        double nominalBpm = 120.0;
        int64_t totalSourceSamples = 0;
        bool boundsLocked = false;
    };

    Snapshot captureSnapshot() const;
    void restoreSnapshot(const Snapshot& snap);
    void pushUndoSnapshot();
    void applyBoundsLockFlags() noexcept;
    bool isMarkerLocked(size_t index) const noexcept;
    double nominalSamplesPerBeat() const noexcept;
    double segmentSlopeBeatsPerSample(size_t leftIndex) const noexcept;

    std::vector<WarpMarker> markers;
    double sourceSampleRate = 48000.0;
    double nominalBpm = 120.0;
    int64_t totalSourceSamples = 0;
    bool boundsLocked = false;

    std::vector<Snapshot> undoStack;
    std::vector<Snapshot> redoStack;
};

} // namespace sluga
