#include "ui/SlugaLookAndFeel.h"

#include <algorithm>
#include <cmath>

namespace sluga
{

SlugaLookAndFeel::SlugaLookAndFeel()
{
    setColour(juce::ResizableWindow::backgroundColourId, theme::bgDarkest);
    setColour(juce::TextButton::buttonColourId, theme::bgElevated);
    setColour(juce::TextButton::buttonOnColourId, theme::accentAmber);
    setColour(juce::TextButton::textColourOffId, theme::textPrimary);
    setColour(juce::TextButton::textColourOnId, theme::bgDarkest);
    setColour(juce::ComboBox::backgroundColourId, theme::bgSurface);
    setColour(juce::ComboBox::outlineColourId, theme::borderSubtle);
    setColour(juce::ComboBox::textColourId, theme::textPrimary);
    setColour(juce::ComboBox::arrowColourId, theme::textSecondary);
    setColour(juce::PopupMenu::backgroundColourId, theme::bgSurface);
    setColour(juce::PopupMenu::textColourId, theme::textPrimary);
    setColour(juce::PopupMenu::highlightedBackgroundColourId, theme::accentCyan.withAlpha(0.25f));
    setColour(juce::PopupMenu::highlightedTextColourId, theme::textPrimary);
    setColour(juce::TextEditor::backgroundColourId, theme::bgDarkest);
    setColour(juce::TextEditor::textColourId, theme::textPrimary);
    setColour(juce::TextEditor::outlineColourId, theme::borderSubtle);
    setColour(juce::TextEditor::focusedOutlineColourId, theme::accentCyan);
    setColour(juce::Slider::textBoxTextColourId, theme::textPrimary);
    setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour(juce::Label::textColourId, theme::textPrimary);
    setColour(juce::ScrollBar::thumbColourId, theme::borderStrong);
}

void SlugaLookAndFeel::drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                                        float sliderPos, float rotaryStartAngle, float rotaryEndAngle,
                                        juce::Slider& slider)
{
    const auto bounds = juce::Rectangle<float>(static_cast<float>(x), static_cast<float>(y),
                                               static_cast<float>(width), static_cast<float>(height)).reduced(3.0f);
    const float radius = std::min(bounds.getWidth(), bounds.getHeight()) * 0.5f;
    const auto centre = bounds.getCentre();
    const float angle = rotaryStartAngle + sliderPos * (rotaryEndAngle - rotaryStartAngle);

    // Track arc
    juce::Path bgArc;
    bgArc.addCentredArc(centre.x, centre.y, radius - 2.0f, radius - 2.0f, 0.0f, rotaryStartAngle, rotaryEndAngle, true);
    g.setColour(theme::bgDarkest);
    g.strokePath(bgArc, juce::PathStrokeType(3.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // Value arc
    const auto accent = slider.findColour(juce::Slider::rotarySliderFillColourId).isTransparent()
        ? theme::accentCyan
        : slider.findColour(juce::Slider::rotarySliderFillColourId);
    juce::Path valArc;
    valArc.addCentredArc(centre.x, centre.y, radius - 2.0f, radius - 2.0f, 0.0f, rotaryStartAngle, angle, true);
    g.setColour(slider.isEnabled() ? accent : theme::textMuted);
    g.strokePath(valArc, juce::PathStrokeType(3.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // Machined metallic cap
    const float capR = std::max(4.0f, radius - 6.0f);
    juce::ColourGradient grad(theme::bgElevated.brighter(0.14f), centre.x, centre.y - capR,
                              theme::bgDarkest.brighter(0.08f), centre.x, centre.y + capR, false);
    g.setGradientFill(grad);
    g.fillEllipse(centre.x - capR, centre.y - capR, capR * 2.0f, capR * 2.0f);

    g.setColour(theme::borderStrong);
    g.drawEllipse(centre.x - capR, centre.y - capR, capR * 2.0f, capR * 2.0f, 1.0f);

    // Pointer indicator
    juce::Path pointer;
    pointer.addRoundedRectangle(-1.3f, -capR + 2.0f, 2.6f, capR * 0.58f, 1.2f);
    pointer.applyTransform(juce::AffineTransform::rotation(angle).translated(centre.x, centre.y));
    g.setColour(theme::textPrimary);
    g.fillPath(pointer);
}

void SlugaLookAndFeel::drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height,
                                        float sliderPos, float /*minSliderPos*/, float /*maxSliderPos*/,
                                        juce::Slider::SliderStyle style, juce::Slider& slider)
{
    const auto bounds = juce::Rectangle<float>(static_cast<float>(x), static_cast<float>(y),
                                               static_cast<float>(width), static_cast<float>(height));
    const auto accent = slider.findColour(juce::Slider::trackColourId).isTransparent()
        ? theme::accentCyan
        : slider.findColour(juce::Slider::trackColourId);

    if (style == juce::Slider::LinearVertical)
    {
        // Recessed console fader slot
        const float slotW = 5.0f;
        const auto slot = juce::Rectangle<float>(bounds.getCentreX() - slotW * 0.5f, bounds.getY() + 6.0f,
                                                 slotW, bounds.getHeight() - 12.0f);
        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(slot, 2.5f);
        g.setColour(theme::borderSubtle);
        g.drawRoundedRectangle(slot, 2.5f, 1.0f);

        // Filled level below thumb
        const auto fillRect = juce::Rectangle<float>(slot.getX() + 1.0f, sliderPos,
                                                     slot.getWidth() - 2.0f, std::max(0.0f, slot.getBottom() - sliderPos));
        g.setColour(accent.withAlpha(0.75f));
        g.fillRoundedRectangle(fillRect, 1.5f);

        // Machined Studio Pro fader cap
        const float capW = std::min(26.0f, bounds.getWidth() - 2.0f);
        const float capH = 16.0f;
        const auto cap = juce::Rectangle<float>(bounds.getCentreX() - capW * 0.5f, sliderPos - capH * 0.5f, capW, capH);
        juce::ColourGradient capGrad(juce::Colour(0xff4a5568), cap.getX(), cap.getY(),
                                     juce::Colour(0xff262e3d), cap.getX(), cap.getBottom(), false);
        g.setGradientFill(capGrad);
        g.fillRoundedRectangle(cap, 3.0f);
        g.setColour(theme::borderStrong.brighter(0.2f));
        g.drawRoundedRectangle(cap, 3.0f, 1.0f);

        // Center indicator line
        g.setColour(theme::accentAmber);
        g.fillRect(cap.getX() + 3.0f, cap.getCentreY() - 0.8f, cap.getWidth() - 6.0f, 1.6f);
    }
    else if (style == juce::Slider::LinearBar)
    {
        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(bounds.reduced(0.5f), 4.0f);
        const float fillW = std::clamp(sliderPos - bounds.getX(), 0.0f, bounds.getWidth());
        g.setColour(accent);
        g.fillRoundedRectangle(bounds.getX() + 1.0f, bounds.getY() + 1.0f, std::max(0.0f, fillW - 2.0f), bounds.getHeight() - 2.0f, 3.0f);
        g.setColour(theme::borderStrong);
        g.drawRoundedRectangle(bounds.reduced(0.5f), 4.0f, 1.0f);
    }
    else
    {
        const float slotH = 5.0f;
        const auto slot = juce::Rectangle<float>(bounds.getX() + 4.0f, bounds.getCentreY() - slotH * 0.5f,
                                                 bounds.getWidth() - 8.0f, slotH);
        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(slot, 2.5f);

        const auto fillRect = juce::Rectangle<float>(slot.getX(), slot.getY(),
                                                     std::max(0.0f, sliderPos - slot.getX()), slotH);
        g.setColour(accent);
        g.fillRoundedRectangle(fillRect, 2.5f);

        const auto thumb = juce::Rectangle<float>(sliderPos - 5.0f, bounds.getCentreY() - 6.0f, 10.0f, 12.0f);
        g.setColour(theme::textPrimary);
        g.fillRoundedRectangle(thumb, 2.5f);
    }
}

void SlugaLookAndFeel::drawButtonBackground(juce::Graphics& g, juce::Button& button,
                                            const juce::Colour& backgroundColour,
                                            bool shouldDrawButtonAsHighlighted,
                                            bool shouldDrawButtonAsDown)
{
    auto bounds = button.getLocalBounds().toFloat().reduced(0.5f);
    auto col = backgroundColour;
    if (shouldDrawButtonAsDown)
        col = col.darker(0.18f);
    else if (shouldDrawButtonAsHighlighted)
        col = col.brighter(0.10f);

    g.setColour(col);
    g.fillRoundedRectangle(bounds, 4.0f);

    g.setColour(button.getToggleState() ? col.brighter(0.35f) : theme::borderSubtle);
    g.drawRoundedRectangle(bounds, 4.0f, 1.0f);
}

void SlugaLookAndFeel::drawComboBox(juce::Graphics& g, int width, int height, bool /*isButtonDown*/,
                                    int /*buttonX*/, int /*buttonY*/, int /*buttonW*/, int /*buttonH*/,
                                    juce::ComboBox& box)
{
    const auto bounds = juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)).reduced(0.5f);
    g.setColour(box.findColour(juce::ComboBox::backgroundColourId));
    g.fillRoundedRectangle(bounds, 4.0f);
    g.setColour(box.hasKeyboardFocus(true) ? theme::accentCyan : theme::borderSubtle);
    g.drawRoundedRectangle(bounds, 4.0f, 1.0f);

    juce::Path arrow;
    const float ax = static_cast<float>(width) - 13.0f;
    const float ay = static_cast<float>(height) * 0.5f - 2.0f;
    arrow.startNewSubPath(ax, ay);
    arrow.lineTo(ax + 4.0f, ay + 4.5f);
    arrow.lineTo(ax + 8.0f, ay);
    g.setColour(theme::textSecondary);
    g.strokePath(arrow, juce::PathStrokeType(1.5f));
}

void SlugaLookAndFeel::drawStereoMeter(juce::Graphics& g, juce::Rectangle<float> bounds,
                                       float peakL, float peakR, float rmsL, float rmsR,
                                       bool vertical)
{
    auto linToNorm = [](float lin) -> float {
        if (lin <= 1e-5f) return 0.0f;
        const float db = 20.0f * std::log10(lin);
        return std::clamp((db + 54.0f) / 57.0f, 0.0f, 1.0f);
    };

    const float nPeakL = linToNorm(peakL);
    const float nPeakR = linToNorm(peakR);
    const float nRmsL = linToNorm(rmsL);
    const float nRmsR = linToNorm(rmsR);

    g.setColour(theme::bgDarkest);
    g.fillRoundedRectangle(bounds, 2.0f);

    auto drawBar = [&](juce::Rectangle<float> r, float pk, float rms) {
        if (vertical)
        {
            const float h = r.getHeight();
            const float pkH = h * pk;
            const float rmsH = h * rms;
            if (pkH > 0.5f)
            {
                juce::ColourGradient grad(theme::accentGreen, r.getX(), r.getBottom(),
                                          theme::accentRed, r.getX(), r.getY(), false);
                grad.addColour(0.72, theme::accentGreen);
                grad.addColour(0.88, theme::accentAmber);
                g.setGradientFill(grad);
                g.fillRect(r.getX(), r.getBottom() - pkH, r.getWidth(), pkH);
            }
            if (rmsH > 0.5f)
            {
                g.setColour(juce::Colours::white.withAlpha(0.22f));
                g.fillRect(r.getX(), r.getBottom() - rmsH, r.getWidth(), rmsH);
            }
        }
        else
        {
            const float w = r.getWidth();
            const float pkW = w * pk;
            if (pkW > 0.5f)
            {
                juce::ColourGradient grad(theme::accentGreen, r.getX(), r.getY(),
                                          theme::accentRed, r.getRight(), r.getY(), false);
                grad.addColour(0.72, theme::accentGreen);
                grad.addColour(0.88, theme::accentAmber);
                g.setGradientFill(grad);
                g.fillRect(r.getX(), r.getY(), pkW, r.getHeight());
            }
        }
    };

    const auto inner = bounds.reduced(1.5f);
    if (vertical)
    {
        const float halfW = (inner.getWidth() - 1.5f) * 0.5f;
        drawBar({ inner.getX(), inner.getY(), halfW, inner.getHeight() }, nPeakL, nRmsL);
        drawBar({ inner.getX() + halfW + 1.5f, inner.getY(), halfW, inner.getHeight() }, nPeakR, nRmsR);
    }
    else
    {
        const float halfH = (inner.getHeight() - 1.5f) * 0.5f;
        drawBar({ inner.getX(), inner.getY(), inner.getWidth(), halfH }, nPeakL, nRmsL);
        drawBar({ inner.getX(), inner.getY() + halfH + 1.5f, inner.getWidth(), halfH }, nPeakR, nRmsR);
    }

    g.setColour(theme::borderSubtle);
    g.drawRoundedRectangle(bounds, 2.0f, 0.8f);
}

} // namespace sluga
