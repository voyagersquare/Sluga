#pragma once

#include "model/DawModel.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <cstdint>
#include <vector>

namespace sluga
{

struct SynthPresetInfo
{
    juce::String name;
    std::map<juce::String, float> params;
};

class SlugaPolySynth
{
public:
    static constexpr int kMaxVoices = 16;

    void prepare(double sampleRate, int maxBlockSize);
    void reset();

    void noteOn(int midiNote, float velocity);
    void noteOff(int midiNote);
    void allNotesOff();

    void process(juce::AudioBuffer<float>& buffer, const DeviceState& state);

    static const std::vector<SynthPresetInfo>& getFactoryPresets();
    static void applyPreset(DeviceState& state, int presetIndex);

private:
    enum class EnvStage { Idle, Attack, Decay, Sustain, Release };

    struct Voice
    {
        bool active = false;
        int midiNote = -1;
        float velocity = 0.0f;
        uint64_t age = 0;

        double phase1 = 0.0;
        double phase2 = 0.0;
        double subPhase = 0.0;
        std::array<double, 5> superPhases {};

        // TPT 2-pole SVF state (left & right for stereo supersaw)
        float ic1L = 0.0f, ic2L = 0.0f;
        float ic1R = 0.0f, ic2R = 0.0f;

        EnvStage ampStage = EnvStage::Idle;
        float ampEnv = 0.0f;
        EnvStage filtStage = EnvStage::Idle;
        float filtEnv = 0.0f;
    };

    float renderOsc(int waveType, double& phase, double inc);
    float renderSuperSaw(Voice& v, double baseInc, float detune, bool rightChannel);

    double sampleRate = 48000.0;
    double lfoPhase = 0.0;
    uint64_t voiceAgeCounter = 0;
    std::array<Voice, kMaxVoices> voices {};
};

class ImpactDrumRack
{
public:
    static constexpr int kNumPads = kNumDrumRows;

    void prepare(double sampleRate, int maxBlockSize);
    void reset();

    void noteOn(int midiNote, float velocity);
    void allNotesOff();

    void setCustomPadSample(int padIndex, std::shared_ptr<juce::AudioBuffer<float>> sample, double sampleRate);
    void clearCustomPadSample(int padIndex);

    void process(juce::AudioBuffer<float>& buffer, const DeviceState& state);

    static juce::StringArray getKitNames();

private:
    struct DrumVoice
    {
        bool active = false;
        int padIndex = 0;
        float velocity = 1.0f;
        int samplePos = 0;
        int totalSamples = 0;
        double phase1 = 0.0;
        double phase2 = 0.0;
        float lpState = 0.0f;
        float hpState = 0.0f;
        float prevIn = 0.0f;
        uint32_t rngState = 0x12345678u;

        // Optional custom WAV playback
        bool usingSample = false;
        double sampleReadPos = 0.0;
        double sampleStep = 1.0;
    };

    struct PadSample
    {
        std::shared_ptr<juce::AudioBuffer<float>> buffer;
        double sourceRate = 48000.0;
    };

    float nextNoise(uint32_t& state);
    int midiNoteToPad(int midiNote) const;

    double sampleRate = 48000.0;
    std::array<DrumVoice, 16> voices {};
    std::array<PadSample, kNumPads> customSamples {};
    int nextVoiceCursor = 0;
};

} // namespace sluga
