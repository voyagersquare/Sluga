#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace sluga
{

namespace theme
{
inline const juce::Colour bgDarkest      { 0xff0f1217 };
inline const juce::Colour bgPanel        { 0xff161a22 };
inline const juce::Colour bgSurface      { 0xff1d232e };
inline const juce::Colour bgElevated     { 0xff252c3a };
inline const juce::Colour bgCard         { 0xff1a202b };
inline const juce::Colour borderSubtle   { 0xff2b3344 };
inline const juce::Colour borderStrong   { 0xff3b465c };
inline const juce::Colour textPrimary    { 0xffeef2f8 };
inline const juce::Colour textSecondary  { 0xff9aa6ba };
inline const juce::Colour textMuted      { 0xff657186 };

inline const juce::Colour accentAmber    { 0xfff59e0b }; // Ableton Live / Fender Tweed warm amber
inline const juce::Colour accentCyan     { 0xff38bdf8 }; // Studio Pro crisp cyan
inline const juce::Colour accentGreen    { 0xff22c55e }; // Play / Signal active
inline const juce::Colour accentRed      { 0xffef4444 }; // Record / Clipping
inline const juce::Colour accentViolet   { 0xffa78bfa }; // MIDI / Modulation
inline const juce::Colour accentSolo     { 0xfffacc15 }; // Solo yellow
inline const juce::Colour accentMute     { 0xfff97316 }; // Mute orange
} // namespace theme

class SlugaLookAndFeel : public juce::LookAndFeel_V4
{
public:
    SlugaLookAndFeel();

    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float rotaryStartAngle, float rotaryEndAngle,
                          juce::Slider& slider) override;

    void drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float minSliderPos, float maxSliderPos,
                          juce::Slider::SliderStyle style, juce::Slider& slider) override;

    void drawButtonBackground(juce::Graphics& g, juce::Button& button,
                              const juce::Colour& backgroundColour,
                              bool shouldDrawButtonAsHighlighted,
                              bool shouldDrawButtonAsDown) override;

    void drawComboBox(juce::Graphics& g, int width, int height, bool isButtonDown,
                      int buttonX, int buttonY, int buttonW, int buttonH,
                      juce::ComboBox& box) override;

    static void drawStereoMeter(juce::Graphics& g, juce::Rectangle<float> bounds,
                                float peakL, float peakR, float rmsL, float rmsR,
                                bool vertical = true);
};

} // namespace sluga
