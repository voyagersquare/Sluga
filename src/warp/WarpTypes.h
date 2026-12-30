#pragma once

#include <cmath>
#include <cstdint>
#include <vector>

namespace sluga
{

inline constexpr double kMinStretchTimeRatio = 0.25;
inline constexpr double kMaxStretchTimeRatio = 4.0;
inline constexpr double kRecommendedMinTimeRatio = 0.5;
inline constexpr double kRecommendedMaxTimeRatio = 2.0;
inline constexpr double kMinPitchSemitones = -24.0;
inline constexpr double kMaxPitchSemitones = 24.0;
inline constexpr double kMinProjectBpm = 20.0;
inline constexpr double kMaxProjectBpm = 300.0;
inline constexpr uint32_t kStretchAlgorithmVersion = 1;

enum class WarpMode
{
    Beats = 0,
    Tones,
    Texture,
    RePitch,
    Complex,
    ComplexPro,
    Auto
};

enum class BeatsPreserve
{
    Transients = 0,
    Quarter,      // 1/4
    Eighth,       // 1/8
    Sixteenth,    // 1/16
    ThirtySecond  // 1/32
};

enum class BeatsLoopMode
{
    Off = 0,
    Forward,
    BackAndForth
};

enum class TrackTempoMode
{
    DontFollow = 0, // Clip remains at fixed absolute time in seconds
    Follow,         // Clip start follows tempo map, audio itself is not stretched
    Timestretch     // Clip start follows tempo map and audio is time-stretched
};

enum class StretchQualityMode
{
    RealTime = 0,
    HighQualityOffline
};

enum class AudioMaterialKind
{
    Unknown = 0,
    Percussive,
    MonophonicTonal,
    AmbientTexture,
    PolyphonicMix
};

struct WarpMarker
{
    int64_t sourceSample = 0;
    double beatPosition = 0.0;
    bool locked = false;

    bool operator==(const WarpMarker& other) const noexcept
    {
        return sourceSample == other.sourceSample
            && std::abs(beatPosition - other.beatPosition) <= 1e-12
            && locked == other.locked;
    }
};

struct WarpParameters
{
    WarpMode mode = WarpMode::Auto;
    WarpMode resolvedAutoMode = WarpMode::Complex;

    double pitchSemitones = 0.0;       // -24..+24 semitones
    double pitchCents = 0.0;           // -100..+100 cents

    // Beats mode parameters
    BeatsPreserve beatsPreserve = BeatsPreserve::Transients;
    BeatsLoopMode beatsLoopMode = BeatsLoopMode::Forward;
    float beatsEnvelope = 100.0f;      // 0..100

    // Tones mode parameters
    float tonesGrainSizeMs = 30.0f;    // 12..100 ms

    // Texture mode parameters
    float textureGrainSizeMs = 60.0f;  // 15..260 ms
    float textureFluctuation = 25.0f;  // 0..100 %

    // Complex Pro parameters
    float formantsPercent = 100.0f;    // 0..100 %
    float formantEnvelope = 128.0f;    // 0..256 spectral envelope weighting

    // Analysis parameter
    float transientSensitivity = 50.0f; // 0..100 %

    double getTotalPitchSemitones() const noexcept
    {
        return pitchSemitones + pitchCents * 0.01;
    }

    WarpMode getEffectiveMode() const noexcept
    {
        return (mode == WarpMode::Auto) ? resolvedAutoMode : mode;
    }
};

struct TempoMapPoint
{
    double beat = 0.0;
    double bpm = 120.0;
    bool linearRampToNext = false;
};

struct TransientCandidate
{
    int64_t samplePosition = 0;
    float strength = 0.0f;      // normalized 0..1
    bool userCreated = false;   // true when manually created by the user (preserved across Sensitivity re-analysis)
};

struct AnalysisSummary
{
    std::vector<TransientCandidate> transients;
    double estimatedBpm = 120.0;
    double bpmConfidence = 0.0;       // 0..1
    double halfTimeBpm = 60.0;
    double doubleTimeBpm = 240.0;
    bool variableTempoDetected = false;
    AudioMaterialKind materialKind = AudioMaterialKind::Unknown;
    WarpMode suggestedMode = WarpMode::Complex;
};

struct QuantizeOptions
{
    double gridBeats = 0.25;          // 1/16 note default (supports triplets e.g. 1.0/3.0, 1.0/6.0)
    float strengthPercent = 100.0f;   // 0..100 %
    float swingPercent = 0.0f;        // 0..100 %
    bool respectLockedBounds = true;
};

} // namespace sluga
