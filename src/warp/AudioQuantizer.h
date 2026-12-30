#pragma once

#include "warp/TransientAnalyzer.h"
#include "warp/WarpMap.h"
#include "warp/WarpTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <cstdint>
#include <vector>

namespace sluga
{

struct QuantizeResult
{
    int markersQuantized = 0;
    int markersAdded = 0;
    double averageShiftBeats = 0.0;
};

// Audio Quantize engine operating on WarpMaps and transient lists:
// - Supports straight & triplet grids (1/4, 1/4T, 1/8, 1/8T, 1/16, 1/16T, 1/32, 1/32T)
// - Continuous Strength (0..100 %) and Swing (0..100 %)
// - Preserves strict WarpMap monotonicity and locked start/end bounds
// - Multi-track phase-locked drum group quantization (identical WarpMap on all group tracks)
class AudioQuantizer
{
public:
    // Standard grid divisions in beats (quarter note = 1.0)
    static constexpr double kGridQuarter         = 1.0;
    static constexpr double kGridQuarterTriplet  = 2.0 / 3.0;
    static constexpr double kGridEighth          = 0.5;
    static constexpr double kGridEighthTriplet   = 1.0 / 3.0;
    static constexpr double kGridSixteenth       = 0.25;
    static constexpr double kGridSixteenthTriplet = 1.0 / 6.0;
    static constexpr double kGridThirtySecond    = 0.125;
    static constexpr double kGridThirtySecondTriplet = 1.0 / 12.0;

    // Quantizes a WarpMap using detected transients (promoting transients within capture range
    // to real warp markers) and moving interior markers toward the snapped/swung grid.
    // Single undoable edit on map when pushUndo == true.
    static QuantizeResult quantizeWarpMap(WarpMap& map,
                                          const std::vector<TransientCandidate>& transients,
                                          const QuantizeOptions& options,
                                          bool pushUndo = true);

    // Phase-locked multi-track drum group analysis + Auto-Warp + optional Audio Quantize.
    // Analyzes all track buffers jointly via TransientAnalyzer::analyzeDrumGroup and builds
    // one shared WarpMap copied identically to every track in outMaps so multi-mic drums
    // maintain 0-sample phase coherence across all channels.
    static AnalysisSummary analyzeAndQuantizeDrumGroup(const std::vector<const juce::AudioBuffer<float>*>& trackBuffers,
                                                       double sampleRate,
                                                       const TransientAnalyzerConfig& analyzerConfig,
                                                       const QuantizeOptions* quantizeOptions,
                                                       std::vector<WarpMap>& outMaps,
                                                       double bpmOverride = 0.0,
                                                       bool lockBounds = true);
};

} // namespace sluga
