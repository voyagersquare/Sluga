#include "warp/AudioQuantizer.h"

#include <algorithm>
#include <cmath>

namespace sluga
{

QuantizeResult AudioQuantizer::quantizeWarpMap(WarpMap& map,
                                               const std::vector<TransientCandidate>& transients,
                                               const QuantizeOptions& options,
                                               bool pushUndo)
{
    QuantizeResult result;
    if (map.empty() || options.gridBeats <= 1e-6)
        return result;

    const double strength = std::clamp(static_cast<double>(options.strengthPercent) / 100.0, 0.0, 1.0);
    if (strength <= 1e-6)
        return result;

    const double sr = map.getSourceSampleRate();
    const double nominalBpm = map.getNominalBpm();
    const bool boundsLocked = map.areBoundsLocked() && options.respectLockedBounds;
    const int64_t totalSamples = map.getTotalSourceSamples();

    // Work on a copy of markers so the entire quantize operation commits as one atomic undo step
    std::vector<WarpMarker> working = map.getMarkers();
    if (working.empty())
        return result;

    // 1. Promote prominent transients into working markers if no existing marker is within 18 ms
    const int64_t mergeRadiusSamples = std::max<int64_t>(16, static_cast<int64_t>(std::llround(sr * 0.018)));
    const int64_t minSample = working.front().sourceSample + mergeRadiusSamples;
    const int64_t maxSample = (working.size() >= 2)
        ? (working.back().sourceSample - mergeRadiusSamples)
        : (totalSamples - mergeRadiusSamples);

    for (const auto& tr : transients)
    {
        if (tr.samplePosition <= minSample || tr.samplePosition >= maxSample)
            continue;

        bool nearExisting = false;
        for (const auto& m : working)
        {
            if (std::abs(m.sourceSample - tr.samplePosition) <= mergeRadiusSamples)
            {
                nearExisting = true;
                break;
            }
        }
        if (nearExisting)
            continue;

        WarpMarker promoted;
        promoted.sourceSample = tr.samplePosition;
        promoted.beatPosition = map.sourceToBeat(static_cast<double>(tr.samplePosition));
        promoted.locked = false;
        working.push_back(promoted);
        ++result.markersAdded;
    }

    std::sort(working.begin(), working.end(), [](const WarpMarker& a, const WarpMarker& b) {
        return a.sourceSample < b.sourceSample;
    });

    // Deduplicate any coincident source samples or non-monotonic beat positions before quantizing
    std::vector<WarpMarker> clean;
    clean.reserve(working.size());
    for (const auto& m : working)
    {
        if (clean.empty()
            || (m.sourceSample > clean.back().sourceSample + WarpMap::kMinSampleSeparation
                && m.beatPosition > clean.back().beatPosition + WarpMap::kMinBeatSeparation))
        {
            clean.push_back(m);
        }
    }
    if (clean.empty())
        return result;

    // 2. Compute snapped target beats for each unlocked marker
    std::vector<double> targetBeats(clean.size());
    for (size_t i = 0; i < clean.size(); ++i)
    {
        const bool isBound = (i == 0 || i + 1 == clean.size());
        if (clean[i].locked || (boundsLocked && isBound))
        {
            targetBeats[i] = clean[i].beatPosition;
            continue;
        }

        const double origBeat = clean[i].beatPosition;
        const double snapped = WarpMap::snapBeatToGrid(origBeat, options.gridBeats, options.swingPercent);
        targetBeats[i] = origBeat + strength * (snapped - origBeat);
    }

    // 3. Enforce strict monotonicity & realistic local stretch ratios [0.25x..4.0x]
    //    If two transients snap to the exact same grid slot, keep the earlier one and drop/relax
    //    the colliding promoted transient so no degenerate segment is created.
    std::vector<WarpMarker> finalMarkers;
    finalMarkers.reserve(clean.size());
    double totalShift = 0.0;

    for (size_t i = 0; i < clean.size(); ++i)
    {
        WarpMarker m = clean[i];
        const bool isBound = (i == 0 || i + 1 == clean.size());
        const bool fixed = m.locked || (boundsLocked && isBound);

        double desiredBeat = targetBeats[i];

        if (!finalMarkers.empty())
        {
            const double minBeat = finalMarkers.back().beatPosition + std::max(WarpMap::kMinBeatSeparation, options.gridBeats * 0.08);
            if (desiredBeat <= minBeat)
            {
                if (fixed)
                {
                    // Never drop a locked end bound; backtrack previous unlocked markers slightly if needed
                    while (finalMarkers.size() > 1 && !finalMarkers.back().locked
                           && finalMarkers.back().beatPosition >= desiredBeat - WarpMap::kMinBeatSeparation)
                    {
                        finalMarkers.pop_back();
                    }
                }
                else
                {
                    // Skip redundant transient that collapsed onto the previous quantized grid slot
                    continue;
                }
            }
        }

        // Also respect upcoming locked end bound if present
        if (!fixed && boundsLocked && clean.size() >= 2)
        {
            const double maxAllowedBeat = targetBeats.back() - std::max(WarpMap::kMinBeatSeparation, options.gridBeats * 0.08);
            if (desiredBeat >= maxAllowedBeat)
                continue;
        }

        const double shift = std::abs(desiredBeat - m.beatPosition);
        if (!fixed && shift > 1e-6)
        {
            ++result.markersQuantized;
            totalShift += shift;
        }

        m.beatPosition = desiredBeat;
        finalMarkers.push_back(m);
    }

    if (finalMarkers.size() >= 1 && map.setMarkers(finalMarkers, sr, nominalBpm, pushUndo))
    {
        if (result.markersQuantized > 0)
            result.averageShiftBeats = totalShift / static_cast<double>(result.markersQuantized);
    }
    else
    {
        result.markersQuantized = 0;
        result.markersAdded = 0;
        result.averageShiftBeats = 0.0;
    }

    return result;
}

AnalysisSummary AudioQuantizer::analyzeAndQuantizeDrumGroup(
    const std::vector<const juce::AudioBuffer<float>*>& trackBuffers,
    double sampleRate,
    const TransientAnalyzerConfig& analyzerConfig,
    const QuantizeOptions* quantizeOptions,
    std::vector<WarpMap>& outMaps,
    double bpmOverride,
    bool lockBounds)
{
    outMaps.clear();
    AnalysisSummary summary = TransientAnalyzer::analyzeDrumGroup(trackBuffers, sampleRate, analyzerConfig);
    if (trackBuffers.empty())
        return summary;

    // Determine common source length across the multi-mic drum group
    int64_t commonSamples = 0;
    for (const auto* buf : trackBuffers)
        if (buf != nullptr)
            commonSamples = std::max<int64_t>(commonSamples, buf->getNumSamples());

    if (commonSamples <= 0)
        return summary;

    // Build ONE shared WarpMap from the combined group transient/tempo analysis
    WarpMap sharedMap = TransientAnalyzer::buildAutoWarpMap(summary, commonSamples, sampleRate, bpmOverride, lockBounds);

    if (quantizeOptions != nullptr)
        quantizeWarpMap(sharedMap, summary.transients, *quantizeOptions, false);

    // Apply the EXACT SAME WarpMap to every track in the drum group -> 100% phase-locked!
    outMaps.resize(trackBuffers.size());
    for (size_t i = 0; i < trackBuffers.size(); ++i)
        outMaps[i] = sharedMap;

    return summary;
}

} // namespace sluga
