#pragma once

#include "warp/WarpMap.h"
#include "warp/WarpTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <cstdint>
#include <vector>

namespace sluga
{

struct TransientAnalyzerConfig
{
    float sensitivity = 50.0f;         // 0..100 %
    double minBpm = 55.0;
    double maxBpm = 210.0;
    double minTransientGapMs = 28.0;   // Refractory window preventing double triggers
};

// Offline audio analyzer for Sluga's Warp & Auto-Warp pipeline:
// - Multi-band log-compressed spectral flux transient detector with adaptive median threshold
// - Sub-millisecond time-domain attack start refinement (< 1 ms accuracy)
// - Tempo estimator with confidence score and x0.5 / x2 octave candidates
// - Dynamic-programming beat tracker supporting variable-tempo live recordings
// - Multi-channel drum group analysis producing one phase-locked transient & WarpMap set
// - Acoustic material classifier powering Auto warp mode suggestion
class TransientAnalyzer
{
public:
    using Config = TransientAnalyzerConfig;

    // Full single-clip analysis (transients, tempo, variable tempo, material class & Auto mode).
    static AnalysisSummary analyze(const juce::AudioBuffer<float>& buffer,
                                   double sampleRate,
                                   const Config& config = Config{});

    // Convenience overload accepting a sensitivity percentage directly.
    static AnalysisSummary analyze(const juce::AudioBuffer<float>& buffer,
                                   double sampleRate,
                                   float sensitivity);

    // Phase-locked multi-track analysis for grouped drums (e.g. Kick + Snare + Overheads + Room).
    // Combines normalized per-track onset functions into one unified transient & tempo analysis
    // so every track in the group receives identical warp markers with zero phase skew.
    static AnalysisSummary analyzeDrumGroup(const std::vector<const juce::AudioBuffer<float>*>& trackBuffers,
                                            double sampleRate,
                                            const Config& config = Config{});

    // Builds an Auto-Warp WarpMap from an AnalysisSummary (handles both constant and variable-tempo audio).
    // If bpmOverride > 0, uses bpmOverride (e.g. user chose x0.5 or x2 tempo candidate).
    static WarpMap buildAutoWarpMap(const AnalysisSummary& summary,
                                    int64_t totalSourceSamples,
                                    double sampleRate,
                                    double bpmOverride = 0.0,
                                    bool lockBounds = true);

    // Extracts only sample positions of transients above sensitivity threshold (for BeatsEngine).
    static std::vector<int64_t> extractTransientSamples(const AnalysisSummary& summary);

    // Snaps a user double-click position to the nearest clean acoustic attack onset / zero-crossing
    // inside +-searchWindowMs (returns clamped approxSample on silence or tiny clips).
    static int64_t refineManualTransientSample(const juce::AudioBuffer<float>& buffer,
                                               double sampleRate,
                                               int64_t approxSample,
                                               double searchWindowMs = 10.0) noexcept;

    // Merges freshly detected auto-transients with existing manually created transients (userCreated == true)
    // so adjusting Sensitivity or re-analyzing never deletes user-placed transients.
    static std::vector<TransientCandidate> mergeManualTransients(std::vector<TransientCandidate> autoTransients,
                                                                 const std::vector<TransientCandidate>& existingTransients,
                                                                 double sampleRate,
                                                                 double mergeGapMs = 12.0);

private:
    struct OnsetFeatureTrack
    {
        std::vector<float> flux;          // Combined multi-band spectral flux per frame
        std::vector<float> highBandFlux;  // High-frequency flux for percussiveness feature
        std::vector<float> frameRms;      // Frame RMS energy
        std::vector<float> spectralFlatness;
        std::vector<float> monoSignal;    // Downmixed mono signal for refinement & pitch check
        int hopSize = 128;
        int fftSize = 512;
        double frameRate = 375.0;
    };

    static OnsetFeatureTrack computeFeatures(const juce::AudioBuffer<float>& buffer, double sampleRate);
    static std::vector<TransientCandidate> detectAndRefineTransients(const OnsetFeatureTrack& feat,
                                                                     double sampleRate,
                                                                     float sensitivity,
                                                                     double minGapMs);
    static int64_t refineAttackStart(const std::vector<float>& mono,
                                     int64_t approxPeakSample,
                                     int searchBackSamples,
                                     int searchForwardSamples,
                                     double sampleRate) noexcept;
    static void estimateTempoAndStability(const OnsetFeatureTrack& feat,
                                          const Config& config,
                                          AnalysisSummary& outSummary);
    static void classifyMaterial(const OnsetFeatureTrack& feat,
                                 const std::vector<TransientCandidate>& transients,
                                 double sampleRate,
                                 AnalysisSummary& outSummary);
};

} // namespace sluga
