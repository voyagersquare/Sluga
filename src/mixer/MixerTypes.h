#pragma once

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace sluga
{

inline constexpr const char* kMainChannelId = "__MAIN__";
inline constexpr float kFaderMinDb = -144.0f; // Treated as -inf (linear gain 0.0)
inline constexpr float kFaderMaxDb = 10.0f;
inline constexpr float kFaderUnityNorm = 0.75f; // 0 dB sits at 75% of fader travel

enum class AutomationMode
{
    Off = 0,
    Read,
    Touch,
    Latch,
    Write
};

enum class PanLaw
{
    ZeroDb = 0,   // 0 dB at center (bit-identical pass-through when pan=0, fader=0 dB)
    Minus3Db,     // -3 dB equal power
    Minus4_5Db,   // -4.5 dB compromise
    Minus6Db      // -6 dB linear constant amplitude
};

enum class MeterTapMode
{
    PreFader = 0,
    PostFader
};

enum class BusMixFxType
{
    None = 0,
    ConsoleTube,
    TapeWarmth,
    AnalogBus
};

// Bitmask flags for filtering visible channel categories in ConsoleMixerView
enum ChannelFilterFlags : uint32_t
{
    kFilterAudio      = 1u << 0,
    kFilterInstrument = 1u << 1,
    kFilterBus        = 1u << 2,
    kFilterFx         = 1u << 3,
    kFilterVca        = 1u << 4,
    kFilterAux        = 1u << 5,
    kFilterAll        = 0x3Fu
};

struct SendSlot
{
    juce::String id;
    juce::String targetChannelId; // Unique ID of destination FX/Bus channel (or kMainChannelId)
    float levelDb = -24.0f;       // kFaderMinDb (-inf) .. +10 dB
    bool preFader = false;
    bool bypassed = false;
};

struct MixerGroup
{
    juce::String id;
    juce::String name = "Group 1";
    juce::Colour colour { 0xff38bdf8 };
    bool enabled = true;
    bool linkFader = true;
    bool linkMute = true;
    bool linkSolo = true;
    bool linkRecord = true;
    std::vector<juce::String> memberChannelIds;
};

struct ListenBusState
{
    bool enabled = false;
    bool soloThroughListenBus = false;
    float volumeDb = 0.0f;
    bool dimActive = false;
    juce::String outputBus = "Out 3-4";
};

struct MixerSettings
{
    PanLaw panLaw = PanLaw::Minus3Db;
    float dimSoloLevelDb = -12.0f; // -6, -12, -18, -24 dB
    MeterTapMode meterTapMode = MeterTapMode::PostFader;
    bool showRmsMeters = true;
    bool showIoSection = false;
    bool narrowChannels = false;
    bool groupsSuspended = false;
    uint32_t channelTypeFilterMask = kFilterAll;
    int dockedHeightPx = 320;
};

// =============================================================================
// Studio Console Math Helpers (Fader Law, Pan Law, Contrast, Formatting)
// =============================================================================
namespace mixer_math
{

inline constexpr double kHalfPi = 1.57079632679489661923;

inline float faderDbToLinear(float db) noexcept
{
    if (!std::isfinite(db) || db <= -120.0f)
        return 0.0f;
    if (std::abs(db) < 1e-6f)
        return 1.0f;
    return std::pow(10.0f, db * 0.05f);
}

inline double faderDbToLinearDouble(double db) noexcept
{
    if (!std::isfinite(db) || db <= -120.0)
        return 0.0;
    if (std::abs(db) < 1e-9)
        return 1.0;
    return std::pow(10.0, db * 0.05);
}

// Logarithmic studio console fader curve:
//   norm = 0.00 -> -inf (kFaderMinDb)
//   norm = 0.75 ->  0.0 dB (exact!)
//   norm = 1.00 -> +10.0 dB (exact!)
// Ticks: +10 (100%), 0 (75%), -6 (59.6%), -12 (47.3%), -24 (29.9%), -36 (18.8%), -48 (11.9%)
inline float faderNormToDb(float norm) noexcept
{
    const float n = std::clamp(norm, 0.0f, 1.0f);
    if (n <= 0.0005f)
        return kFaderMinDb;
    if (n >= kFaderUnityNorm)
    {
        const float t = (n - kFaderUnityNorm) / (1.0f - kFaderUnityNorm);
        return t * kFaderMaxDb;
    }
    const double ratio = static_cast<double>(n) / static_cast<double>(kFaderUnityNorm);
    const double lin = ratio * ratio * ratio;
    const double db = 20.0 * std::log10(std::max(1e-7, lin));
    return std::clamp(static_cast<float>(db), kFaderMinDb, 0.0f);
}

inline float dbToFaderNorm(float db) noexcept
{
    if (!std::isfinite(db) || db <= -120.0f)
        return 0.0f;
    if (db >= kFaderMaxDb)
        return 1.0f;
    if (db >= 0.0f)
        return kFaderUnityNorm + (db / kFaderMaxDb) * (1.0f - kFaderUnityNorm);
    const double lin = std::pow(10.0, static_cast<double>(db) * 0.05);
    const double norm = static_cast<double>(kFaderUnityNorm) * std::cbrt(std::clamp(lin, 0.0, 1.0));
    return std::clamp(static_cast<float>(norm), 0.0f, kFaderUnityNorm);
}

// Pan Law calculation (exact unity 1.0/1.0 at center when PanLaw::ZeroDb!)
inline void computePanGains(float pan, PanLaw law, float& outLeft, float& outRight) noexcept
{
    const float x = std::clamp(std::isfinite(pan) ? pan : 0.0f, -1.0f, 1.0f);
    const double p = (static_cast<double>(x) + 1.0) * 0.5; // 0 = hard L, 0.5 = center, 1 = hard R

    switch (law)
    {
        case PanLaw::ZeroDb:
        {
            if (std::abs(x) < 1e-6f)
            {
                outLeft = 1.0f;
                outRight = 1.0f;
            }
            else if (x < 0.0f)
            {
                outLeft = 1.0f;
                outRight = std::clamp(1.0f + x, 0.0f, 1.0f);
            }
            else
            {
                outLeft = std::clamp(1.0f - x, 0.0f, 1.0f);
                outRight = 1.0f;
            }
            return;
        }
        case PanLaw::Minus3Db:
        {
            const double angle = p * kHalfPi;
            outLeft = static_cast<float>(std::cos(angle));
            outRight = static_cast<float>(std::sin(angle));
            return;
        }
        case PanLaw::Minus4_5Db:
        {
            const double angle = p * kHalfPi;
            outLeft = static_cast<float>(std::pow(std::max(0.0, std::cos(angle)), 1.5));
            outRight = static_cast<float>(std::pow(std::max(0.0, std::sin(angle)), 1.5));
            return;
        }
        case PanLaw::Minus6Db:
        {
            outLeft = static_cast<float>(1.0 - p);
            outRight = static_cast<float>(p);
            return;
        }
    }
    outLeft = 1.0f;
    outRight = 1.0f;
}

inline juce::String formatPanReadout(float pan)
{
    const float x = std::clamp(pan, -1.0f, 1.0f);
    if (std::abs(x) < 0.005f)
        return "<C>";
    if (x <= -0.995f)
        return "<L>";
    if (x >= 0.995f)
        return "<R>";
    const int pct = std::clamp(static_cast<int>(std::llround(std::abs(x) * 100.0f)), 1, 99);
    return (x < 0.0f ? "L" : "R") + juce::String(pct);
}

inline juce::String formatDbReadout(float db)
{
    if (!std::isfinite(db) || db <= -96.0f)
        return "-inf";
    if (std::abs(db) < 0.05f)
        return "0.0";
    return (db > 0.0f ? "+" : "") + juce::String(db, 1);
}

inline bool parseDbInput(const juce::String& text, float& outDb)
{
    const auto trimmed = text.trim().toLowerCase().replace("db", "").replace(",", ".").trim();
    if (trimmed.isEmpty())
        return false;
    if (trimmed == "-inf" || trimmed == "inf" || trimmed == "-oo")
    {
        outDb = kFaderMinDb;
        return true;
    }
    bool hasDigit = false;
    for (int i = 0; i < trimmed.length(); ++i)
        if (juce::CharacterFunctions::isDigit(trimmed[i]))
            hasDigit = true;
    if (!hasDigit)
        return false;
    const float parsed = trimmed.getFloatValue();
    if (!std::isfinite(parsed))
        return false;
    outDb = (parsed <= -96.0f) ? kFaderMinDb : std::clamp(parsed, kFaderMinDb, kFaderMaxDb);
    return true;
}

// High-contrast black or white label color based on WCAG relative luminance
inline juce::Colour contrastTextForColour(juce::Colour bg) noexcept
{
    const float r = bg.getFloatRed();
    const float g = bg.getFloatGreen();
    const float b = bg.getFloatBlue();
    const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    return (lum > 0.44f) ? juce::Colour(0xff0b0e14) : juce::Colour(0xfff8fafc);
}

inline const char* automationModeName(AutomationMode m) noexcept
{
    switch (m)
    {
        case AutomationMode::Off:   return "Off";
        case AutomationMode::Read:  return "Read";
        case AutomationMode::Touch: return "Touch";
        case AutomationMode::Latch: return "Latch";
        case AutomationMode::Write: return "Write";
    }
    return "Off";
}

inline const char* panLawName(PanLaw law) noexcept
{
    switch (law)
    {
        case PanLaw::ZeroDb:     return "0 dB";
        case PanLaw::Minus3Db:   return "-3 dB";
        case PanLaw::Minus4_5Db: return "-4.5 dB";
        case PanLaw::Minus6Db:   return "-6 dB";
    }
    return "-3 dB";
}

inline const char* busMixFxName(BusMixFxType fx) noexcept
{
    switch (fx)
    {
        case BusMixFxType::None:        return "Mix FX: Off";
        case BusMixFxType::ConsoleTube: return "Console Tube";
        case BusMixFxType::TapeWarmth:  return "Tape Warmth";
        case BusMixFxType::AnalogBus:   return "Analog Bus";
    }
    return "Mix FX: Off";
}

} // namespace mixer_math
} // namespace sluga
