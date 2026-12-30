#include "model/MusicTheory.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <random>

namespace sluga
{

juce::String MusicTheory::getNoteName(int pitchClass)
{
    static const char* kNames[12] = { "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B" };
    const int idx = ((pitchClass % 12) + 12) % 12;
    return kNames[idx];
}

juce::String MusicTheory::getMidiNoteName(int midiNote)
{
    const int clamped = std::clamp(midiNote, 0, 127);
    const int octave = (clamped / 12) - 1;
    return getNoteName(clamped % 12) + juce::String(octave);
}

juce::String MusicTheory::getScaleName(ScaleType scale)
{
    switch (scale)
    {
        case ScaleType::Major:           return "Major";
        case ScaleType::NaturalMinor:    return "Minor";
        case ScaleType::HarmonicMinor:   return "Harmonic Minor";
        case ScaleType::Dorian:          return "Dorian";
        case ScaleType::Phrygian:        return "Phrygian";
        case ScaleType::Lydian:          return "Lydian";
        case ScaleType::Mixolydian:      return "Mixolydian";
        case ScaleType::PentatonicMajor: return "Pent Major";
        case ScaleType::PentatonicMinor: return "Pent Minor";
        case ScaleType::Blues:           return "Blues";
        case ScaleType::Chromatic:       return "Chromatic";
    }
    return "Minor";
}

std::vector<ScaleType> MusicTheory::getAllScales()
{
    return {
        ScaleType::Major,
        ScaleType::NaturalMinor,
        ScaleType::HarmonicMinor,
        ScaleType::Dorian,
        ScaleType::Phrygian,
        ScaleType::Lydian,
        ScaleType::Mixolydian,
        ScaleType::PentatonicMajor,
        ScaleType::PentatonicMinor,
        ScaleType::Blues,
        ScaleType::Chromatic
    };
}

std::vector<int> MusicTheory::getScaleIntervals(ScaleType scale)
{
    switch (scale)
    {
        case ScaleType::Major:           return { 0, 2, 4, 5, 7, 9, 11 };
        case ScaleType::NaturalMinor:    return { 0, 2, 3, 5, 7, 8, 10 };
        case ScaleType::HarmonicMinor:   return { 0, 2, 3, 5, 7, 8, 11 };
        case ScaleType::Dorian:          return { 0, 2, 3, 5, 7, 9, 10 };
        case ScaleType::Phrygian:        return { 0, 1, 3, 5, 7, 8, 10 };
        case ScaleType::Lydian:          return { 0, 2, 4, 6, 7, 9, 11 };
        case ScaleType::Mixolydian:      return { 0, 2, 4, 5, 7, 9, 10 };
        case ScaleType::PentatonicMajor: return { 0, 2, 4, 7, 9 };
        case ScaleType::PentatonicMinor: return { 0, 3, 5, 7, 10 };
        case ScaleType::Blues:           return { 0, 3, 5, 6, 7, 10 };
        case ScaleType::Chromatic:       return { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
    }
    return { 0, 2, 3, 5, 7, 8, 10 };
}

bool MusicTheory::isNoteInScale(int midiNote, int rootNote, ScaleType scale)
{
    const auto intervals = getScaleIntervals(scale);
    const int rel = (((midiNote - rootNote) % 12) + 12) % 12;
    return std::find(intervals.begin(), intervals.end(), rel) != intervals.end();
}

int MusicTheory::quantizeNoteToScale(int midiNote, int rootNote, ScaleType scale)
{
    if (isNoteInScale(midiNote, rootNote, scale))
        return std::clamp(midiNote, 0, 127);

    for (int offset = 1; offset <= 6; ++offset)
    {
        if (midiNote + offset <= 127 && isNoteInScale(midiNote + offset, rootNote, scale))
            return midiNote + offset;
        if (midiNote - offset >= 0 && isNoteInScale(midiNote - offset, rootNote, scale))
            return midiNote - offset;
    }
    return std::clamp(midiNote, 0, 127);
}

std::vector<ChordInfo> MusicTheory::getDiatonicChords(int rootNote, ScaleType scale, int baseOctave, bool seventh)
{
    auto intervals = getScaleIntervals(scale);
    if (intervals.size() < 7)
        intervals = getScaleIntervals(scale == ScaleType::PentatonicMajor ? ScaleType::Major : ScaleType::NaturalMinor);

    static const char* kRomansUpper[7] = { "I", "II", "III", "IV", "V", "VI", "VII" };
    static const char* kRomansLower[7] = { "i", "ii", "iii", "iv", "v", "vi", "vii" };

    const int baseMidi = (baseOctave + 1) * 12 + (((rootNote % 12) + 12) % 12);
    std::vector<ChordInfo> result;
    const int count = std::min<int>(7, static_cast<int>(intervals.size()));

    for (int deg = 0; deg < count; ++deg)
    {
        auto getPitchAt = [&](int step) -> int {
            const int octShift = step / count;
            const int idx = step % count;
            return baseMidi + octShift * 12 + intervals[static_cast<size_t>(idx)];
        };

        const int n0 = getPitchAt(deg);
        const int n1 = getPitchAt(deg + 2);
        const int n2 = getPitchAt(deg + 4);
        const int n3 = getPitchAt(deg + 6);

        const int third = n1 - n0;
        const int fifth = n2 - n0;

        juce::String quality;
        juce::String roman;
        if (third == 4 && fifth == 7)
        {
            quality = seventh ? ((n3 - n0) == 11 ? "maj7" : "7") : "";
            roman = kRomansUpper[deg];
        }
        else if (third == 3 && fifth == 7)
        {
            quality = seventh ? "m7" : "m";
            roman = kRomansLower[deg];
        }
        else if (third == 3 && fifth == 6)
        {
            quality = seventh ? "m7b5" : "dim";
            roman = juce::String(kRomansLower[deg]) + "o";
        }
        else if (third == 4 && fifth == 8)
        {
            quality = "aug";
            roman = juce::String(kRomansUpper[deg]) + "+";
        }
        else
        {
            quality = "sus";
            roman = kRomansUpper[deg];
        }

        ChordInfo info;
        info.degree = deg;
        info.name = getNoteName(n0 % 12) + quality;
        info.roman = roman;
        info.midiNotes = { n0, n1, n2 };
        if (seventh)
            info.midiNotes.push_back(n3);
        result.push_back(std::move(info));
    }

    return result;
}

std::vector<ChordProgressionPreset> MusicTheory::getProgressionPresets()
{
    return {
        { "Studio Anthem (I - VI - III - VII)", { 0, 5, 2, 6 } },
        { "Modern Pop (I - V - VI - IV)",       { 0, 4, 5, 3 } },
        { "Neo-Soul (II - V - I - VI)",         { 1, 4, 0, 5 } },
        { "Fender Rock (I - VII - IV - I)",     { 0, 6, 3, 0 } },
        { "Cinematic (I - IV - VI - V)",        { 0, 3, 5, 4 } }
    };
}

void MusicTheory::quantizeNotes(std::vector<MidiNote>& notes, double gridBeats, float strength)
{
    if (gridBeats <= 0.0)
        return;
    const float s = std::clamp(strength, 0.0f, 1.0f);
    for (auto& n : notes)
    {
        const double snapped = std::round(n.startBeat / gridBeats) * gridBeats;
        n.startBeat = std::max(0.0, n.startBeat + (snapped - n.startBeat) * s);
    }
}

void MusicTheory::humanizeNotes(std::vector<MidiNote>& notes, double maxTimingShiftBeats, float maxVelDelta, uint32_t seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> timeDist(-maxTimingShiftBeats, maxTimingShiftBeats);
    std::uniform_real_distribution<float> velDist(-maxVelDelta, maxVelDelta);

    for (auto& n : notes)
    {
        n.startBeat = std::max(0.0, n.startBeat + timeDist(rng));
        n.velocity = std::clamp(n.velocity + velDist(rng), 0.15f, 1.0f);
    }
}

std::vector<MidiNote> MusicTheory::arpeggiateNotes(const std::vector<MidiNote>& sourceNotes, double stepBeats, int octaves, bool upDown)
{
    if (sourceNotes.empty() || stepBeats <= 0.01)
        return sourceNotes;

    // Group notes by quantized start beat
    std::map<int, std::vector<MidiNote>> groups;
    for (const auto& n : sourceNotes)
    {
        const int key = static_cast<int>(std::round(n.startBeat * 8.0));
        groups[key].push_back(n);
    }

    std::vector<MidiNote> result;
    const int octCount = std::clamp(octaves, 1, 3);

    for (auto& [key, group] : groups)
    {
        std::sort(group.begin(), group.end(), [](const MidiNote& a, const MidiNote& b) {
            return a.pitch < b.pitch;
        });

        double groupStart = group.front().startBeat;
        double groupEnd = groupStart;
        float avgVel = 0.0f;
        for (const auto& n : group)
        {
            groupEnd = std::max(groupEnd, n.startBeat + n.lengthBeats);
            avgVel += n.velocity;
        }
        avgVel /= static_cast<float>(group.size());

        std::vector<int> pattern;
        for (int o = 0; o < octCount; ++o)
            for (const auto& n : group)
                pattern.push_back(std::clamp(n.pitch + o * 12, 0, 127));

        if (upDown && pattern.size() > 2)
        {
            for (int i = static_cast<int>(pattern.size()) - 2; i >= 1; --i)
                pattern.push_back(pattern[static_cast<size_t>(i)]);
        }

        size_t idx = 0;
        for (double t = groupStart; t < groupEnd - 1e-4; t += stepBeats)
        {
            MidiNote out;
            out.startBeat = t;
            out.lengthBeats = std::min(stepBeats * 0.9, groupEnd - t);
            out.pitch = pattern[idx % pattern.size()];
            out.velocity = std::clamp(avgVel * (idx % 4 == 0 ? 1.0f : 0.85f), 0.2f, 1.0f);
            result.push_back(out);
            ++idx;
        }
    }

    return result;
}

void MusicTheory::strumNotes(std::vector<MidiNote>& notes, double spreadBeats)
{
    if (notes.empty())
        return;

    std::map<int, std::vector<size_t>> groups;
    for (size_t i = 0; i < notes.size(); ++i)
    {
        const int key = static_cast<int>(std::round(notes[i].startBeat * 8.0));
        groups[key].push_back(i);
    }

    for (auto& [key, indices] : groups)
    {
        if (indices.size() <= 1)
            continue;
        std::sort(indices.begin(), indices.end(), [&](size_t a, size_t b) {
            return notes[a].pitch < notes[b].pitch;
        });
        const double step = spreadBeats / static_cast<double>(indices.size() - 1);
        for (size_t k = 0; k < indices.size(); ++k)
        {
            auto& n = notes[indices[k]];
            const double shift = step * static_cast<double>(k);
            n.startBeat += shift;
            n.lengthBeats = std::max(0.1, n.lengthBeats - shift);
        }
    }
}

void MusicTheory::invertNotes(std::vector<MidiNote>& notes, int rootNote, ScaleType scale)
{
    if (notes.empty())
        return;
    int minP = 127, maxP = 0;
    for (const auto& n : notes)
    {
        minP = std::min(minP, n.pitch);
        maxP = std::max(maxP, n.pitch);
    }
    const int center = (minP + maxP) / 2;
    for (auto& n : notes)
    {
        const int mirrored = std::clamp(2 * center - n.pitch, 12, 115);
        n.pitch = quantizeNoteToScale(mirrored, rootNote, scale);
    }
}

void MusicTheory::scaleTime(std::vector<MidiNote>& notes, double factor)
{
    if (factor <= 0.05)
        return;
    for (auto& n : notes)
    {
        n.startBeat *= factor;
        n.lengthBeats = std::max(0.0625, n.lengthBeats * factor);
    }
}

std::vector<MidiNote> MusicTheory::generateEuclideanPattern(int pulses, int steps, double clipLengthBeats, int pitch, float velocity)
{
    std::vector<MidiNote> result;
    const int s = std::clamp(steps, 1, 64);
    const int k = std::clamp(pulses, 0, s);
    if (k == 0 || clipLengthBeats <= 0.0)
        return result;

    // Bresenham / Bjorklund Euclidean rhythm distribution
    const double stepLen = clipLengthBeats / static_cast<double>(s);
    int bucket = 0;
    for (int i = 0; i < s; ++i)
    {
        bucket += k;
        if (bucket >= s)
        {
            bucket -= s;
            MidiNote n;
            n.startBeat = i * stepLen;
            n.lengthBeats = stepLen * 0.75;
            n.pitch = std::clamp(pitch, 0, 127);
            n.velocity = std::clamp(velocity * (i == 0 ? 1.0f : 0.86f), 0.2f, 1.0f);
            result.push_back(n);
        }
    }
    return result;
}

std::vector<MidiNote> MusicTheory::generateScaleMelodySeed(int rootNote, ScaleType scale, double clipLengthBeats, int baseOctave, uint32_t seed)
{
    std::vector<MidiNote> result;
    const auto intervals = getScaleIntervals(scale);
    if (intervals.empty() || clipLengthBeats <= 0.0)
        return result;

    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> stepChoice(0, 3);
    std::uniform_int_distribution<int> degreeJump(-2, 2);
    std::uniform_real_distribution<float> probDist(0.0f, 1.0f);

    const int baseMidi = (baseOctave + 1) * 12 + (((rootNote % 12) + 12) % 12);
    const double stepOptions[4] = { 0.25, 0.5, 0.5, 1.0 };

    int curDegree = 0;
    double beat = 0.0;
    while (beat < clipLengthBeats - 1e-4)
    {
        const double len = std::min(stepOptions[stepChoice(rng)], clipLengthBeats - beat);
        if (probDist(rng) < 0.82f)
        {
            const int octOff = (curDegree >= 0) ? (curDegree / static_cast<int>(intervals.size()))
                                                : ((curDegree - static_cast<int>(intervals.size()) + 1) / static_cast<int>(intervals.size()));
            const int idx = ((curDegree % static_cast<int>(intervals.size())) + static_cast<int>(intervals.size())) % static_cast<int>(intervals.size());
            const int pitch = std::clamp(baseMidi + octOff * 12 + intervals[static_cast<size_t>(idx)], 24, 96);

            MidiNote n;
            n.startBeat = beat;
            n.lengthBeats = len * 0.88;
            n.pitch = pitch;
            n.velocity = (std::fmod(beat, 1.0) < 0.01) ? 0.92f : (0.68f + probDist(rng) * 0.22f);
            result.push_back(n);
        }

        curDegree = std::clamp(curDegree + degreeJump(rng), -3, static_cast<int>(intervals.size()) + 2);
        beat += len;
    }

    return result;
}

} // namespace sluga
