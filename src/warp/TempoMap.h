#pragma once

#include "model/DawModel.h"
#include "warp/WarpTypes.h"

#include <cstdint>
#include <vector>

namespace sluga
{

// High-precision tempo map supporting constant, step-changed, and linearly ramped BPM automation.
// Precomputes exact cumulative timestamps in double precision so beat <-> seconds <-> sample
// conversions remain drift-free even over multi-hour playback sessions.
class TempoMap
{
public:
    TempoMap();
    explicit TempoMap(double constantBpm);
    TempoMap(const std::vector<TempoEvent>& events, double fallbackBpm = 120.0);
    explicit TempoMap(const std::vector<TempoMapPoint>& points, double fallbackBpm = 120.0);

    void setConstantBpm(double bpm);
    void setFromTempoEvents(const std::vector<TempoEvent>& events, double fallbackBpm = 120.0);
    void setPoints(const std::vector<TempoMapPoint>& points, double fallbackBpm = 120.0);

    bool isConstant() const noexcept { return segments.size() <= 1 && !hasAnyRamp; }
    size_t getNumPoints() const noexcept { return segments.size(); }
    const std::vector<TempoMapPoint>& getPoints() const noexcept { return rawPoints; }

    double bpmAtBeat(double beat) const noexcept;
    double bpmAtSeconds(double seconds) const noexcept;

    double beatToSeconds(double beat) const noexcept;
    double secondsToBeat(double seconds) const noexcept;

    double beatToSample(double beat, double sampleRate) const noexcept;
    double sampleToBeat(double samplePos, double sampleRate) const noexcept;
    int64_t beatToSampleRounded(double beat, double sampleRate) const noexcept;

    // Average BPM across [startBeat, endBeat]
    double averageBpmInRange(double startBeat, double endBeat) const noexcept;

private:
    struct Segment
    {
        double startBeat = 0.0;
        double startSeconds = 0.0;
        double startBpm = 120.0;
        double endBpm = 120.0;
        double durationBeats = 0.0;   // 0 for the final unbounded segment
        double durationSeconds = 0.0; // 0 for the final unbounded segment
        bool isRamp = false;
    };

    void rebuildSegments();
    static double clampBpm(double bpm) noexcept;
    static double integrateSegmentDuration(double deltaBeats, double bpm0, double bpm1, bool isRamp) noexcept;
    static double invertSegmentTime(double dt, double deltaBeats, double bpm0, double bpm1, bool isRamp) noexcept;

    std::vector<TempoMapPoint> rawPoints;
    std::vector<Segment> segments;
    bool hasAnyRamp = false;
};

} // namespace sluga
