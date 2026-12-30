#pragma once

#include <juce_core/juce_core.h>

#include <string>
#include <vector>

namespace sluga
{

struct ModeBenchmarkRow
{
    std::string modeName;
    int numStereoClips = 16;
    double sampleRate = 48000.0;
    int blockSize = 128;
    double budgetMs = 2.6667;
    double meanBlockMs = 0.0;
    double p95BlockMs = 0.0;
    double cpuPercentSingleCore = 0.0;
    double realtimeSpeedFactor = 0.0;
    bool allFinite = true;
};

struct BenchmarkReport
{
    std::string cpuModel;
    int logicalCores = 1;
    int cpuSpeedMhz = 0;
    std::vector<ModeBenchmarkRow> rows;
};

// Detects host CPU model cleanly on Linux, Windows, and macOS.
std::string detectHostCpuModel();

// Measures CPU load for 16 simultaneous stereo clips at 48 kHz / 128-sample buffer
// across every WarpMode (RePitch, Beats, Tones, Texture, Complex, ComplexPro),
// a mixed 16-clip session, and post-crossfade HQ StretchCache streaming.
BenchmarkReport runWarpCpuBenchmark(bool printStdout = true);

// Synthesizes 5 realistic stereo 48 kHz source stems (drums, vocal, bass, piano, full_mix)
// and renders HQ offline WAV examples at 0.5x, 0.8x, 1.25x, 2.0x and -12, -3, +3, +12 semitones.
// If quickMode is true (for unit tests), renders a fast representative subset.
bool generateWarpEvalSamples(const juce::File& outputDir,
                             bool quickMode = false,
                             bool printStdout = true);

} // namespace sluga
