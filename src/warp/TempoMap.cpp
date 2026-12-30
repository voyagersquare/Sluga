#include "warp/TempoMap.h"

#include <algorithm>
#include <cmath>

namespace sluga
{

TempoMap::TempoMap()
{
    setConstantBpm(120.0);
}

TempoMap::TempoMap(double constantBpm)
{
    setConstantBpm(constantBpm);
}

TempoMap::TempoMap(const std::vector<TempoEvent>& events, double fallbackBpm)
{
    setFromTempoEvents(events, fallbackBpm);
}

TempoMap::TempoMap(const std::vector<TempoMapPoint>& points, double fallbackBpm)
{
    setPoints(points, fallbackBpm);
}

double TempoMap::clampBpm(double bpm) noexcept
{
    if (!std::isfinite(bpm))
        return 120.0;
    return std::clamp(bpm, kMinProjectBpm, kMaxProjectBpm);
}

void TempoMap::setConstantBpm(double bpm)
{
    rawPoints.clear();
    rawPoints.push_back({ 0.0, clampBpm(bpm), false });
    rebuildSegments();
}

void TempoMap::setFromTempoEvents(const std::vector<TempoEvent>& events, double fallbackBpm)
{
    std::vector<TempoMapPoint> pts;
    pts.reserve(events.size());
    for (const auto& e : events)
        pts.push_back({ e.beat, clampBpm(e.bpm), false });
    setPoints(pts, fallbackBpm);
}

void TempoMap::setPoints(const std::vector<TempoMapPoint>& points, double fallbackBpm)
{
    rawPoints.clear();
    const double safeFallback = clampBpm(fallbackBpm);

    std::vector<TempoMapPoint> cleaned;
    cleaned.reserve(points.size() + 1);
    for (const auto& p : points)
    {
        if (std::isfinite(p.beat) && std::isfinite(p.bpm))
            cleaned.push_back({ p.beat, clampBpm(p.bpm), p.linearRampToNext });
    }

    std::stable_sort(cleaned.begin(), cleaned.end(), [](const TempoMapPoint& a, const TempoMapPoint& b) {
        return a.beat < b.beat;
    });

    // Deduplicate points at nearly identical beat positions (keep the later one)
    for (const auto& p : cleaned)
    {
        if (!rawPoints.empty() && std::abs(p.beat - rawPoints.back().beat) < 1e-9)
            rawPoints.back() = p;
        else
            rawPoints.push_back(p);
    }

    if (rawPoints.empty())
    {
        rawPoints.push_back({ 0.0, safeFallback, false });
    }
    else if (rawPoints.front().beat > 1e-9)
    {
        rawPoints.insert(rawPoints.begin(), { 0.0, rawPoints.front().bpm, false });
    }

    rebuildSegments();
}

double TempoMap::integrateSegmentDuration(double deltaBeats, double bpm0, double bpm1, bool isRamp) noexcept
{
    if (deltaBeats <= 0.0)
        return 0.0;
    if (!isRamp || std::abs(bpm1 - bpm0) < 1e-9)
        return deltaBeats * (60.0 / bpm0);

    // Exact integral of 60 / (bpm0 + k * b) over [0, deltaBeats] where k = (bpm1 - bpm0) / deltaBeats
    return 60.0 * deltaBeats * std::log(bpm1 / bpm0) / (bpm1 - bpm0);
}

double TempoMap::invertSegmentTime(double dt, double deltaBeats, double bpm0, double bpm1, bool isRamp) noexcept
{
    if (dt <= 0.0)
        return 0.0;
    if (!isRamp || deltaBeats <= 0.0 || std::abs(bpm1 - bpm0) < 1e-9)
        return dt * (bpm0 / 60.0);

    const double k = (bpm1 - bpm0) / deltaBeats;
    const double exponent = (k * dt) / 60.0;
    const double db = (bpm0 / k) * std::expm1(exponent);
    return std::clamp(db, 0.0, deltaBeats);
}

void TempoMap::rebuildSegments()
{
    segments.clear();
    hasAnyRamp = false;

    if (rawPoints.empty())
        rawPoints.push_back({ 0.0, 120.0, false });

    segments.reserve(rawPoints.size());
    double accumSec = 0.0;
    for (size_t i = 0; i < rawPoints.size(); ++i)
    {
        Segment seg;
        seg.startBeat = rawPoints[i].beat;
        seg.startSeconds = accumSec;
        seg.startBpm = rawPoints[i].bpm;

        if (i + 1 < rawPoints.size())
        {
            seg.durationBeats = rawPoints[i + 1].beat - rawPoints[i].beat;
            seg.isRamp = rawPoints[i].linearRampToNext && std::abs(rawPoints[i + 1].bpm - rawPoints[i].bpm) >= 1e-9;
            seg.endBpm = seg.isRamp ? rawPoints[i + 1].bpm : rawPoints[i].bpm;
            seg.durationSeconds = integrateSegmentDuration(seg.durationBeats, seg.startBpm, seg.endBpm, seg.isRamp);
            accumSec += seg.durationSeconds;
            if (seg.isRamp)
                hasAnyRamp = true;
        }
        else
        {
            seg.endBpm = seg.startBpm;
            seg.durationBeats = 0.0;
            seg.durationSeconds = 0.0;
            seg.isRamp = false;
        }
        segments.push_back(seg);
    }
}

double TempoMap::bpmAtBeat(double beat) const noexcept
{
    if (segments.empty())
        return 120.0;
    if (beat <= segments.front().startBeat)
        return segments.front().startBpm;

    auto it = std::upper_bound(segments.begin(), segments.end(), beat,
                               [](double b, const Segment& s) { return b < s.startBeat; });
    const size_t idx = (it == segments.begin()) ? 0 : static_cast<size_t>(std::distance(segments.begin(), it) - 1);
    const auto& seg = segments[idx];

    if (seg.isRamp && seg.durationBeats > 1e-12)
    {
        const double frac = std::clamp((beat - seg.startBeat) / seg.durationBeats, 0.0, 1.0);
        return seg.startBpm + frac * (seg.endBpm - seg.startBpm);
    }
    return seg.startBpm;
}

double TempoMap::bpmAtSeconds(double seconds) const noexcept
{
    return bpmAtBeat(secondsToBeat(seconds));
}

double TempoMap::beatToSeconds(double beat) const noexcept
{
    if (segments.empty())
        return beat * 0.5;

    if (beat < segments.front().startBeat)
    {
        const double delta = beat - segments.front().startBeat;
        return segments.front().startSeconds + delta * (60.0 / segments.front().startBpm);
    }

    auto it = std::upper_bound(segments.begin(), segments.end(), beat,
                               [](double b, const Segment& s) { return b < s.startBeat; });
    const size_t idx = (it == segments.begin()) ? 0 : static_cast<size_t>(std::distance(segments.begin(), it) - 1);
    const auto& seg = segments[idx];

    const double localBeats = beat - seg.startBeat;
    if (!seg.isRamp || seg.durationBeats <= 1e-12)
        return seg.startSeconds + localBeats * (60.0 / seg.startBpm);

    const double localEndBpm = seg.startBpm + (localBeats / seg.durationBeats) * (seg.endBpm - seg.startBpm);
    return seg.startSeconds + integrateSegmentDuration(localBeats, seg.startBpm, localEndBpm, true);
}

double TempoMap::secondsToBeat(double seconds) const noexcept
{
    if (segments.empty())
        return seconds * 2.0;

    if (seconds < segments.front().startSeconds)
    {
        const double dt = seconds - segments.front().startSeconds;
        return segments.front().startBeat + dt * (segments.front().startBpm / 60.0);
    }

    auto it = std::upper_bound(segments.begin(), segments.end(), seconds,
                               [](double t, const Segment& s) { return t < s.startSeconds; });
    const size_t idx = (it == segments.begin()) ? 0 : static_cast<size_t>(std::distance(segments.begin(), it) - 1);
    const auto& seg = segments[idx];

    const double dt = seconds - seg.startSeconds;
    return seg.startBeat + invertSegmentTime(dt, seg.durationBeats, seg.startBpm, seg.endBpm, seg.isRamp);
}

double TempoMap::beatToSample(double beat, double sampleRate) const noexcept
{
    return beatToSeconds(beat) * sampleRate;
}

double TempoMap::sampleToBeat(double samplePos, double sampleRate) const noexcept
{
    if (sampleRate <= 0.0)
        return 0.0;
    return secondsToBeat(samplePos / sampleRate);
}

int64_t TempoMap::beatToSampleRounded(double beat, double sampleRate) const noexcept
{
    return static_cast<int64_t>(std::llround(beatToSample(beat, sampleRate)));
}

double TempoMap::averageBpmInRange(double startBeat, double endBeat) const noexcept
{
    if (endBeat <= startBeat + 1e-9)
        return bpmAtBeat(startBeat);
    const double dt = beatToSeconds(endBeat) - beatToSeconds(startBeat);
    if (dt <= 1e-12)
        return bpmAtBeat(startBeat);
    return clampBpm(((endBeat - startBeat) / dt) * 60.0);
}

} // namespace sluga
