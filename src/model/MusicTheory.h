#pragma once

#include <juce_core/juce_core.h>
#include <cstdint>
#include <vector>

namespace sluga
{

enum class ScaleType
{
    Major = 0,
    NaturalMinor,
    HarmonicMinor,
    Dorian,
    Phrygian,
    Lydian,
    Mixolydian,
    PentatonicMajor,
    PentatonicMinor,
    Blues,
    Chromatic
};

struct MidiNote
{
    double startBeat = 0.0;
    double lengthBeats = 0.5;
    int pitch = 60;         // 0..127
    float velocity = 0.85f; // 0..1
    float probability = 1.0f;
};

struct ChordInfo
{
    juce::String name;
    juce::String roman;
    int degree = 0;
    std::vector<int> midiNotes;
};

struct ChordProgressionPreset
{
    juce::String name;
    std::vector<int> degrees; // 0-based scale degrees
};

class MusicTheory
{
public:
    static juce::String getNoteName(int pitchClass);
    static juce::String getMidiNoteName(int midiNote);
    static juce::String getScaleName(ScaleType scale);
    static std::vector<ScaleType> getAllScales();
    static std::vector<int> getScaleIntervals(ScaleType scale);

    static bool isNoteInScale(int midiNote, int rootNote, ScaleType scale);
    static int quantizeNoteToScale(int midiNote, int rootNote, ScaleType scale);

    // Fender Studio Pro 8 Chord Assistant helpers
    static std::vector<ChordInfo> getDiatonicChords(int rootNote, ScaleType scale, int baseOctave = 3, bool seventh = false);
    static std::vector<ChordProgressionPreset> getProgressionPresets();

    // Ableton Live 12 MIDI Transformations & Generators
    static void quantizeNotes(std::vector<MidiNote>& notes, double gridBeats, float strength = 1.0f);
    static void humanizeNotes(std::vector<MidiNote>& notes, double maxTimingShiftBeats, float maxVelDelta, uint32_t seed = 42);
    static std::vector<MidiNote> arpeggiateNotes(const std::vector<MidiNote>& sourceNotes, double stepBeats, int octaves = 1, bool upDown = true);
    static void strumNotes(std::vector<MidiNote>& notes, double spreadBeats);
    static void invertNotes(std::vector<MidiNote>& notes, int rootNote, ScaleType scale);
    static void scaleTime(std::vector<MidiNote>& notes, double factor);

    static std::vector<MidiNote> generateEuclideanPattern(int pulses, int steps, double clipLengthBeats, int pitch, float velocity = 0.85f);
    static std::vector<MidiNote> generateScaleMelodySeed(int rootNote, ScaleType scale, double clipLengthBeats, int baseOctave, uint32_t seed);
};

} // namespace sluga
