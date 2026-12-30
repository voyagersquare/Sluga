#pragma once

#include "model/DawModel.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <atomic>
#include <vector>

namespace sluga
{

// Fender Studio Pro 8 inspired Guitar & Bass Amp + Cab + Spring Verb
class FenderAmpSim
{
public:
    void prepare(double sampleRate, int maxBlockSize);
    void reset();
    void process(juce::AudioBuffer<float>& buffer, const DeviceState& state);

    static juce::StringArray getAmpModelNames();
    static juce::StringArray getCabModelNames();

private:
    double sampleRate = 48000.0;
    juce::dsp::IIR::Filter<float> bassFilterL, bassFilterR;
    juce::dsp::IIR::Filter<float> midFilterL, midFilterR;
    juce::dsp::IIR::Filter<float> trebleFilterL, trebleFilterR;
    juce::dsp::IIR::Filter<float> cabHpL, cabHpR;
    juce::dsp::IIR::Filter<float> cabLpL, cabLpR;
    juce::dsp::IIR::Filter<float> cabResL, cabResR;
    juce::dsp::Reverb springReverb;
    juce::AudioBuffer<float> wetScratch;

    float lastBass = -999.0f, lastMid = -999.0f, lastTreble = -999.0f, lastPresence = -999.0f;
    int lastCab = -1;
};

// 4-Band Studio Parametric EQ with exact UI magnitude curve helper
class ParametricEQ
{
public:
    void prepare(double sampleRate, int maxBlockSize);
    void reset();
    void process(juce::AudioBuffer<float>& buffer, const DeviceState& state);

    static float computeMagnitudeDb(const DeviceState& state, double freqHz, double sampleRate);

private:
    double sampleRate = 48000.0;
    std::array<juce::dsp::IIR::Filter<float>, 4> filtersL;
    std::array<juce::dsp::IIR::Filter<float>, 4> filtersR;
};

// Studio VCA Compressor with Gain Reduction telemetry
class StudioCompressor
{
public:
    void prepare(double sampleRate, int maxBlockSize);
    void reset();
    void process(juce::AudioBuffer<float>& buffer, const DeviceState& state);

    float getGainReductionDb() const { return gainReductionDb.load(std::memory_order_relaxed); }

private:
    double sampleRate = 48000.0;
    float envelope = 0.0f;
    std::atomic<float> gainReductionDb { 0.0f };
};

// Lush Studio Verb algorithmic reverb
class StudioVerb
{
public:
    void prepare(double sampleRate, int maxBlockSize);
    void reset();
    void process(juce::AudioBuffer<float>& buffer, const DeviceState& state);

private:
    double sampleRate = 48000.0;
    juce::dsp::Reverb reverb;
    juce::dsp::IIR::Filter<float> lowCutL, lowCutR;
};

// Tempo-synced Stereo / Ping-Pong Delay
class StereoDelay
{
public:
    void prepare(double sampleRate, int maxBlockSize);
    void reset();
    void process(juce::AudioBuffer<float>& buffer, const DeviceState& state, double bpm);

    static juce::StringArray getDivisionNames();

private:
    double sampleRate = 48000.0;
    std::vector<float> bufL;
    std::vector<float> bufR;
    int writePos = 0;
    float lpL = 0.0f;
    float lpR = 0.0f;
};

// Clean Master Brickwall Limiter (-0.3 dBFS ceiling)
class MasterLimiter
{
public:
    void prepare(double sampleRate, int maxBlockSize);
    void reset();
    void process(juce::AudioBuffer<float>& buffer, bool enabled);

    float getGainReductionDb() const { return gainReductionDb.load(std::memory_order_relaxed); }

private:
    double sampleRate = 48000.0;
    float envGain = 1.0f;
    std::atomic<float> gainReductionDb { 0.0f };
};

} // namespace sluga
