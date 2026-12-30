#include "ui/ConsoleMixerView.h"
#include "ui/SlugaLookAndFeel.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace sluga
{

namespace
{

constexpr int kToolColWidth = 42;
constexpr int kChannelListWidth = 170;
constexpr int kWideStripWidth = 112;
constexpr int kNarrowStripWidth = 70;
constexpr int kMainStripWidth = 166;
constexpr int kListenStripWidth = 76;

uint32_t filterBitForTrackType(TrackType t) noexcept
{
    switch (t)
    {
        case TrackType::Audio:
        case TrackType::Guitar:
            return kFilterAudio;
        case TrackType::Midi:
        case TrackType::Drum:
            return kFilterInstrument;
        case TrackType::Bus:
            return kFilterBus;
        case TrackType::Fx:
            return kFilterFx;
        case TrackType::Vca:
            return kFilterVca;
        case TrackType::Aux:
            return kFilterAux;
    }
    return kFilterAudio;
}

const char* shortTypeTag(TrackType t) noexcept
{
    switch (t)
    {
        case TrackType::Audio:  return "AUD";
        case TrackType::Guitar: return "GTR";
        case TrackType::Midi:   return "INS";
        case TrackType::Drum:   return "DRM";
        case TrackType::Bus:    return "BUS";
        case TrackType::Fx:     return "FX";
        case TrackType::Vca:    return "VCA";
        case TrackType::Aux:    return "AUX";
    }
    return "AUD";
}

juce::Colour faderCapColourForType(TrackType t) noexcept
{
    switch (t)
    {
        case TrackType::Bus:    return juce::Colour(0xff3b82f6); // Blue fader for Bus
        case TrackType::Fx:     return juce::Colour(0xff8b5cf6); // Violet fader for FX
        case TrackType::Vca:    return juce::Colour(0xfff59e0b); // Amber fader for VCA
        case TrackType::Aux:    return juce::Colour(0xff10b981); // Emerald fader for Aux
        case TrackType::Audio:
        case TrackType::Guitar:
        case TrackType::Midi:
        case TrackType::Drum:
        default:                return juce::Colour(0xffb8c2d1); // Studio grey fader for Audio & Instrument
    }
}

juce::Colour automationColour(AutomationMode m) noexcept
{
    switch (m)
    {
        case AutomationMode::Off:   return theme::textMuted;
        case AutomationMode::Read:  return theme::accentGreen;
        case AutomationMode::Touch: return theme::accentAmber;
        case AutomationMode::Latch: return theme::accentMute;
        case AutomationMode::Write: return theme::accentRed;
    }
    return theme::textMuted;
}

float linearToMeterNorm(float lin) noexcept
{
    if (!std::isfinite(lin) || lin <= 1.0e-5f)
        return 0.0f;
    const float db = 20.0f * std::log10(lin);
    // Map -60 dB .. +10 dB aligned with fader scale
    return mixer_math::dbToFaderNorm(std::clamp(db, -60.0f, 10.0f));
}

juce::String formatPeakDb(float lin)
{
    if (!std::isfinite(lin) || lin <= 1.0e-5f)
        return "-inf";
    const float db = 20.0f * std::log10(lin);
    return (db >= 0.0f ? "+" : "") + juce::String(db, 1);
}

juce::String formatLufs(float lufs)
{
    if (!std::isfinite(lufs) || lufs <= -69.5f)
        return "-inf";
    return juce::String(lufs, 1);
}

void drawTrackTypeIcon(juce::Graphics& g, juce::Rectangle<float> r, TrackType type, juce::Colour col)
{
    g.setColour(col);
    const auto c = r.reduced(1.5f);
    switch (type)
    {
        case TrackType::Audio:
        case TrackType::Guitar:
        {
            // Waveform icon
            const float midY = c.getCentreY();
            const float xs[5] = { 0.1f, 0.3f, 0.5f, 0.7f, 0.9f };
            const float hs[5] = { 0.35f, 0.85f, 0.55f, 0.95f, 0.40f };
            for (int i = 0; i < 5; ++i)
            {
                const float x = c.getX() + c.getWidth() * xs[i];
                const float h = c.getHeight() * 0.48f * hs[i];
                g.drawLine(x, midY - h, x, midY + h, 1.3f);
            }
            break;
        }
        case TrackType::Midi:
        {
            // Piano keys icon
            g.drawRect(c, 1.0f);
            for (int i = 1; i <= 2; ++i)
            {
                const float x = c.getX() + c.getWidth() * (static_cast<float>(i) / 3.0f);
                g.fillRect(x - 1.2f, c.getY(), 2.4f, c.getHeight() * 0.6f);
            }
            break;
        }
        case TrackType::Drum:
        {
            // 2x2 pad grid icon
            const float hw = c.getWidth() * 0.42f;
            const float hh = c.getHeight() * 0.42f;
            g.fillRect(c.getX(), c.getY(), hw, hh);
            g.fillRect(c.getRight() - hw, c.getY(), hw, hh);
            g.fillRect(c.getX(), c.getBottom() - hh, hw, hh);
            g.fillRect(c.getRight() - hw, c.getBottom() - hh, hw, hh);
            break;
        }
        case TrackType::Bus:
        {
            // Merging bus arrows
            g.drawLine(c.getX(), c.getY() + 1.5f, c.getCentreX(), c.getCentreY(), 1.3f);
            g.drawLine(c.getX(), c.getBottom() - 1.5f, c.getCentreX(), c.getCentreY(), 1.3f);
            g.drawLine(c.getCentreX(), c.getCentreY(), c.getRight(), c.getCentreY(), 1.5f);
            break;
        }
        case TrackType::Fx:
        {
            // Sparkle star for FX return
            g.drawLine(c.getCentreX(), c.getY(), c.getCentreX(), c.getBottom(), 1.3f);
            g.drawLine(c.getX(), c.getCentreY(), c.getRight(), c.getCentreY(), 1.3f);
            g.drawLine(c.getX() + 1.5f, c.getY() + 1.5f, c.getRight() - 1.5f, c.getBottom() - 1.5f, 1.0f);
            g.drawLine(c.getRight() - 1.5f, c.getY() + 1.5f, c.getX() + 1.5f, c.getBottom() - 1.5f, 1.0f);
            break;
        }
        case TrackType::Vca:
        {
            // Linked fader diamond
            juce::Path p;
            p.startNewSubPath(c.getCentreX(), c.getY());
            p.lineTo(c.getRight(), c.getCentreY());
            p.lineTo(c.getCentreX(), c.getBottom());
            p.lineTo(c.getX(), c.getCentreY());
            p.closeSubPath();
            g.strokePath(p, juce::PathStrokeType(1.3f));
            break;
        }
        case TrackType::Aux:
        {
            // External input circle + arrow
            g.drawEllipse(c.reduced(1.5f), 1.3f);
            g.fillEllipse(c.getCentreX() - 1.5f, c.getCentreY() - 1.5f, 3.0f, 3.0f);
            break;
        }
    }
}

void drawConsoleMeter(juce::Graphics& g,
                      juce::Rectangle<float> bounds,
                      float peakL, float peakR,
                      float holdL, float holdR,
                      float rmsL, float rmsR,
                      bool clipL, bool clipR,
                      bool showRms,
                      juce::Rectangle<float>* outClipRect = nullptr)
{
    if (bounds.getWidth() < 4.0f || bounds.getHeight() < 16.0f)
        return;

    // Top red overload LED (clickable to clear!)
    const float ledH = 6.0f;
    auto clipBox = bounds.removeFromTop(ledH);
    if (outClipRect != nullptr)
        *outClipRect = clipBox;

    const float halfW = (clipBox.getWidth() - 1.0f) * 0.5f;
    g.setColour(clipL ? theme::accentRed : theme::bgDarkest.brighter(0.08f));
    g.fillRect(clipBox.getX(), clipBox.getY(), halfW, ledH - 1.0f);
    g.setColour(clipR ? theme::accentRed : theme::bgDarkest.brighter(0.08f));
    g.fillRect(clipBox.getX() + halfW + 1.0f, clipBox.getY(), halfW, ledH - 1.0f);

    bounds.removeFromTop(1.0f);
    g.setColour(theme::bgDarkest);
    g.fillRoundedRectangle(bounds, 1.5f);

    auto drawBar = [&](juce::Rectangle<float> r, float pk, float hold, float rms) {
        const float pkNorm = linearToMeterNorm(pk);
        const float holdNorm = linearToMeterNorm(hold);
        const float rmsNorm = linearToMeterNorm(rms);

        if (pkNorm > 0.002f)
        {
            const float fillH = r.getHeight() * pkNorm;
            auto fillR = r.withTop(r.getBottom() - fillH);
            juce::ColourGradient grad(theme::accentGreen, r.getX(), r.getBottom(),
                                      theme::accentRed, r.getX(), r.getY(), false);
            grad.addColour(0.62, theme::accentGreen);
            grad.addColour(0.75, theme::accentAmber);
            grad.addColour(0.92, theme::accentRed);
            g.setGradientFill(grad);
            g.fillRect(fillR);
        }

        if (showRms && rmsNorm > 0.002f)
        {
            const float rmsH = r.getHeight() * rmsNorm;
            auto rmsRect = r.withTop(r.getBottom() - rmsH).reduced(r.getWidth() > 4.0f ? 1.0f : 0.0f, 0.0f);
            g.setColour(juce::Colours::white.withAlpha(0.32f));
            g.fillRect(rmsRect);
        }

        if (holdNorm > 0.01f)
        {
            const float y = r.getBottom() - r.getHeight() * holdNorm;
            g.setColour(hold >= 0.99f ? theme::accentRed : theme::textPrimary.withAlpha(0.9f));
            g.fillRect(r.getX(), y - 0.75f, r.getWidth(), 1.5f);
        }
    };

    const auto inner = bounds.reduced(1.0f);
    const float barW = std::max(1.5f, (inner.getWidth() - 1.0f) * 0.5f);
    drawBar({ inner.getX(), inner.getY(), barW, inner.getHeight() }, peakL, holdL, rmsL);
    drawBar({ inner.getX() + barW + 1.0f, inner.getY(), barW, inner.getHeight() }, peakR, holdR, rmsR);
}

void drawStudioFaderCap(juce::Graphics& g,
                        juce::Rectangle<float> trackRect,
                        float valueDb,
                        juce::Colour capColour)
{
    const float norm = mixer_math::dbToFaderNorm(valueDb);
    const float trackX = trackRect.getCentreX();

    // Recessed fader slot
    g.setColour(theme::bgDarkest);
    g.fillRoundedRectangle(trackX - 2.0f, trackRect.getY(), 4.0f, trackRect.getHeight(), 1.5f);
    g.setColour(theme::borderSubtle.withAlpha(0.6f));
    g.drawRoundedRectangle(trackX - 2.0f, trackRect.getY(), 4.0f, trackRect.getHeight(), 1.5f, 0.75f);

    // 0 dB unity notch highlight
    const float zeroY = trackRect.getBottom() - trackRect.getHeight() * kFaderUnityNorm;
    g.setColour(theme::accentAmber.withAlpha(0.75f));
    g.fillRect(trackX - 7.0f, zeroY - 0.5f, 14.0f, 1.0f);

    // Hardware fader cap
    const float capH = 22.0f;
    const float capW = std::min(trackRect.getWidth() - 2.0f, 22.0f);
    const float travel = std::max(1.0f, trackRect.getHeight() - capH);
    const float centerY = (trackRect.getBottom() - capH * 0.5f) - norm * travel;
    juce::Rectangle<float> cap(trackX - capW * 0.5f, centerY - capH * 0.5f, capW, capH);

    // Subtle drop shadow
    g.setColour(juce::Colours::black.withAlpha(0.45f));
    g.fillRoundedRectangle(cap.translated(0.0f, 2.0f), 2.5f);

    // Metallic bevel gradient
    juce::ColourGradient grad(capColour.brighter(0.22f), cap.getX(), cap.getY(),
                              capColour.darker(0.32f), cap.getX(), cap.getBottom(), false);
    grad.addColour(0.48, capColour);
    grad.addColour(0.52, capColour.darker(0.18f));
    g.setGradientFill(grad);
    g.fillRoundedRectangle(cap, 2.5f);

    g.setColour(capColour.brighter(0.35f).withAlpha(0.6f));
    g.drawRoundedRectangle(cap, 2.5f, 0.8f);

    // High-contrast center pointer line
    g.setColour(juce::Colour(0xff0b0e14));
    g.fillRect(cap.getX() + 1.5f, cap.getCentreY() - 1.0f, cap.getWidth() - 3.0f, 2.0f);
}

void drawFaderScaleTicks(juce::Graphics& g, juce::Rectangle<float> ticksRect, bool drawNumbers)
{
    static constexpr float kTicksDb[7] = { 10.0f, 0.0f, -6.0f, -12.0f, -24.0f, -36.0f, -48.0f };
    const float capHalf = 11.0f;
    const float travel = std::max(1.0f, ticksRect.getHeight() - capHalf * 2.0f);

    g.setFont(juce::Font(juce::FontOptions(8.2f)));
    float lastLabelY = -1000.0f;
    for (float db : kTicksDb)
    {
        const float norm = mixer_math::dbToFaderNorm(db);
        const float y = (ticksRect.getBottom() - capHalf) - norm * travel;
        const bool isZero = std::abs(db) < 0.01f;
        g.setColour(isZero ? theme::accentAmber : theme::textMuted.withAlpha(0.75f));
        g.fillRect(ticksRect.getRight() - (isZero ? 5.0f : 3.0f), y - 0.5f, isZero ? 5.0f : 3.0f, 1.0f);

        if (drawNumbers && (y - lastLabelY >= 9.5f || isZero))
        {
            const juce::String lbl = juce::String(static_cast<int>(db));
            g.drawText(lbl,
                       static_cast<int>(ticksRect.getX()),
                       static_cast<int>(y) - 5,
                       static_cast<int>(ticksRect.getWidth()) - 5,
                       10,
                       juce::Justification::centredRight,
                       false);
            lastLabelY = y;
        }
    }
}

struct StripGeometry
{
    juce::Rectangle<int> bounds;
    juce::Rectangle<int> topBar;
    juce::Rectangle<int> mixFxBar; // Bus Mix FX at top
    juce::Rectangle<int> insertsHeader;
    juce::Rectangle<int> insertsBypassBtn;
    juce::Rectangle<int> insertsMenuBtn;
    juce::Rectangle<int> insertsAddBtn;
    juce::Rectangle<int> insertsList;
    juce::Rectangle<int> sendsHeader;
    juce::Rectangle<int> sendsAddBtn;
    juce::Rectangle<int> sendsList;
    juce::Rectangle<int> ioSection;
    juce::Rectangle<int> ioInputRect;
    juce::Rectangle<int> ioOutputRect;
    juce::Rectangle<int> panRect;
    juce::Rectangle<int> btnM, btnS, btnR, btnI;
    juce::Rectangle<int> dbRect;
    juce::Rectangle<int> faderBay;
    juce::Rectangle<int> ticksRect;
    juce::Rectangle<int> faderTrack;
    juce::Rectangle<int> meterRect;
    juce::Rectangle<int> groupPill;
    juce::Rectangle<int> autoRect;
    juce::Rectangle<int> indexRow;
    juce::Rectangle<int> nameRect;
    int insertRowHeight = 16;
    int sendRowHeight = 16;
    bool showSends = false;
    bool showInserts = false;
    bool compactInsertsOnly = false;
};

StripGeometry computeStripGeometry(juce::Rectangle<int> bounds,
                                   const Track& track,
                                   bool showIo,
                                   bool narrow)
{
    StripGeometry g;
    g.bounds = bounds;
    auto inner = bounds.reduced(3, 0);
    g.topBar = juce::Rectangle<int>(bounds.getX() + 1, bounds.getY(), bounds.getWidth() - 2, 4);
    inner.removeFromTop(5);

    // 1. Reserve ALWAYS-VISIBLE bottom sections first (aligned horizontally across ALL channel types!)
    g.nameRect = inner.removeFromBottom(22);
    inner.removeFromBottom(2);
    g.indexRow = inner.removeFromBottom(15);
    inner.removeFromBottom(1);
    g.autoRect = inner.removeFromBottom(16);
    inner.removeFromBottom(2);

    const int fixedMidH = 18 + 2 + 34 + 2 + 18 + 2; // pan(18) + buttons(34) + dB(18) + gaps
    const int minFaderH = (bounds.getHeight() < 210) ? 58 : 96;
    const int preferredFaderH = std::clamp(static_cast<int>(bounds.getHeight() * 0.36f), minFaderH, 162);

    // Compute unified faderH across ALL strip types so Pan, M/S/R/I, dB, and 0 dB fader line stay perfectly level!
    const int availableAboveFixed = std::max(0, inner.getHeight() - fixedMidH - minFaderH);
    const int ioNeed = (showIo && availableAboveFixed >= 34) ? 34 : 0;
    const int budgetWithPreferred = std::max(0, inner.getHeight() - fixedMidH - preferredFaderH - ioNeed);

    int faderH = preferredFaderH;
    int topRackH = budgetWithPreferred;
    if (budgetWithPreferred < 92 && (availableAboveFixed - ioNeed) >= 92)
    {
        topRackH = 92;
        faderH = std::max(minFaderH, inner.getHeight() - fixedMidH - ioNeed - topRackH);
    }
    else if (budgetWithPreferred < 18)
    {
        topRackH = std::max(0, availableAboveFixed - ioNeed);
        faderH = std::max(minFaderH, inner.getHeight() - fixedMidH - ioNeed - topRackH);
    }

    // Carve bottom-up: faderBay -> dB -> 2x2 M/S/R/I -> Pan -> I/O (identical Y across all strips!)
    g.faderBay = inner.removeFromBottom(std::min(faderH, std::max(minFaderH, inner.getHeight() - fixedMidH)));
    inner.removeFromBottom(2);
    g.dbRect = inner.removeFromBottom(18);
    inner.removeFromBottom(2);

    auto btnGrid = inner.removeFromBottom(34);
    auto topBtns = btnGrid.removeFromTop(16);
    btnGrid.removeFromTop(2);
    auto botBtns = btnGrid;
    const int halfBtnW = (topBtns.getWidth() - 2) / 2;
    g.btnM = topBtns.removeFromLeft(halfBtnW);
    topBtns.removeFromLeft(2);
    g.btnS = topBtns;
    g.btnR = botBtns.removeFromLeft(halfBtnW);
    botBtns.removeFromLeft(2);
    g.btnI = botBtns;

    inner.removeFromBottom(2);
    g.panRect = inner.removeFromBottom(18);
    inner.removeFromBottom(2);

    // Top-down inside remaining top rack: Bus Mix FX -> Inserts -> Sends -> I/O
    if (track.type != TrackType::Vca)
    {
        if (showIo && inner.getHeight() >= 34)
        {
            g.ioSection = inner.removeFromBottom(34);
            g.ioInputRect = g.ioSection.withHeight(16);
            g.ioOutputRect = g.ioSection.withTrimmedTop(18).withHeight(16);
            inner.removeFromBottom(2);
        }

        if (track.type == TrackType::Bus && inner.getHeight() >= 18)
        {
            g.mixFxBar = inner.removeFromTop(18);
            inner.removeFromTop(2);
        }

        const int remH = inner.getHeight();
        if (remH >= 84)
        {
            // Full studio console height: both Inserts and Sends visible
            const int sendsH = std::clamp(static_cast<int>(remH * 0.42f), 36, 84);
            auto sArea = inner.removeFromBottom(sendsH);
            g.sendsHeader = sArea.removeFromTop(15);
            g.sendsAddBtn = g.sendsHeader.withLeft(g.sendsHeader.getRight() - 16);
            g.sendsList = sArea;
            inner.removeFromBottom(2);
            g.showSends = true;
            g.showInserts = true;
        }
        else if (remH >= 34)
        {
            // Compact Rule #1: FIRST hide Sends, shrink Inserts!
            g.showSends = false;
            g.showInserts = true;
        }
        else if (remH >= 16)
        {
            g.showSends = false;
            g.showInserts = true;
            g.compactInsertsOnly = true;
        }

        if (g.showInserts && inner.getHeight() >= 15)
        {
            g.insertsHeader = inner.removeFromTop(16);
            auto hdr = g.insertsHeader;
            g.insertsAddBtn = hdr.removeFromRight(16);
            g.insertsMenuBtn = hdr.removeFromRight(14);
            g.insertsBypassBtn = hdr.removeFromLeft(16);
            if (!g.compactInsertsOnly)
                g.insertsList = inner;
        }
    }

    // Sub-layout of Fader Bay: Group indicator pill at bottom, then [Ticks | Fader | Meter]
    auto fb = g.faderBay;
    g.groupPill = fb.removeFromBottom(12);
    fb.removeFromBottom(2);

    const int meterW = narrow ? 12 : 16;
    const int ticksW = narrow ? 7 : 22;
    g.meterRect = fb.removeFromRight(meterW);
    fb.removeFromRight(2);
    g.ticksRect = fb.removeFromLeft(ticksW);
    g.faderTrack = fb;

    return g;
}

} // namespace

// =============================================================================
// 60 FPS Meter Ballistics (Instant Attack, Smooth Decay, Peak-Hold, Overload)
// =============================================================================
void ConsoleMixerView::MeterBallistics::update60Fps(const MeterSnapshot& raw) noexcept
{
    // Instant rise, smooth ~18 dB/s fall at 60 fps (0.966 per frame)
    if (raw.peakL >= dispPeakL)
        dispPeakL = raw.peakL;
    else
        dispPeakL *= 0.945f;

    if (raw.peakR >= dispPeakR)
        dispPeakR = raw.peakR;
    else
        dispPeakR *= 0.945f;

    if (dispPeakL < 1.0e-5f) dispPeakL = 0.0f;
    if (dispPeakR < 1.0e-5f) dispPeakR = 0.0f;

    // Peak-hold line (holds ~1.2 s = 72 frames @ 60 fps, then smooth release)
    if (raw.peakL >= holdPeakL)
    {
        holdPeakL = raw.peakL;
        holdFramesL = 72;
    }
    else if (holdFramesL > 0)
    {
        --holdFramesL;
    }
    else
    {
        holdPeakL *= 0.97f;
        if (holdPeakL < 1.0e-5f) holdPeakL = 0.0f;
    }

    if (raw.peakR >= holdPeakR)
    {
        holdPeakR = raw.peakR;
        holdFramesR = 72;
    }
    else if (holdFramesR > 0)
    {
        --holdFramesR;
    }
    else
    {
        holdPeakR *= 0.97f;
        if (holdPeakR < 1.0e-5f) holdPeakR = 0.0f;
    }

    dispRmsL = dispRmsL * 0.72f + raw.rmsL * 0.28f;
    dispRmsR = dispRmsR * 0.72f + raw.rmsR * 0.28f;
    clipL = raw.clipL;
    clipR = raw.clipR;
}

// =============================================================================
// Left Narrow Tool Column (Close, Detach, I/O, Settings, Filter, Narrow/Wide, Channel List)
// =============================================================================
class ConsoleMixerView::ToolColumn : public juce::Component
{
public:
    class ToolBtn : public juce::Button
    {
    public:
        ToolBtn(const juce::String& labelText, const juce::String& tip, bool toggleable = false)
            : juce::Button(labelText), label(labelText)
        {
            setTooltip(tip);
            setClickingTogglesState(toggleable);
        }

        void setLabel(const juce::String& newLabel) { label = newLabel; repaint(); }
        void setActiveColour(juce::Colour col) { activeCol = col; repaint(); }

        void paintButton(juce::Graphics& g, bool hovered, bool down) override
        {
            const auto r = getLocalBounds().toFloat().reduced(0.5f);
            const bool on = getToggleState();
            juce::Colour bg = on ? activeCol : (down ? theme::bgElevated : (hovered ? theme::bgElevated.darker(0.15f) : theme::bgSurface));
            g.setColour(bg);
            g.fillRoundedRectangle(r, 3.0f);
            g.setColour(on ? activeCol.brighter(0.25f) : theme::borderSubtle);
            g.drawRoundedRectangle(r, 3.0f, 0.9f);
            g.setColour(on ? juce::Colour(0xff0b0e14) : theme::textPrimary);
            g.setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
            g.drawText(label, getLocalBounds(), juce::Justification::centred, false);
        }

    private:
        juce::String label;
        juce::Colour activeCol = theme::accentCyan;
    };

    explicit ToolColumn(ConsoleMixerView& ownerRef) : owner(ownerRef)
    {
        addAndMakeVisible(closeBtn);
        addAndMakeVisible(detachBtn);
        addAndMakeVisible(ioBtn);
        addAndMakeVisible(settingsBtn);
        addAndMakeVisible(filterBtn);
        addAndMakeVisible(widthBtn);
        addAndMakeVisible(listBtn);
        addAndMakeVisible(suspendGrpBtn);
        suspendGrpBtn.setActiveColour(theme::accentAmber);

        closeBtn.onClick = [this] {
            if (owner.onCloseRequested)
                owner.onCloseRequested();
        };
        detachBtn.onClick = [this] {
            if (owner.onDetachRequested)
                owner.onDetachRequested(!owner.isDetached());
        };
        ioBtn.onClick = [this] {
            const bool on = ioBtn.getToggleState();
            owner.audioEngine.mutateMixerFast([on](Project& p) { p.mixerSettings.showIoSection = on; }, false, false);
            owner.notifyProjectChanged();
        };
        settingsBtn.onClick = [this] { owner.showSettingsMenu(&settingsBtn); };
        filterBtn.onClick = [this] { owner.showFilterMenu(&filterBtn); };
        widthBtn.onClick = [this] {
            const bool narrow = widthBtn.getToggleState();
            owner.audioEngine.mutateMixerFast([narrow](Project& p) { p.mixerSettings.narrowChannels = narrow; }, false, false);
            owner.notifyProjectChanged();
        };
        listBtn.onClick = [this] {
            owner.showChannelListDrawer = listBtn.getToggleState();
            owner.resized();
        };
        suspendGrpBtn.onClick = [this] { owner.toggleSuspendGroups(); };
    }

    void syncButtons(const MixerSettings& ms, bool detached, bool listOpen)
    {
        detachBtn.setToggleState(detached, juce::dontSendNotification);
        detachBtn.setLabel(detached ? "DOCK" : "POP");
        ioBtn.setToggleState(ms.showIoSection, juce::dontSendNotification);
        filterBtn.setToggleState(ms.channelTypeFilterMask != kFilterAll, juce::dontSendNotification);
        widthBtn.setToggleState(ms.narrowChannels, juce::dontSendNotification);
        widthBtn.setLabel(ms.narrowChannels ? "NAR" : "WID");
        listBtn.setToggleState(listOpen, juce::dontSendNotification);
        suspendGrpBtn.setToggleState(ms.groupsSuspended, juce::dontSendNotification);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(theme::bgDarkest.brighter(0.03f));
        g.setColour(theme::borderSubtle);
        g.fillRect(getWidth() - 1, 0, 1, getHeight());
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced(3, 4);
        auto place = [&](juce::Button& b) {
            if (r.getHeight() < 18)
            {
                b.setVisible(false);
                return;
            }
            b.setVisible(true);
            b.setBounds(r.removeFromTop(22));
            r.removeFromTop(3);
        };
        place(closeBtn);
        place(detachBtn);
        place(ioBtn);
        place(settingsBtn);
        place(filterBtn);
        place(widthBtn);
        place(listBtn);
        place(suspendGrpBtn);
    }

private:
    ConsoleMixerView& owner;
    ToolBtn closeBtn      { "X",   "Zatvori mikser" };
    ToolBtn detachBtn     { "POP", "Odvoji / pripoji prozor miksera (drugi monitor)", true };
    ToolBtn ioBtn         { "I/O", "Prikazi / sakrij I/O usmjeravanje", true };
    ToolBtn settingsBtn   { "OPT", "Postavke miksera (Pan Law, Mjeraci, Dim Solo, Listen Bus, Grupe)" };
    ToolBtn filterBtn     { "FLT", "Filtar vrsta kanala (Audio, Inst, Bus, FX, VCA, Aux)", true };
    ToolBtn widthBtn      { "WID", "Uski / siroki kanali", true };
    ToolBtn listBtn       { "LST", "Popis svih kanala (prikazi / sakrij)", true };
    ToolBtn suspendGrpBtn { "GRP", "Privremeno iskljuci grupe (Alt+G)", true };
};

// =============================================================================
// Collapsible Channel List Drawer (Show / Hide Hidden Channels + Quick Jump)
// =============================================================================
class ConsoleMixerView::ChannelListDrawer : public juce::Component
{
public:
    explicit ChannelListDrawer(ConsoleMixerView& ownerRef) : owner(ownerRef)
    {
        showAllBtn.setColour(juce::TextButton::buttonColourId, theme::bgSurface);
        showAllBtn.setColour(juce::TextButton::textColourOffId, theme::textSecondary);
        showAllBtn.onClick = [this] {
            owner.audioEngine.mutateProject([](Project& p) {
                for (auto& t : p.tracks)
                    t.hiddenInMixer = false;
                p.mixerSettings.channelTypeFilterMask = kFilterAll;
            }, true);
            owner.notifyStatus("Prikazani svi skriveni kanali miksera");
            owner.notifyProjectChanged();
        };
        addAndMakeVisible(showAllBtn);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(theme::bgPanel);
        g.setColour(theme::borderSubtle);
        g.fillRect(getWidth() - 1, 0, 1, getHeight());

        auto area = getLocalBounds();
        auto hdr = area.removeFromTop(24);
        g.setColour(theme::bgDarkest);
        g.fillRect(hdr);
        g.setColour(theme::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
        g.drawText("KANALI (" + juce::String(owner.cachedProject.tracks.size()) + ")",
                   hdr.reduced(6, 0), juce::Justification::centredLeft, false);

        area.removeFromBottom(28);
        const int rowH = 22;
        const int totalRows = static_cast<int>(owner.cachedProject.tracks.size());
        const int maxScroll = std::max(0, totalRows * rowH - area.getHeight());
        scrollY = std::clamp(scrollY, 0, maxScroll);

        g.saveState();
        g.reduceClipRegion(area);
        const int first = std::max(0, scrollY / rowH);
        const int last = std::min(totalRows - 1, (scrollY + area.getHeight()) / rowH + 1);

        for (int i = first; i <= last; ++i)
        {
            const auto& tr = owner.cachedProject.tracks[static_cast<size_t>(i)];
            const int y = area.getY() + i * rowH - scrollY;
            juce::Rectangle<int> row(area.getX(), y, area.getWidth() - 1, rowH - 1);
            const bool isSel = owner.selectedChannelIds.count(tr.id) > 0;
            g.setColour(isSel ? theme::bgElevated : (i % 2 == 0 ? theme::bgPanel : theme::bgSurface.darker(0.15f)));
            g.fillRect(row);

            // Visibility toggle dot
            juce::Rectangle<int> eyeR(row.getX() + 4, row.getY() + 4, 14, 14);
            g.setColour(tr.hiddenInMixer ? theme::bgDarkest : tr.colour);
            g.fillEllipse(eyeR.toFloat().reduced(2.0f));
            g.setColour(tr.hiddenInMixer ? theme::textMuted : theme::textPrimary.withAlpha(0.75f));
            g.drawEllipse(eyeR.toFloat().reduced(2.0f), 1.0f);

            // Channel number & type badge
            g.setFont(juce::Font(juce::FontOptions(9.5f)));
            g.setColour(theme::textMuted);
            g.drawText(juce::String(i + 1), row.getX() + 20, row.getY(), 20, row.getHeight(), juce::Justification::centredRight, false);

            g.setColour(tr.hiddenInMixer ? theme::textMuted : theme::textPrimary);
            g.setFont(juce::Font(juce::FontOptions(10.5f)));
            g.drawText(tr.name, row.getX() + 44, row.getY(), row.getWidth() - 74, row.getHeight(), juce::Justification::centredLeft, true);

            g.setColour(faderCapColourForType(tr.type).withAlpha(tr.hiddenInMixer ? 0.35f : 0.9f));
            g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
            g.drawText(shortTypeTag(tr.type), row.getRight() - 28, row.getY(), 24, row.getHeight(), juce::Justification::centredRight, false);
        }
        g.restoreState();
    }

    void resized() override
    {
        auto b = getLocalBounds();
        showAllBtn.setBounds(b.removeFromBottom(26).reduced(4, 2));
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        const int y = e.y - 24 + scrollY;
        const int rowH = 22;
        if (e.y < 24 || e.y > getHeight() - 28)
            return;
        const int idx = y / rowH;
        if (idx < 0 || idx >= static_cast<int>(owner.cachedProject.tracks.size()))
            return;

        const auto trackId = owner.cachedProject.tracks[static_cast<size_t>(idx)].id;
        if (e.x <= 22)
        {
            owner.audioEngine.mutateProject([trackId](Project& p) {
                if (auto* t = p.findTrackById(trackId))
                    t->hiddenInMixer = !t->hiddenInMixer;
            }, true);
            owner.notifyProjectChanged();
        }
        else
        {
            owner.selectChannelById(trackId, e.mods.isCommandDown(), e.mods.isShiftDown());
            // Scroll viewport smoothly to make selected strip visible
            for (size_t vi = 0; vi < owner.visibleTrackIndices.size(); ++vi)
            {
                if (owner.visibleTrackIndices[vi] == idx)
                {
                    const int targetX = static_cast<int>(vi) * owner.getStripWidth();
                    owner.viewport.setViewPosition(std::max(0, targetX - owner.viewport.getWidth() / 3), 0);
                    break;
                }
            }
        }
    }

    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override
    {
        scrollY -= static_cast<int>(wheel.deltaY * 44.0f);
        repaint();
    }

private:
    ConsoleMixerView& owner;
    juce::TextButton showAllBtn { "Prikazi sve kanale" };
    int scrollY = 0;
};

// =============================================================================
// Virtualized Horizontal Strips Canvas (O(visible) paint for 100+ channels!)
// =============================================================================
class ConsoleMixerView::VirtualizedStripsCanvas : public juce::Component
{
public:
    explicit VirtualizedStripsCanvas(ConsoleMixerView& ownerRef) : owner(ownerRef)
    {
        setOpaque(true);
    }

    int getLastRenderedCount() const noexcept { return lastRenderedChannelCount; }

    void dismissInlineEditor()
    {
        inlineEditor.reset();
        editingTrackId.clear();
        editingMode = EditMode::None;
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(theme::bgDarkest);

        const int count = static_cast<int>(owner.visibleTrackIndices.size());
        if (count == 0)
        {
            lastRenderedChannelCount = 0;
            g.setColour(theme::textMuted);
            g.setFont(juce::Font(juce::FontOptions(12.0f)));
            g.drawText("Nema vidljivih kanala (provjerite filtar ili popis kanala)",
                       getLocalBounds(), juce::Justification::centred, false);
            return;
        }

        const int stripW = owner.getStripWidth();
        const bool narrow = owner.cachedProject.mixerSettings.narrowChannels;
        const bool showIo = owner.cachedProject.mixerSettings.showIoSection;
        const bool showRms = owner.cachedProject.mixerSettings.showRmsMeters;

        // Strictly draw ONLY channels intersecting the current clip / viewport rectangle!
        const auto clip = g.getClipBounds();
        const int firstVis = std::max(0, clip.getX() / stripW);
        const int lastVis = std::min(count - 1, (clip.getRight() + stripW - 1) / stripW);
        lastRenderedChannelCount = std::max(0, lastVis - firstVis + 1);

        for (int vi = firstVis; vi <= lastVis; ++vi)
        {
            const int trackIdx = owner.visibleTrackIndices[static_cast<size_t>(vi)];
            if (trackIdx < 0 || trackIdx >= static_cast<int>(owner.cachedProject.tracks.size()))
                continue;

            const auto& track = owner.cachedProject.tracks[static_cast<size_t>(trackIdx)];
            const juce::Rectangle<int> stripRect(vi * stripW, 0, stripW, getHeight());
            paintChannelStrip(g, stripRect, vi, trackIdx, track, showIo, narrow, showRms);
        }

        // Visual drop indicator while dragging/Alt-copying an insert plugin
        if (dragMode == DragMode::InsertDrag && insertDropVisIdx >= 0 && insertDropVisIdx < count)
        {
            const int x = insertDropVisIdx * stripW + 4;
            const int w = stripW - 8;
            const juce::Colour lineCol = insertDragCopy ? theme::accentGreen : theme::accentCyan;
            g.setColour(lineCol);
            g.fillRect(x, insertDropIndicatorY - 1, w, 3);
            g.fillRoundedRectangle(static_cast<float>(x), static_cast<float>(insertDropIndicatorY - 14),
                                   static_cast<float>(w), 13.0f, 3.0f);
            g.setColour(juce::Colour(0xff0b0e14));
            g.setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
            g.drawText(insertDragCopy ? "+ COPY" : "MOVE",
                       x, insertDropIndicatorY - 14, w, 13, juce::Justification::centred, false);
        }
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        dismissInlineEditor();

        const int stripW = owner.getStripWidth();
        const int vi = e.x / stripW;
        if (vi < 0 || vi >= static_cast<int>(owner.visibleTrackIndices.size()))
            return;

        const int trackIdx = owner.visibleTrackIndices[static_cast<size_t>(vi)];
        if (trackIdx < 0 || trackIdx >= static_cast<int>(owner.cachedProject.tracks.size()))
            return;

        const auto& track = owner.cachedProject.tracks[static_cast<size_t>(trackIdx)];
        const juce::String trackId = track.id;

        if (e.mods.isRightButtonDown())
        {
            if (owner.selectedChannelIds.count(trackId) == 0)
                owner.selectChannelById(trackId, false, false);
            owner.showChannelContextMenu(trackId, e.getScreenPosition());
            return;
        }

        const auto geom = computeStripGeometry({ vi * stripW, 0, stripW, getHeight() },
                                               track,
                                               owner.cachedProject.mixerSettings.showIoSection,
                                               owner.cachedProject.mixerSettings.narrowChannels);

        // Select channel (preserving Ctrl/Shift multi-select!)
        const bool isInteractiveControl = geom.faderTrack.contains(e.getPosition())
            || geom.panRect.contains(e.getPosition())
            || geom.btnM.contains(e.getPosition())
            || geom.btnS.contains(e.getPosition())
            || geom.btnR.contains(e.getPosition())
            || geom.btnI.contains(e.getPosition())
            || geom.dbRect.contains(e.getPosition());

        if (!isInteractiveControl || owner.selectedChannelIds.count(trackId) == 0
            || e.mods.isCommandDown() || e.mods.isShiftDown())
        {
            if (!(isInteractiveControl && e.mods.isCommandDown()))
                owner.selectChannelById(trackId, e.mods.isCommandDown(), e.mods.isShiftDown());
        }

        // 1. Bus Mix FX click
        if (track.type == TrackType::Bus && geom.mixFxBar.contains(e.getPosition()))
        {
            showBusMixFxMenu(trackId, e.getScreenPosition());
            return;
        }

        // 2. Inserts header buttons
        if (geom.showInserts)
        {
            if (geom.insertsBypassBtn.contains(e.getPosition()))
            {
                owner.audioEngine.mutateMixerFast([trackId](Project& p) {
                    if (auto* t = p.findTrackById(trackId))
                        t->insertsBypassed = !t->insertsBypassed;
                }, false, true);
                owner.notifyProjectChanged();
                return;
            }
            if (geom.insertsAddBtn.contains(e.getPosition()))
            {
                owner.showAddInsertMenu(trackId, false, false, e.getScreenPosition());
                return;
            }
            if (geom.insertsMenuBtn.contains(e.getPosition()))
            {
                showInsertsHeaderMenu(trackId, e.getScreenPosition());
                return;
            }
            if (!geom.compactInsertsOnly && geom.insertsList.contains(e.getPosition()))
            {
                const int rowH = geom.insertRowHeight;
                const int slot = (e.y - geom.insertsList.getY()) / rowH;
                if (slot >= 0 && slot < static_cast<int>(track.devices.size()))
                {
                    const int rowX = geom.insertsList.getX();
                    if (e.x < rowX + 14)
                    {
                        // Individual plugin bypass LED
                        owner.audioEngine.mutateMixerFast([trackId, slot](Project& p) {
                            if (auto* t = p.findTrackById(trackId))
                                if (slot < static_cast<int>(t->devices.size()))
                                    t->devices[static_cast<size_t>(slot)].bypassed = !t->devices[static_cast<size_t>(slot)].bypassed;
                        }, false, true);
                        owner.notifyProjectChanged();
                        return;
                    }
                    // Prepare drag-reorder or Alt+drag copy
                    dragMode = DragMode::InsertDrag;
                    dragPrimaryTrackId = trackId;
                    dragInsertSourceSlot = slot;
                    insertDragCopy = e.mods.isAltDown();
                    insertDropVisIdx = vi;
                    insertDropSlot = slot;
                    insertDropIndicatorY = geom.insertsList.getY() + slot * rowH;
                    return;
                }
                else
                {
                    owner.showAddInsertMenu(trackId, false, false, e.getScreenPosition());
                    return;
                }
            }
        }

        // 3. Sends header & send rows
        if (geom.showSends)
        {
            if (geom.sendsAddBtn.contains(e.getPosition()))
            {
                owner.showAddSendMenu(trackId, e.getScreenPosition());
                return;
            }
            if (geom.sendsList.contains(e.getPosition()))
            {
                const int rowH = geom.sendRowHeight;
                const int slot = (e.y - geom.sendsList.getY()) / rowH;
                if (slot >= 0 && slot < static_cast<int>(track.sends.size()))
                {
                    const int rowX = geom.sendsList.getX();
                    if (e.x < rowX + 13)
                    {
                        // Send bypass LED
                        owner.audioEngine.mutateMixerFast([trackId, slot](Project& p) {
                            if (auto* t = p.findTrackById(trackId))
                                if (slot < static_cast<int>(t->sends.size()))
                                    t->sends[static_cast<size_t>(slot)].bypassed = !t->sends[static_cast<size_t>(slot)].bypassed;
                        }, true, true);
                        owner.notifyProjectChanged();
                        return;
                    }
                    if (e.x < rowX + 32)
                    {
                        // Pre/Post fader toggle
                        owner.audioEngine.mutateMixerFast([trackId, slot](Project& p) {
                            if (auto* t = p.findTrackById(trackId))
                                if (slot < static_cast<int>(t->sends.size()))
                                    t->sends[static_cast<size_t>(slot)].preFader = !t->sends[static_cast<size_t>(slot)].preFader;
                        }, true, true);
                        owner.notifyProjectChanged();
                        return;
                    }
                    if (e.mods.isCommandDown())
                    {
                        // Ctrl+click resets send to 0 dB
                        owner.audioEngine.mutateMixerFast([trackId, slot](Project& p) {
                            if (auto* t = p.findTrackById(trackId))
                                if (slot < static_cast<int>(t->sends.size()))
                                    t->sends[static_cast<size_t>(slot)].levelDb = 0.0f;
                        }, true, true);
                        owner.notifyProjectChanged();
                        return;
                    }
                    // Drag send level horizontally
                    dragMode = DragMode::SendLevel;
                    dragPrimaryTrackId = trackId;
                    dragSendSlot = slot;
                    dragStartMousePos = e.getPosition();
                    dragStartPrimaryValue = track.sends[static_cast<size_t>(slot)].levelDb;
                    pushUndoOnDragStart();
                    return;
                }
                else
                {
                    owner.showAddSendMenu(trackId, e.getScreenPosition());
                    return;
                }
            }
        }

        // 4. I/O Selectors
        if (!geom.ioSection.isEmpty())
        {
            if (geom.ioInputRect.contains(e.getPosition()))
            {
                owner.showInputRoutingMenu(trackId, e.getScreenPosition());
                return;
            }
            if (geom.ioOutputRect.contains(e.getPosition()))
            {
                owner.showOutputRoutingMenu(trackId, e.getScreenPosition());
                return;
            }
        }

        // 5. Pan Slider (Ctrl+click resets to center <C>!)
        if (geom.panRect.contains(e.getPosition()) && track.type != TrackType::Vca)
        {
            if (e.mods.isCommandDown())
            {
                const auto affected = owner.collectAffectedChannels(trackId, false, false, false, false);
                owner.audioEngine.mutateMixerFast([affected](Project& p) {
                    for (const auto& id : affected)
                        if (auto* t = p.findTrackById(id))
                            if (t->type != TrackType::Vca)
                                t->pan = 0.0f;
                }, false, true);
                owner.notifyProjectChanged();
                return;
            }
            dragMode = DragMode::Pan;
            dragPrimaryTrackId = trackId;
            dragStartMousePos = e.getPosition();
            dragStartPrimaryValue = track.pan;
            dragStartValues.clear();
            for (const auto& id : owner.collectAffectedChannels(trackId, false, false, false, false))
                if (const auto* t = owner.cachedProject.findTrackById(id))
                    dragStartValues[id] = t->pan;
            pushUndoOnDragStart();
            return;
        }

        // 6. 2x2 Buttons: M, S, R, I (or Mono/Stereo on Bus)
        if (geom.btnM.contains(e.getPosition()))
        {
            const bool newMute = !track.muted;
            const auto affected = owner.collectAffectedChannels(trackId, false, true, false, false);
            owner.audioEngine.mutateMixerFast([affected, newMute](Project& p) {
                for (const auto& id : affected)
                    if (auto* t = p.findTrackById(id))
                        t->muted = newMute;
            }, true, true);
            owner.notifyProjectChanged();
            return;
        }
        if (geom.btnS.contains(e.getPosition()))
        {
            if (e.mods.isCommandDown() && e.mods.isAltDown())
            {
                // Toggle Solo Safe
                owner.audioEngine.mutateMixerFast([trackId](Project& p) {
                    if (auto* t = p.findTrackById(trackId))
                        t->soloSafe = !t->soloSafe;
                }, true, true);
                owner.notifyProjectChanged();
                return;
            }
            const bool newSolo = !track.soloed;
            const auto affected = owner.collectAffectedChannels(trackId, false, false, true, false);
            owner.audioEngine.mutateMixerFast([affected, newSolo](Project& p) {
                for (const auto& id : affected)
                    if (auto* t = p.findTrackById(id))
                        t->soloed = newSolo;
            }, true, true);
            owner.notifyProjectChanged();
            return;
        }
        if (geom.btnR.contains(e.getPosition()))
        {
            if (track.type != TrackType::Bus && track.type != TrackType::Fx && track.type != TrackType::Vca)
            {
                const bool newArm = !track.armed;
                const auto affected = owner.collectAffectedChannels(trackId, false, false, false, true);
                owner.audioEngine.mutateMixerFast([affected, newArm](Project& p) {
                    for (const auto& id : affected)
                        if (auto* t = p.findTrackById(id))
                            if (t->type != TrackType::Bus && t->type != TrackType::Fx && t->type != TrackType::Vca)
                                t->armed = newArm;
                }, false, true);
                owner.notifyProjectChanged();
            }
            return;
        }
        if (geom.btnI.contains(e.getPosition()))
        {
            if (track.type == TrackType::Bus)
            {
                owner.audioEngine.mutateMixerFast([trackId](Project& p) {
                    if (auto* t = p.findTrackById(trackId))
                        t->busMonoMode = !t->busMonoMode;
                }, false, true);
                owner.notifyProjectChanged();
            }
            else if (track.type != TrackType::Vca)
            {
                owner.audioEngine.mutateMixerFast([trackId](Project& p) {
                    if (auto* t = p.findTrackById(trackId))
                        t->monitorInput = !t->monitorInput;
                }, false, true);
                owner.notifyProjectChanged();
            }
            return;
        }

        // 7. Editable dB Box
        if (geom.dbRect.contains(e.getPosition()))
        {
            openInlineEditor(geom.dbRect, trackId, EditMode::DbLevel, mixer_math::formatDbReadout(track.volumeDb));
            return;
        }

        // 8. Meter Clip Reset Click
        if (geom.meterRect.contains(e.getPosition()))
        {
            owner.audioEngine.resetChannelClip(trackIdx);
            if (trackIdx < static_cast<int>(owner.channelMeters.size()))
                owner.channelMeters[static_cast<size_t>(trackIdx)].resetClipVisual();
            repaint(geom.meterRect);
            return;
        }

        // 9. Logarithmic Fader (Ctrl+click = 0 dB, Shift = fine, preserves relative dB across selection/group!)
        if (geom.faderTrack.contains(e.getPosition()))
        {
            const auto affected = owner.collectAffectedChannels(trackId, true, false, false, false);
            if (e.mods.isCommandDown())
            {
                const float delta = 0.0f - track.volumeDb;
                owner.audioEngine.mutateMixerFast([affected, trackId, delta](Project& p) {
                    for (const auto& id : affected)
                    {
                        if (auto* t = p.findTrackById(id))
                        {
                            if (id == trackId)
                                t->volumeDb = 0.0f;
                            else if (t->volumeDb > -120.0f)
                                t->volumeDb = std::clamp(t->volumeDb + delta, kFaderMinDb, kFaderMaxDb);
                        }
                    }
                }, track.type == TrackType::Vca, true);
                owner.notifyProjectChanged();
                return;
            }

            dragMode = DragMode::Fader;
            dragPrimaryTrackId = trackId;
            dragStartMousePos = e.getPosition();
            dragFaderTrackRect = geom.faderTrack;
            dragStartPrimaryValue = track.volumeDb;
            dragStartPrimaryNorm = mixer_math::dbToFaderNorm(track.volumeDb);
            dragStartValues.clear();
            for (const auto& id : affected)
                if (const auto* t = owner.cachedProject.findTrackById(id))
                    dragStartValues[id] = t->volumeDb;
            pushUndoOnDragStart();
            return;
        }

        // 10. Automation Mode Badge
        if (geom.autoRect.contains(e.getPosition()))
        {
            showAutomationMenu(trackId, e.getScreenPosition());
            return;
        }
    }

    void mouseDoubleClick(const juce::MouseEvent& e) override
    {
        const int stripW = owner.getStripWidth();
        const int vi = e.x / stripW;
        if (vi < 0 || vi >= static_cast<int>(owner.visibleTrackIndices.size()))
            return;
        const int trackIdx = owner.visibleTrackIndices[static_cast<size_t>(vi)];
        if (trackIdx < 0 || trackIdx >= static_cast<int>(owner.cachedProject.tracks.size()))
            return;

        const auto& track = owner.cachedProject.tracks[static_cast<size_t>(trackIdx)];
        const auto geom = computeStripGeometry({ vi * stripW, 0, stripW, getHeight() },
                                               track,
                                               owner.cachedProject.mixerSettings.showIoSection,
                                               owner.cachedProject.mixerSettings.narrowChannels);

        // Double-click track name banner -> inline rename!
        if (geom.nameRect.contains(e.getPosition()))
        {
            openInlineEditor(geom.nameRect, track.id, EditMode::TrackName, track.name);
            return;
        }

        // Double-click insert plugin -> open plugin window / editor!
        if (geom.showInserts && !geom.compactInsertsOnly && geom.insertsList.contains(e.getPosition()))
        {
            const int slot = (e.y - geom.insertsList.getY()) / geom.insertRowHeight;
            if (slot >= 0 && slot < static_cast<int>(track.devices.size()))
            {
                const auto& dev = track.devices[static_cast<size_t>(slot)];
                if (dev.type == DeviceType::Vst3Plugin)
                {
                    owner.audioEngine.getPluginHost().getOrCreateInstance(
                        dev.id, dev.pluginIdentifier, owner.audioEngine.getCurrentSampleRate(), 512);
                    owner.audioEngine.getPluginHost().openPluginEditor(dev.id, track.name + " - " + dev.name);
                }
                else if (owner.onOpenBuiltInDeviceRequested)
                {
                    owner.onOpenBuiltInDeviceRequested(trackIdx, slot);
                }
            }
        }
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (dragMode == DragMode::None)
            return;

        if (dragMode == DragMode::Fader)
        {
            const float fine = e.mods.isShiftDown() ? 0.15f : 1.0f;
            const float travel = std::max(24.0f, static_cast<float>(dragFaderTrackRect.getHeight() - 22));
            const float dyNorm = static_cast<float>(dragStartMousePos.y - e.y) / travel * fine;
            const float newNorm = std::clamp(dragStartPrimaryNorm + dyNorm, 0.0f, 1.0f);
            const float newPrimaryDb = mixer_math::faderNormToDb(newNorm);
            const float deltaDb = newPrimaryDb - dragStartPrimaryValue;
            const bool isVca = [&] {
                const auto* t = owner.cachedProject.findTrackById(dragPrimaryTrackId);
                return t != nullptr && t->type == TrackType::Vca;
            }();

            auto startVals = dragStartValues;
            const auto primaryId = dragPrimaryTrackId;
            owner.audioEngine.mutateMixerFast([startVals, primaryId, newPrimaryDb, deltaDb](Project& p) {
                for (const auto& [id, startDb] : startVals)
                {
                    if (auto* t = p.findTrackById(id))
                    {
                        if (id == primaryId)
                            t->volumeDb = newPrimaryDb;
                        else if (newPrimaryDb <= -120.0f)
                            t->volumeDb = kFaderMinDb;
                        else if (startDb <= -120.0f)
                            t->volumeDb = newPrimaryDb;
                        else
                            t->volumeDb = std::clamp(startDb + deltaDb, kFaderMinDb, kFaderMaxDb);
                    }
                }
            }, isVca, false);
            owner.cachedProject = owner.audioEngine.getProjectCopy();
            repaint();
            return;
        }

        if (dragMode == DragMode::Pan)
        {
            const float fine = e.mods.isShiftDown() ? 0.15f : 1.0f;
            const float deltaPan = static_cast<float>(e.x - dragStartMousePos.x) / 68.0f * fine;
            auto startVals = dragStartValues;
            owner.audioEngine.mutateMixerFast([startVals, deltaPan](Project& p) {
                for (const auto& [id, startPan] : startVals)
                {
                    if (auto* t = p.findTrackById(id))
                        if (t->type != TrackType::Vca)
                            t->pan = std::clamp(startPan + deltaPan, -1.0f, 1.0f);
                }
            }, false, false);
            owner.cachedProject = owner.audioEngine.getProjectCopy();
            repaint();
            return;
        }

        if (dragMode == DragMode::SendLevel)
        {
            const float fine = e.mods.isShiftDown() ? 0.15f : 1.0f;
            const float startNorm = mixer_math::dbToFaderNorm(dragStartPrimaryValue);
            const float newNorm = std::clamp(startNorm + static_cast<float>(e.x - dragStartMousePos.x) / 72.0f * fine, 0.0f, 1.0f);
            const float newDb = mixer_math::faderNormToDb(newNorm);
            const auto trackId = dragPrimaryTrackId;
            const int slot = dragSendSlot;
            owner.audioEngine.mutateMixerFast([trackId, slot, newDb](Project& p) {
                if (auto* t = p.findTrackById(trackId))
                    if (slot >= 0 && slot < static_cast<int>(t->sends.size()))
                        t->sends[static_cast<size_t>(slot)].levelDb = newDb;
            }, true, false);
            owner.cachedProject = owner.audioEngine.getProjectCopy();
            repaint();
            return;
        }

        if (dragMode == DragMode::InsertDrag)
        {
            insertDragCopy = e.mods.isAltDown();
            const int stripW = owner.getStripWidth();
            const int count = static_cast<int>(owner.visibleTrackIndices.size());
            insertDropVisIdx = std::clamp(e.x / stripW, 0, std::max(0, count - 1));
            if (insertDropVisIdx < count)
            {
                const int dstTrackIdx = owner.visibleTrackIndices[static_cast<size_t>(insertDropVisIdx)];
                const auto& dstTrack = owner.cachedProject.tracks[static_cast<size_t>(dstTrackIdx)];
                const auto geom = computeStripGeometry({ insertDropVisIdx * stripW, 0, stripW, getHeight() },
                                                       dstTrack,
                                                       owner.cachedProject.mixerSettings.showIoSection,
                                                       owner.cachedProject.mixerSettings.narrowChannels);
                const int relY = e.y - geom.insertsList.getY();
                insertDropSlot = std::clamp(relY / geom.insertRowHeight, 0, static_cast<int>(dstTrack.devices.size()));
                insertDropIndicatorY = geom.insertsList.getY() + insertDropSlot * geom.insertRowHeight;
            }
            repaint();
        }
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (dragMode == DragMode::InsertDrag)
        {
            const bool movedEnough = e.getDistanceFromDragStart() > 4;
            const bool copyOp = e.mods.isAltDown() || insertDragCopy;
            if (movedEnough && insertDropVisIdx >= 0 && insertDropVisIdx < static_cast<int>(owner.visibleTrackIndices.size()))
            {
                const int dstTrackIdx = owner.visibleTrackIndices[static_cast<size_t>(insertDropVisIdx)];
                const juce::String srcId = dragPrimaryTrackId;
                const juce::String dstId = owner.cachedProject.tracks[static_cast<size_t>(dstTrackIdx)].id;
                const int srcSlot = dragInsertSourceSlot;
                const int dstSlot = insertDropSlot;

                owner.audioEngine.mutateProject([srcId, dstId, srcSlot, dstSlot, copyOp](Project& p) {
                    auto* srcT = p.findTrackById(srcId);
                    auto* dstT = p.findTrackById(dstId);
                    if (srcT == nullptr || dstT == nullptr || dstT->type == TrackType::Vca)
                        return;
                    if (srcSlot < 0 || srcSlot >= static_cast<int>(srcT->devices.size()))
                        return;

                    DeviceState moved = srcT->devices[static_cast<size_t>(srcSlot)];
                    if (copyOp)
                    {
                        moved.id = makeUniqueId("dev");
                        const int insIdx = std::clamp(dstSlot, 0, static_cast<int>(dstT->devices.size()));
                        dstT->devices.insert(dstT->devices.begin() + insIdx, std::move(moved));
                    }
                    else
                    {
                        srcT->devices.erase(srcT->devices.begin() + srcSlot);
                        int adjDst = dstSlot;
                        if (srcId == dstId && srcSlot < dstSlot)
                            --adjDst;
                        adjDst = std::clamp(adjDst, 0, static_cast<int>(dstT->devices.size()));
                        dstT->devices.insert(dstT->devices.begin() + adjDst, std::move(moved));
                    }
                }, true);
                owner.notifyStatus(copyOp ? "Plugin kopiran (Alt+povlacenje)" : "Redoslijed plugina azuriran");
                owner.notifyProjectChanged();
            }
        }
        else if (dragMode == DragMode::Fader || dragMode == DragMode::Pan || dragMode == DragMode::SendLevel)
        {
            owner.notifyProjectChanged();
        }

        dragMode = DragMode::None;
        dragStartValues.clear();
        repaint();
    }

    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
    {
        const int stripW = owner.getStripWidth();
        const int vi = e.x / stripW;
        if (vi < 0 || vi >= static_cast<int>(owner.visibleTrackIndices.size()))
            return;
        const int trackIdx = owner.visibleTrackIndices[static_cast<size_t>(vi)];
        if (trackIdx < 0 || trackIdx >= static_cast<int>(owner.cachedProject.tracks.size()))
            return;

        const auto& track = owner.cachedProject.tracks[static_cast<size_t>(trackIdx)];
        const auto geom = computeStripGeometry({ vi * stripW, 0, stripW, getHeight() },
                                               track,
                                               owner.cachedProject.mixerSettings.showIoSection,
                                               owner.cachedProject.mixerSettings.narrowChannels);

        const float stepSign = (wheel.deltaY > 0.0f) ? 1.0f : (wheel.deltaY < 0.0f ? -1.0f : 0.0f);
        if (std::abs(stepSign) < 0.5f)
            return;

        // Fader wheel = exact 0.5 dB step!
        if (geom.faderBay.contains(e.getPosition()) || geom.dbRect.contains(e.getPosition()))
        {
            const float stepDb = (e.mods.isShiftDown() ? 0.1f : 0.5f) * stepSign;
            const auto affected = owner.collectAffectedChannels(track.id, true, false, false, false);
            owner.audioEngine.mutateMixerFast([affected, stepDb](Project& p) {
                for (const auto& id : affected)
                {
                    if (auto* t = p.findTrackById(id))
                    {
                        const float cur = (t->volumeDb <= -96.0f) ? -60.0f : t->volumeDb;
                        t->volumeDb = std::clamp(cur + stepDb, kFaderMinDb, kFaderMaxDb);
                    }
                }
            }, track.type == TrackType::Vca, true);
            owner.notifyProjectChanged();
            return;
        }

        // Pan wheel
        if (geom.panRect.contains(e.getPosition()) && track.type != TrackType::Vca)
        {
            const float stepPan = (e.mods.isShiftDown() ? 0.01f : 0.05f) * stepSign;
            const auto affected = owner.collectAffectedChannels(track.id, false, false, false, false);
            owner.audioEngine.mutateMixerFast([affected, stepPan](Project& p) {
                for (const auto& id : affected)
                    if (auto* t = p.findTrackById(id))
                        if (t->type != TrackType::Vca)
                            t->pan = std::clamp(t->pan + stepPan, -1.0f, 1.0f);
            }, false, true);
            owner.notifyProjectChanged();
            return;
        }

        // Otherwise scroll mixer strips horizontally!
        const int curX = owner.viewport.getViewPositionX();
        owner.viewport.setViewPosition(std::max(0, curX - static_cast<int>(wheel.deltaY * 120.0f)), 0);
    }

private:
    enum class DragMode { None, Fader, Pan, SendLevel, InsertDrag };
    enum class EditMode { None, DbLevel, TrackName };

    void pushUndoOnDragStart()
    {
        // Push one clean undo snapshot before continuous live drag begins
        owner.audioEngine.mutateMixerFast([](Project&) {}, false, true);
    }

    void openInlineEditor(juce::Rectangle<int> rect, const juce::String& trackId, EditMode mode, const juce::String& initial)
    {
        editingTrackId = trackId;
        editingMode = mode;
        inlineEditor = std::make_unique<juce::TextEditor>();
        inlineEditor->setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
        inlineEditor->setColour(juce::TextEditor::backgroundColourId, theme::bgDarkest);
        inlineEditor->setColour(juce::TextEditor::textColourId, theme::textPrimary);
        inlineEditor->setColour(juce::TextEditor::outlineColourId, theme::accentCyan);
        inlineEditor->setJustification(juce::Justification::centred);
        inlineEditor->setText(initial, false);
        inlineEditor->selectAll();
        inlineEditor->setBounds(rect.expanded(1, 1));
        inlineEditor->onReturnKey = [this] { commitInlineEditor(); };
        inlineEditor->onEscapeKey = [this] { dismissInlineEditor(); };
        inlineEditor->onFocusLost = [this] { commitInlineEditor(); };
        addAndMakeVisible(*inlineEditor);
        inlineEditor->grabKeyboardFocus();
    }

    void commitInlineEditor()
    {
        if (!inlineEditor)
            return;
        const auto text = inlineEditor->getText();
        const auto id = editingTrackId;
        const auto mode = editingMode;
        dismissInlineEditor();

        if (mode == EditMode::DbLevel)
        {
            float parsedDb = 0.0f;
            if (mixer_math::parseDbInput(text, parsedDb))
            {
                const auto* primary = owner.cachedProject.findTrackById(id);
                const float delta = primary != nullptr ? (parsedDb - primary->volumeDb) : 0.0f;
                const auto affected = owner.collectAffectedChannels(id, true, false, false, false);
                const bool isVca = primary != nullptr && primary->type == TrackType::Vca;
                owner.audioEngine.mutateMixerFast([affected, id, parsedDb, delta](Project& p) {
                    for (const auto& cid : affected)
                    {
                        if (auto* t = p.findTrackById(cid))
                        {
                            if (cid == id)
                                t->volumeDb = parsedDb;
                            else if (parsedDb <= -120.0f)
                                t->volumeDb = kFaderMinDb;
                            else if (t->volumeDb > -120.0f)
                                t->volumeDb = std::clamp(t->volumeDb + delta, kFaderMinDb, kFaderMaxDb);
                        }
                    }
                }, isVca, true);
                owner.notifyProjectChanged();
            }
        }
        else if (mode == EditMode::TrackName)
        {
            const auto cleaned = text.trim();
            if (cleaned.isNotEmpty())
            {
                owner.audioEngine.mutateProject([id, cleaned](Project& p) {
                    if (auto* t = p.findTrackById(id))
                        t->name = cleaned;
                }, true);
                owner.notifyProjectChanged();
            }
        }
    }

    void showBusMixFxMenu(const juce::String& trackId, juce::Point<int> screenPos)
    {
        const auto* t = owner.cachedProject.findTrackById(trackId);
        if (t == nullptr)
            return;
        juce::PopupMenu m;
        m.addItem(1, "Mix FX: Off", true, t->busMixFx == BusMixFxType::None);
        m.addItem(2, "Console Tube", true, t->busMixFx == BusMixFxType::ConsoleTube);
        m.addItem(3, "Tape Warmth", true, t->busMixFx == BusMixFxType::TapeWarmth);
        m.addItem(4, "Analog Bus", true, t->busMixFx == BusMixFxType::AnalogBus);
        m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ screenPos.x, screenPos.y, 1, 1 }),
                        [this, trackId](int choice) {
            if (choice < 1 || choice > 4)
                return;
            const auto fx = static_cast<BusMixFxType>(choice - 1);
            owner.audioEngine.mutateMixerFast([trackId, fx](Project& p) {
                if (auto* tr = p.findTrackById(trackId))
                    tr->busMixFx = fx;
            }, false, true);
            owner.notifyProjectChanged();
        });
    }

    void showInsertsHeaderMenu(const juce::String& trackId, juce::Point<int> screenPos)
    {
        const auto* t = owner.cachedProject.findTrackById(trackId);
        if (t == nullptr)
            return;
        juce::PopupMenu m;
        m.addItem(1, "Dodaj plugin...");
        m.addItem(2, t->insertsBypassed ? "Ukljuci lanac inserta" : "Bypass cijelog lanca", !t->devices.empty());
        m.addSeparator();
        m.addItem(3, "Ukloni sve efekte (zadrzi instrument)", !t->devices.empty());
        m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ screenPos.x, screenPos.y, 1, 1 }),
                        [this, trackId, screenPos](int c) {
            if (c == 1)
                owner.showAddInsertMenu(trackId, false, false, screenPos);
            else if (c == 2)
            {
                owner.audioEngine.mutateMixerFast([trackId](Project& p) {
                    if (auto* tr = p.findTrackById(trackId))
                        tr->insertsBypassed = !tr->insertsBypassed;
                }, false, true);
                owner.notifyProjectChanged();
            }
            else if (c == 3)
            {
                owner.audioEngine.mutateProject([trackId](Project& p) {
                    if (auto* tr = p.findTrackById(trackId))
                    {
                        tr->devices.erase(
                            std::remove_if(tr->devices.begin(), tr->devices.end(), [](const DeviceState& d) {
                                return d.type != DeviceType::PolySynth && d.type != DeviceType::DrumRack;
                            }),
                            tr->devices.end());
                    }
                }, true);
                owner.notifyProjectChanged();
            }
        });
    }

    void showAutomationMenu(const juce::String& trackId, juce::Point<int> screenPos)
    {
        const auto* t = owner.cachedProject.findTrackById(trackId);
        if (t == nullptr)
            return;
        juce::PopupMenu m;
        for (int i = 0; i < 5; ++i)
        {
            const auto mode = static_cast<AutomationMode>(i);
            m.addItem(i + 1, mixer_math::automationModeName(mode), true, t->automationMode == mode);
        }
        m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ screenPos.x, screenPos.y, 1, 1 }),
                        [this, trackId](int c) {
            if (c < 1 || c > 5)
                return;
            const auto mode = static_cast<AutomationMode>(c - 1);
            owner.audioEngine.mutateMixerFast([trackId, mode](Project& p) {
                if (auto* tr = p.findTrackById(trackId))
                    tr->automationMode = mode;
            }, false, true);
            owner.notifyProjectChanged();
        });
    }

    void paintChannelStrip(juce::Graphics& g,
                           juce::Rectangle<int> stripRect,
                           int /*visIdx*/,
                           int trackIdx,
                           const Track& track,
                           bool showIo,
                           bool narrow,
                           bool showRms)
    {
        const bool isSelected = owner.selectedChannelIds.count(track.id) > 0;
        const bool isPrimary = (trackIdx == owner.selectedTrackIndex);

        // Selected channel has distinctly brighter background (Section 5)
        const juce::Colour baseBg = isSelected
            ? (isPrimary ? theme::bgElevated.brighter(0.09f) : theme::bgElevated)
            : (track.type == TrackType::Bus ? theme::bgSurface.interpolatedWith(juce::Colour(0xff172554), 0.18f)
                                            : theme::bgPanel);

        g.setColour(baseBg);
        g.fillRect(stripRect);
        g.setColour(isSelected ? theme::borderStrong : theme::borderSubtle);
        g.drawRect(stripRect, 1);

        const auto geom = computeStripGeometry(stripRect, track, showIo, narrow);

        // 1. Thin top bar in track colour
        g.setColour(track.colour);
        g.fillRect(geom.topBar);

        // Bus Mix FX header at top of Bus strip
        if (track.type == TrackType::Bus && !geom.mixFxBar.isEmpty())
        {
            const bool active = track.busMixFx != BusMixFxType::None;
            g.setColour(active ? juce::Colour(0xff1d4ed8).withAlpha(0.55f) : theme::bgDarkest);
            g.fillRoundedRectangle(geom.mixFxBar.toFloat(), 2.5f);
            g.setColour(active ? juce::Colour(0xff60a5fa) : theme::borderSubtle);
            g.drawRoundedRectangle(geom.mixFxBar.toFloat(), 2.5f, 0.8f);
            g.setColour(active ? theme::textPrimary : theme::textMuted);
            g.setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
            g.drawText(mixer_math::busMixFxName(track.busMixFx), geom.mixFxBar.reduced(3, 0),
                       juce::Justification::centred, true);
        }

        // 2. Inserts section
        if (geom.showInserts)
        {
            g.setColour(theme::bgDarkest.brighter(0.05f));
            g.fillRoundedRectangle(geom.insertsHeader.toFloat(), 2.0f);

            // Master chain bypass button
            g.setColour(track.insertsBypassed ? theme::accentMute : theme::accentCyan.withAlpha(0.8f));
            g.fillRoundedRectangle(geom.insertsBypassBtn.toFloat().reduced(2.0f), 2.0f);
            g.setColour(juce::Colour(0xff0b0e14));
            g.setFont(juce::Font(juce::FontOptions(8.0f, juce::Font::bold)));
            g.drawText(track.insertsBypassed ? "B" : "I", geom.insertsBypassBtn, juce::Justification::centred, false);

            // Header title
            const auto titleR = geom.insertsHeader.withLeft(geom.insertsBypassBtn.getRight() + 2)
                                                  .withRight(geom.insertsMenuBtn.getX() - 1);
            g.setColour(theme::textSecondary);
            g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
            g.drawText(geom.compactInsertsOnly
                           ? ("INS (" + juce::String(track.devices.size()) + ")")
                           : (narrow ? "INS" : "INSERTS"),
                       titleR, juce::Justification::centredLeft, true);

            // Menu & '+' buttons
            g.setColour(theme::textMuted);
            g.drawText("v", geom.insertsMenuBtn, juce::Justification::centred, false);
            g.setColour(theme::accentCyan);
            g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
            g.drawText("+", geom.insertsAddBtn, juce::Justification::centred, false);

            if (!geom.compactInsertsOnly && !geom.insertsList.isEmpty())
            {
                g.setColour(theme::bgDarkest.withAlpha(0.65f));
                g.fillRoundedRectangle(geom.insertsList.toFloat(), 2.0f);

                const int maxRows = std::max(1, geom.insertsList.getHeight() / geom.insertRowHeight);
                const int numDev = std::min(static_cast<int>(track.devices.size()), maxRows);
                for (int i = 0; i < numDev; ++i)
                {
                    const auto& dev = track.devices[static_cast<size_t>(i)];
                    juce::Rectangle<int> row(geom.insertsList.getX() + 1,
                                             geom.insertsList.getY() + i * geom.insertRowHeight,
                                             geom.insertsList.getWidth() - 2,
                                             geom.insertRowHeight - 1);
                    const bool effBypassed = dev.bypassed || track.insertsBypassed;
                    g.setColour(effBypassed ? theme::bgSurface.darker(0.35f) : theme::bgSurface);
                    g.fillRoundedRectangle(row.toFloat(), 2.0f);

                    // Individual plugin bypass LED
                    g.setColour(dev.bypassed ? theme::textMuted.withAlpha(0.45f)
                                             : (track.insertsBypassed ? theme::accentMute : theme::accentCyan));
                    g.fillEllipse(static_cast<float>(row.getX() + 3),
                                  static_cast<float>(row.getCentreY() - 3), 6.0f, 6.0f);

                    g.setColour(effBypassed ? theme::textMuted : theme::textPrimary);
                    g.setFont(juce::Font(juce::FontOptions(9.0f)));
                    g.drawText(dev.name, row.withTrimmedLeft(12).withTrimmedRight(2),
                               juce::Justification::centredLeft, true);
                }
            }
        }

        // 3. Sends section
        if (geom.showSends)
        {
            g.setColour(theme::bgDarkest.brighter(0.05f));
            g.fillRoundedRectangle(geom.sendsHeader.toFloat(), 2.0f);
            g.setColour(theme::textSecondary);
            g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
            g.drawText(narrow ? "SND" : "SENDS",
                       geom.sendsHeader.withRight(geom.sendsAddBtn.getX()).reduced(3, 0),
                       juce::Justification::centredLeft, false);
            g.setColour(theme::accentGreen);
            g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
            g.drawText("+", geom.sendsAddBtn, juce::Justification::centred, false);

            g.setColour(theme::bgDarkest.withAlpha(0.65f));
            g.fillRoundedRectangle(geom.sendsList.toFloat(), 2.0f);

            const int maxRows = std::max(1, geom.sendsList.getHeight() / geom.sendRowHeight);
            const int numSends = std::min(static_cast<int>(track.sends.size()), maxRows);
            for (int i = 0; i < numSends; ++i)
            {
                const auto& snd = track.sends[static_cast<size_t>(i)];
                juce::Rectangle<int> row(geom.sendsList.getX() + 1,
                                         geom.sendsList.getY() + i * geom.sendRowHeight,
                                         geom.sendsList.getWidth() - 2,
                                         geom.sendRowHeight - 1);
                g.setColour(theme::bgSurface.darker(0.15f));
                g.fillRoundedRectangle(row.toFloat(), 2.0f);

                // Level bar fill behind destination name
                const float norm = mixer_math::dbToFaderNorm(snd.levelDb);
                auto barR = row.withTrimmedLeft(30);
                if (!snd.bypassed && norm > 0.01f)
                {
                    g.setColour((snd.preFader ? theme::accentCyan : theme::accentAmber).withAlpha(0.35f));
                    g.fillRoundedRectangle(barR.withWidth(static_cast<int>(barR.getWidth() * norm)).toFloat(), 2.0f);
                }

                // Bypass LED
                g.setColour(snd.bypassed ? theme::textMuted.withAlpha(0.4f) : theme::accentGreen);
                g.fillEllipse(static_cast<float>(row.getX() + 3), static_cast<float>(row.getCentreY() - 3), 6.0f, 6.0f);

                // Pre/Post pill
                g.setColour(snd.preFader ? theme::accentCyan : theme::textMuted);
                g.setFont(juce::Font(juce::FontOptions(7.5f, juce::Font::bold)));
                g.drawText(snd.preFader ? "PRE" : "PST", row.getX() + 11, row.getY(), 19, row.getHeight(),
                           juce::Justification::centred, false);

                // Destination name
                juce::String dstName = "Main";
                if (snd.targetChannelId != kMainChannelId)
                {
                    if (const auto* dt = owner.cachedProject.findTrackById(snd.targetChannelId))
                        dstName = dt->name;
                }
                g.setColour(snd.bypassed ? theme::textMuted : theme::textPrimary);
                g.setFont(juce::Font(juce::FontOptions(8.5f)));
                g.drawText(dstName, barR.reduced(2, 0), juce::Justification::centredLeft, true);
            }
        }

        // 4. I/O section (Input & Output)
        if (!geom.ioSection.isEmpty())
        {
            auto drawIoPill = [&](juce::Rectangle<int> r, const juce::String& prefix, const juce::String& val, juce::Colour accent) {
                g.setColour(theme::bgDarkest);
                g.fillRoundedRectangle(r.toFloat(), 2.0f);
                g.setColour(theme::borderSubtle);
                g.drawRoundedRectangle(r.toFloat(), 2.0f, 0.7f);
                g.setColour(accent);
                g.setFont(juce::Font(juce::FontOptions(8.0f, juce::Font::bold)));
                g.drawText(prefix, r.getX() + 3, r.getY(), 16, r.getHeight(), juce::Justification::centredLeft, false);
                g.setColour(theme::textPrimary);
                g.setFont(juce::Font(juce::FontOptions(8.5f)));
                g.drawText(val, r.withTrimmedLeft(18).withTrimmedRight(3), juce::Justification::centredLeft, true);
            };

            juce::String outLabel = "Main";
            if (track.outputTargetId.isNotEmpty() && track.outputTargetId != kMainChannelId)
            {
                if (const auto* ot = owner.cachedProject.findTrackById(track.outputTargetId))
                    outLabel = ot->name;
            }
            drawIoPill(geom.ioInputRect, "IN", track.inputBus, theme::accentGreen);
            drawIoPill(geom.ioOutputRect, "OUT", outLabel, theme::accentCyan);
        }

        // 5. Pan Slider (center-out fill + exact <C>, L30, R72, <L>, <R> readout!)
        {
            const auto pr = geom.panRect.toFloat();
            g.setColour(theme::bgDarkest);
            g.fillRoundedRectangle(pr, 3.0f);
            g.setColour(theme::borderSubtle);
            g.drawRoundedRectangle(pr, 3.0f, 0.8f);

            if (track.type != TrackType::Vca)
            {
                const float midX = pr.getCentreX();
                const float clampedPan = std::clamp(track.pan, -1.0f, 1.0f);
                const float halfW = pr.getWidth() * 0.5f - 2.0f;
                if (std::abs(clampedPan) > 0.005f)
                {
                    const float fillW = std::abs(clampedPan) * halfW;
                    const float fillX = clampedPan < 0.0f ? (midX - fillW) : midX;
                    g.setColour(theme::accentCyan.withAlpha(0.75f));
                    g.fillRoundedRectangle(fillX, pr.getY() + 2.0f, fillW, pr.getHeight() - 4.0f, 1.5f);
                }
                // Center tick
                g.setColour(theme::textMuted.withAlpha(0.6f));
                g.fillRect(midX - 0.5f, pr.getY() + 1.0f, 1.0f, pr.getHeight() - 2.0f);

                g.setColour(theme::textPrimary);
                g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
                g.drawText(mixer_math::formatPanReadout(track.pan), geom.panRect, juce::Justification::centred, false);
            }
            else
            {
                g.setColour(theme::accentAmber.withAlpha(0.8f));
                g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
                g.drawText("VCA CTRL", geom.panRect, juce::Justification::centred, false);
            }
        }

        // 6. 2x2 Buttons: M (red; distinct soloMuted visual!), S (yellow; Solo Safe ring), R (no Bus/FX/VCA), I (Monitor / Bus Mono)
        const bool isSoloMuted = (trackIdx < static_cast<int>(owner.cachedPlan.channels.size()))
            && owner.cachedPlan.channels[static_cast<size_t>(trackIdx)].soloMuted;

        auto drawBtn = [&](juce::Rectangle<int> r, const juce::String& lbl, juce::Colour bg,
                           juce::Colour fg, juce::Colour border, bool enabled = true) {
            g.setColour(enabled ? bg : theme::bgDarkest.withAlpha(0.35f));
            g.fillRoundedRectangle(r.toFloat(), 2.5f);
            g.setColour(enabled ? border : theme::borderSubtle.withAlpha(0.25f));
            g.drawRoundedRectangle(r.toFloat(), 2.5f, 0.9f);
            if (enabled)
            {
                g.setColour(fg);
                g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
                g.drawText(lbl, r, juce::Justification::centred, false);
            }
        };

        // M button: Red when manually muted; distinct dark-amber hatched border & muted text when solo-muted!
        if (track.muted)
            drawBtn(geom.btnM, "M", theme::accentRed, juce::Colours::white, theme::accentRed.brighter(0.2f));
        else if (isSoloMuted)
            drawBtn(geom.btnM, "m", juce::Colour(0xff3b2f10), theme::accentSolo.withAlpha(0.9f), theme::accentAmber);
        else
            drawBtn(geom.btnM, "M", theme::bgSurface, theme::textSecondary, theme::borderSubtle);

        // S button: Yellow when soloed; subtle cyan border indicator when Solo Safe is ON (FX channels)
        if (track.soloed)
            drawBtn(geom.btnS, "S", theme::accentSolo, juce::Colour(0xff0b0e14), theme::accentSolo.brighter(0.2f));
        else
            drawBtn(geom.btnS, track.soloSafe ? "S*" : "S", theme::bgSurface,
                    track.soloSafe ? theme::accentCyan : theme::textSecondary,
                    track.soloSafe ? theme::accentCyan.withAlpha(0.8f) : theme::borderSubtle);

        // R button: omitted/disabled on Bus, FX, VCA
        const bool canRecord = (track.type != TrackType::Bus && track.type != TrackType::Fx && track.type != TrackType::Vca);
        drawBtn(geom.btnR, canRecord ? "R" : "",
                track.armed ? theme::accentRed : theme::bgSurface,
                track.armed ? juce::Colours::white : theme::textSecondary,
                track.armed ? theme::accentRed.brighter(0.2f) : theme::borderSubtle,
                canRecord);

        // I button: Monitor input (or Mono/Stereo switch on Bus!)
        if (track.type == TrackType::Bus)
        {
            drawBtn(geom.btnI, track.busMonoMode ? "MO" : "ST",
                    track.busMonoMode ? theme::accentAmber : theme::bgSurface,
                    track.busMonoMode ? juce::Colour(0xff0b0e14) : theme::accentCyan,
                    track.busMonoMode ? theme::accentAmber : theme::borderSubtle);
        }
        else if (track.type != TrackType::Vca)
        {
            drawBtn(geom.btnI, "I",
                    track.monitorInput ? theme::accentCyan : theme::bgSurface,
                    track.monitorInput ? juce::Colour(0xff0b0e14) : theme::textSecondary,
                    track.monitorInput ? theme::accentCyan.brighter(0.2f) : theme::borderSubtle);
        }
        else
        {
            drawBtn(geom.btnI, "", theme::bgDarkest, theme::textMuted, theme::borderSubtle, false);
        }

        // 7. Editable Level in dB
        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(geom.dbRect.toFloat(), 2.5f);
        g.setColour(theme::borderSubtle);
        g.drawRoundedRectangle(geom.dbRect.toFloat(), 2.5f, 0.8f);
        g.setColour(track.volumeDb > 0.05f ? theme::accentAmber : theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        g.drawText(mixer_math::formatDbReadout(track.volumeDb), geom.dbRect, juce::Justification::centred, false);

        // 8. Fader + Scale Ticks + Stereo Peak/RMS Meter + Small Group Indicator
        drawFaderScaleTicks(g, geom.ticksRect.toFloat(), !narrow);
        drawStudioFaderCap(g, geom.faderTrack.toFloat(), track.volumeDb, faderCapColourForType(track.type));

        if (track.type != TrackType::Vca)
        {
            MeterBallistics mb;
            if (trackIdx < static_cast<int>(owner.channelMeters.size()))
                mb = owner.channelMeters[static_cast<size_t>(trackIdx)];
            drawConsoleMeter(g, geom.meterRect.toFloat(),
                             mb.dispPeakL, mb.dispPeakR,
                             mb.holdPeakL, mb.holdPeakR,
                             mb.dispRmsL, mb.dispRmsR,
                             mb.clipL, mb.clipR,
                             showRms);
        }

        // Small Group & VCA indicator pill below fader
        {
            const auto* grp = track.groupId.isNotEmpty() ? owner.cachedProject.findGroupById(track.groupId) : nullptr;
            const auto* vca = track.vcaChannelId.isNotEmpty() ? owner.cachedProject.findTrackById(track.vcaChannelId) : nullptr;
            if (grp != nullptr)
            {
                const bool suspended = owner.cachedProject.mixerSettings.groupsSuspended || !grp->enabled;
                g.setColour(suspended ? theme::bgSurface : grp->colour.withAlpha(0.85f));
                g.fillRoundedRectangle(geom.groupPill.toFloat(), 2.0f);
                g.setColour(suspended ? theme::textMuted : mixer_math::contrastTextForColour(grp->colour));
                g.setFont(juce::Font(juce::FontOptions(8.0f, juce::Font::bold)));
                g.drawText(suspended ? ("(" + grp->name + ")") : grp->name,
                           geom.groupPill, juce::Justification::centred, true);
            }
            else if (vca != nullptr)
            {
                g.setColour(theme::accentAmber.withAlpha(0.25f));
                g.fillRoundedRectangle(geom.groupPill.toFloat(), 2.0f);
                g.setColour(theme::accentAmber);
                g.setFont(juce::Font(juce::FontOptions(8.0f, juce::Font::bold)));
                g.drawText("VCA: " + vca->name, geom.groupPill, juce::Justification::centred, true);
            }
            else
            {
                g.setColour(theme::bgDarkest.withAlpha(0.45f));
                g.fillRoundedRectangle(geom.groupPill.toFloat(), 2.0f);
            }
        }

        // 9. Automation Mode
        {
            const auto aCol = automationColour(track.automationMode);
            g.setColour(theme::bgDarkest);
            g.fillRoundedRectangle(geom.autoRect.toFloat(), 2.0f);
            g.setColour(aCol.withAlpha(0.55f));
            g.drawRoundedRectangle(geom.autoRect.toFloat(), 2.0f, 0.8f);
            g.setColour(aCol);
            g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
            g.drawText(mixer_math::automationModeName(track.automationMode), geom.autoRect, juce::Justification::centred, false);
        }

        // 10. Channel Number + Channel Type Icon
        {
            auto ir = geom.indexRow;
            auto iconR = ir.removeFromRight(15);
            drawTrackTypeIcon(g, iconR.toFloat(), track.type, faderCapColourForType(track.type));
            g.setColour(theme::textSecondary);
            g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
            g.drawText(juce::String(trackIdx + 1) + (narrow ? "" : ("  " + juce::String(shortTypeTag(track.type)))),
                       ir, juce::Justification::centredLeft, false);
        }

        // 11. Track Name on Track-Coloured Background (Automatic WCAG black/white contrast text!)
        {
            g.setColour(track.colour);
            g.fillRoundedRectangle(geom.nameRect.toFloat(), 2.5f);
            g.setColour(mixer_math::contrastTextForColour(track.colour));
            g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
            g.drawText(track.name, geom.nameRect.reduced(3, 0), juce::Justification::centred, true);
        }
    }

    ConsoleMixerView& owner;
    int lastRenderedChannelCount = 0;

    DragMode dragMode = DragMode::None;
    juce::String dragPrimaryTrackId;
    juce::Point<int> dragStartMousePos;
    juce::Rectangle<int> dragFaderTrackRect;
    float dragStartPrimaryValue = 0.0f;
    float dragStartPrimaryNorm = 0.75f;
    std::map<juce::String, float> dragStartValues;
    int dragSendSlot = -1;
    int dragInsertSourceSlot = -1;
    int insertDropVisIdx = -1;
    int insertDropSlot = 0;
    int insertDropIndicatorY = 0;
    bool insertDragCopy = false;

    EditMode editingMode = EditMode::None;
    juce::String editingTrackId;
    std::unique_ptr<juce::TextEditor> inlineEditor;
};

// =============================================================================
// Pinned Right Main Channel + Optional Listen Bus Strip
// =============================================================================
class ConsoleMixerView::MainAndListenPanel : public juce::Component
{
public:
    explicit MainAndListenPanel(ConsoleMixerView& ownerRef) : owner(ownerRef)
    {
        setOpaque(true);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(theme::bgDarkest);

        auto area = getLocalBounds();
        if (owner.cachedProject.listenBus.enabled)
        {
            auto listenArea = area.removeFromLeft(kListenStripWidth);
            paintListenStrip(g, listenArea);
        }
        paintMainStrip(g, area);
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        dismissEditor();

        const bool hasListen = owner.cachedProject.listenBus.enabled;
        if (hasListen && e.x < kListenStripWidth)
        {
            handleListenMouseDown(e, getLocalBounds().removeFromLeft(kListenStripWidth));
            return;
        }

        auto mainArea = hasListen ? getLocalBounds().withTrimmedLeft(kListenStripWidth) : getLocalBounds();
        handleMainMouseDown(e, mainArea);
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (dragTarget == DragTarget::None)
            return;

        const float fine = e.mods.isShiftDown() ? 0.15f : 1.0f;
        const float travel = std::max(24.0f, static_cast<float>(dragFaderRect.getHeight() - 22));
        const float dyNorm = static_cast<float>(dragStartY - e.y) / travel * fine;
        const float newNorm = std::clamp(dragStartNorm + dyNorm, 0.0f, 1.0f);
        const float newDb = mixer_math::faderNormToDb(newNorm);

        if (dragTarget == DragTarget::MainFader)
        {
            owner.audioEngine.mutateMixerFast([newDb](Project& p) {
                p.masterVolumeDb = newDb;
            }, false, false);
        }
        else if (dragTarget == DragTarget::ListenFader)
        {
            owner.audioEngine.mutateMixerFast([newDb](Project& p) {
                p.listenBus.volumeDb = newDb;
            }, false, false);
        }
        owner.cachedProject = owner.audioEngine.getProjectCopy();
        repaint();
    }

    void mouseUp(const juce::MouseEvent&) override
    {
        if (dragTarget != DragTarget::None)
        {
            dragTarget = DragTarget::None;
            owner.notifyProjectChanged();
        }
    }

    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
    {
        const float sign = (wheel.deltaY > 0.0f) ? 1.0f : (wheel.deltaY < 0.0f ? -1.0f : 0.0f);
        if (std::abs(sign) < 0.5f)
            return;
        const float step = (e.mods.isShiftDown() ? 0.1f : 0.5f) * sign;

        if (owner.cachedProject.listenBus.enabled && e.x < kListenStripWidth)
        {
            owner.audioEngine.mutateMixerFast([step](Project& p) {
                const float cur = (p.listenBus.volumeDb <= -96.0f) ? -60.0f : p.listenBus.volumeDb;
                p.listenBus.volumeDb = std::clamp(cur + step, kFaderMinDb, kFaderMaxDb);
            }, false, true);
        }
        else
        {
            owner.audioEngine.mutateMixerFast([step](Project& p) {
                const float cur = (p.masterVolumeDb <= -96.0f) ? -60.0f : p.masterVolumeDb;
                p.masterVolumeDb = std::clamp(cur + step, kFaderMinDb, kFaderMaxDb);
            }, false, true);
        }
        owner.notifyProjectChanged();
    }

private:
    enum class DragTarget { None, MainFader, ListenFader };

    struct MainLayout
    {
        juce::Rectangle<int> preInsHdr, preInsAdd, preInsList;
        juce::Rectangle<int> postInsHdr, postInsAdd, postInsList;
        juce::Rectangle<int> btnMetro, btnMono, btnLim, btnDim;
        juce::Rectangle<int> peakReadoutRect;
        juce::Rectangle<int> lufsRect;
        juce::Rectangle<int> dbRect;
        juce::Rectangle<int> btnMute;
        juce::Rectangle<int> faderTrack;
        juce::Rectangle<int> ticksRect;
        juce::Rectangle<int> meterRect;
        juce::Rectangle<int> nameRect;
        bool showPreIns = false;
        bool showPostIns = false;
    };

    MainLayout computeMainLayout(juce::Rectangle<int> area) const
    {
        MainLayout ml;
        auto r = area.reduced(4, 0);
        r.removeFromTop(5); // Gold top bar

        // Always visible bottom: Main Banner + dB/Mute row + LUFS + Peak L/R + Controls + Fader/Meter
        ml.nameRect = r.removeFromBottom(22);
        r.removeFromBottom(2);

        auto dbRow = r.removeFromBottom(18);
        ml.btnMute = dbRow.removeFromRight(28);
        dbRow.removeFromRight(3);
        ml.dbRect = dbRow;
        r.removeFromBottom(2);

        ml.lufsRect = r.removeFromBottom(17);
        r.removeFromBottom(2);

        ml.peakReadoutRect = r.removeFromBottom(16);
        r.removeFromBottom(2);

        auto utilRow = r.removeFromBottom(18);
        const int uW = (utilRow.getWidth() - 6) / 4;
        ml.btnMetro = utilRow.removeFromLeft(uW); utilRow.removeFromLeft(2);
        ml.btnMono  = utilRow.removeFromLeft(uW); utilRow.removeFromLeft(2);
        ml.btnLim   = utilRow.removeFromLeft(uW); utilRow.removeFromLeft(2);
        ml.btnDim   = utilRow;
        r.removeFromBottom(3);

        // Split remaining between Pre/Post Inserts and Dual-Meter + Fader Bay
        const int minFaderH = 82;
        const int maxInsH = std::max(0, r.getHeight() - minFaderH);
        if (maxInsH >= 68)
        {
            const int eachH = std::min(52, maxInsH / 2);
            auto preBox = r.removeFromTop(eachH);
            ml.preInsHdr = preBox.removeFromTop(14);
            ml.preInsAdd = ml.preInsHdr.withLeft(ml.preInsHdr.getRight() - 16);
            ml.preInsList = preBox;
            r.removeFromTop(2);

            auto postBox = r.removeFromTop(eachH);
            ml.postInsHdr = postBox.removeFromTop(14);
            ml.postInsAdd = ml.postInsHdr.withLeft(ml.postInsHdr.getRight() - 16);
            ml.postInsList = postBox;
            r.removeFromTop(2);

            ml.showPreIns = true;
            ml.showPostIns = true;
        }
        else if (maxInsH >= 32)
        {
            ml.preInsHdr = r.removeFromTop(15);
            ml.preInsAdd = ml.preInsHdr.withLeft(ml.preInsHdr.getRight() - 16);
            r.removeFromTop(1);
            ml.postInsHdr = r.removeFromTop(15);
            ml.postInsAdd = ml.postInsHdr.withLeft(ml.postInsHdr.getRight() - 16);
            r.removeFromTop(2);
            ml.showPreIns = true;
            ml.showPostIns = true;
        }

        // Fader + Dual High-Precision Meter
        ml.meterRect = r.removeFromRight(30);
        r.removeFromRight(4);
        ml.ticksRect = r.removeFromLeft(24);
        ml.faderTrack = r;

        return ml;
    }

    void paintMainStrip(juce::Graphics& g, juce::Rectangle<int> area)
    {
        g.setColour(theme::bgSurface.darker(0.18f));
        g.fillRect(area);
        g.setColour(theme::borderStrong);
        g.fillRect(area.getX(), area.getY(), 2, area.getHeight());
        g.setColour(theme::accentAmber);
        g.fillRect(area.getX() + 2, area.getY(), area.getWidth() - 2, 4);

        const auto& p = owner.cachedProject;
        const auto ml = computeMainLayout(area);

        auto paintMainInsList = [&](juce::Rectangle<int> hdr, juce::Rectangle<int> addBtn,
                                    juce::Rectangle<int> listR, const juce::String& title,
                                    const std::vector<DeviceState>& devs) {
            g.setColour(theme::bgDarkest);
            g.fillRoundedRectangle(hdr.toFloat(), 2.0f);
            g.setColour(theme::textSecondary);
            g.setFont(juce::Font(juce::FontOptions(8.0f, juce::Font::bold)));
            g.drawText(title + " (" + juce::String(devs.size()) + ")",
                       hdr.withRight(addBtn.getX()).reduced(3, 0), juce::Justification::centredLeft, true);
            g.setColour(theme::accentAmber);
            g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
            g.drawText("+", addBtn, juce::Justification::centred, false);

            if (!listR.isEmpty())
            {
                g.setColour(theme::bgDarkest.withAlpha(0.65f));
                g.fillRoundedRectangle(listR.toFloat(), 2.0f);
                const int rowH = 15;
                const int maxRows = std::max(1, listR.getHeight() / rowH);
                for (int i = 0; i < std::min(static_cast<int>(devs.size()), maxRows); ++i)
                {
                    const auto& d = devs[static_cast<size_t>(i)];
                    juce::Rectangle<int> rr(listR.getX() + 1, listR.getY() + i * rowH, listR.getWidth() - 2, rowH - 1);
                    g.setColour(d.bypassed ? theme::bgSurface.darker(0.35f) : theme::bgSurface);
                    g.fillRoundedRectangle(rr.toFloat(), 2.0f);
                    g.setColour(d.bypassed ? theme::textMuted : theme::accentAmber);
                    g.fillEllipse(static_cast<float>(rr.getX() + 3), static_cast<float>(rr.getCentreY() - 3), 5.5f, 5.5f);
                    g.setColour(d.bypassed ? theme::textMuted : theme::textPrimary);
                    g.setFont(juce::Font(juce::FontOptions(8.5f)));
                    g.drawText(d.name, rr.withTrimmedLeft(11), juce::Justification::centredLeft, true);
                }
            }
        };

        if (ml.showPreIns)
            paintMainInsList(ml.preInsHdr, ml.preInsAdd, ml.preInsList, "PRE INS", p.mainChannel.preFaderInserts);
        if (ml.showPostIns)
            paintMainInsList(ml.postInsHdr, ml.postInsAdd, ml.postInsList, "POST INS", p.mainChannel.postFaderInserts);

        // Dual High-Precision Meter + Scale Ticks + Gold Master Fader
        drawFaderScaleTicks(g, ml.ticksRect.toFloat(), true);
        drawStudioFaderCap(g, ml.faderTrack.toFloat(), p.masterVolumeDb, theme::accentAmber);
        drawConsoleMeter(g, ml.meterRect.toFloat(),
                         owner.mainMeterBallistics.dispPeakL, owner.mainMeterBallistics.dispPeakR,
                         owner.mainMeterBallistics.holdPeakL, owner.mainMeterBallistics.holdPeakR,
                         owner.mainMeterBallistics.dispRmsL, owner.mainMeterBallistics.dispRmsR,
                         owner.mainMeterBallistics.clipL, owner.mainMeterBallistics.clipR,
                         p.mixerSettings.showRmsMeters);

        // Utility buttons: Metronome, Mono Check, Limiter, Dim Solo
        auto drawUtil = [&](juce::Rectangle<int> r, const char* txt, bool on, juce::Colour onCol) {
            g.setColour(on ? onCol : theme::bgDarkest);
            g.fillRoundedRectangle(r.toFloat(), 2.5f);
            g.setColour(on ? onCol.brighter(0.2f) : theme::borderSubtle);
            g.drawRoundedRectangle(r.toFloat(), 2.5f, 0.8f);
            g.setColour(on ? juce::Colour(0xff0b0e14) : theme::textSecondary);
            g.setFont(juce::Font(juce::FontOptions(8.0f, juce::Font::bold)));
            g.drawText(txt, r, juce::Justification::centred, false);
        };
        drawUtil(ml.btnMetro, "MTR", p.metronomeEnabled, theme::accentAmber);
        drawUtil(ml.btnMono,  "MONO", p.mainChannel.monoCheck, theme::accentCyan);
        drawUtil(ml.btnLim,   "LIM", p.masterLimiterEnabled, theme::accentGreen);
        drawUtil(ml.btnDim,   "DIM", p.dimSoloEnabled, theme::accentSolo);

        // Numeric Peak L & R Readout (clickable to reset overload!)
        {
            const bool clipped = owner.mainMeterBallistics.clipL || owner.mainMeterBallistics.clipR;
            g.setColour(clipped ? theme::accentRed.withAlpha(0.25f) : theme::bgDarkest);
            g.fillRoundedRectangle(ml.peakReadoutRect.toFloat(), 2.0f);
            g.setColour(clipped ? theme::accentRed : theme::borderSubtle);
            g.drawRoundedRectangle(ml.peakReadoutRect.toFloat(), 2.0f, 0.8f);

            const juce::String pkTxt = "L " + formatPeakDb(owner.mainMeterBallistics.holdPeakL)
                                     + "  |  R " + formatPeakDb(owner.mainMeterBallistics.holdPeakR);
            g.setColour(clipped ? theme::accentRed.brighter(0.2f) : theme::textSecondary);
            g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
            g.drawText(pkTxt, ml.peakReadoutRect, juce::Justification::centred, false);
        }

        // ITU-R BS.1770-4 LUFS Readout (M / S / I)
        {
            g.setColour(theme::bgDarkest);
            g.fillRoundedRectangle(ml.lufsRect.toFloat(), 2.0f);
            g.setColour(theme::borderSubtle);
            g.drawRoundedRectangle(ml.lufsRect.toFloat(), 2.0f, 0.7f);
            const juce::String lufsTxt = "LUFS M:" + formatLufs(owner.lastTelemetry.masterLufsMomentary)
                                       + " I:" + formatLufs(owner.lastTelemetry.masterLufsIntegrated);
            g.setColour(theme::accentCyan);
            g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
            g.drawText(lufsTxt, ml.lufsRect, juce::Justification::centred, true);
        }

        // Editable Main dB + Mute button
        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(ml.dbRect.toFloat(), 2.5f);
        g.setColour(theme::borderSubtle);
        g.drawRoundedRectangle(ml.dbRect.toFloat(), 2.5f, 0.8f);
        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        g.drawText(mixer_math::formatDbReadout(p.masterVolumeDb) + " dB", ml.dbRect, juce::Justification::centred, false);

        g.setColour(p.mainChannel.muted ? theme::accentRed : theme::bgSurface);
        g.fillRoundedRectangle(ml.btnMute.toFloat(), 2.5f);
        g.setColour(p.mainChannel.muted ? juce::Colours::white : theme::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
        g.drawText("M", ml.btnMute, juce::Justification::centred, false);

        // Main Banner
        g.setColour(theme::accentAmber);
        g.fillRoundedRectangle(ml.nameRect.toFloat(), 2.5f);
        g.setColour(juce::Colour(0xff0b0e14));
        g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
        g.drawText("MAIN OUT", ml.nameRect, juce::Justification::centred, false);
    }

    void paintListenStrip(juce::Graphics& g, juce::Rectangle<int> area)
    {
        g.setColour(theme::bgPanel.interpolatedWith(theme::accentCyan, 0.08f));
        g.fillRect(area);
        g.setColour(theme::borderStrong);
        g.fillRect(area.getX(), area.getY(), 1, area.getHeight());
        g.setColour(theme::accentCyan);
        g.fillRect(area.getX() + 1, area.getY(), area.getWidth() - 1, 4);

        const auto& lb = owner.cachedProject.listenBus;
        auto r = area.reduced(4, 0);
        r.removeFromTop(6);

        auto nameR = r.removeFromBottom(22);
        r.removeFromBottom(2);
        auto dbR = r.removeFromBottom(18);
        r.removeFromBottom(2);
        auto dimBtnR = r.removeFromTop(18);
        r.removeFromTop(2);
        auto soloBtnR = r.removeFromTop(18);
        r.removeFromTop(2);
        auto outR = r.removeFromTop(16);
        r.removeFromTop(3);

        // Buttons
        g.setColour(lb.dimActive ? theme::accentAmber : theme::bgDarkest);
        g.fillRoundedRectangle(dimBtnR.toFloat(), 2.5f);
        g.setColour(lb.dimActive ? juce::Colour(0xff0b0e14) : theme::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
        g.drawText("DIM MAIN", dimBtnR, juce::Justification::centred, false);

        g.setColour(lb.soloThroughListenBus ? theme::accentCyan : theme::bgDarkest);
        g.fillRoundedRectangle(soloBtnR.toFloat(), 2.5f);
        g.setColour(lb.soloThroughListenBus ? juce::Colour(0xff0b0e14) : theme::textSecondary);
        g.drawText("SOLO>LST", soloBtnR, juce::Justification::centred, false);

        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(outR.toFloat(), 2.0f);
        g.setColour(theme::accentCyan);
        g.setFont(juce::Font(juce::FontOptions(8.0f)));
        g.drawText(lb.outputBus, outR, juce::Justification::centred, true);

        auto meterR = r.removeFromRight(14);
        r.removeFromRight(2);
        drawStudioFaderCap(g, r.toFloat(), lb.volumeDb, theme::accentCyan);
        drawConsoleMeter(g, meterR.toFloat(),
                         owner.listenMeterBallistics.dispPeakL, owner.listenMeterBallistics.dispPeakR,
                         owner.listenMeterBallistics.holdPeakL, owner.listenMeterBallistics.holdPeakR,
                         owner.listenMeterBallistics.dispRmsL, owner.listenMeterBallistics.dispRmsR,
                         owner.listenMeterBallistics.clipL, owner.listenMeterBallistics.clipR,
                         owner.cachedProject.mixerSettings.showRmsMeters);

        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(dbR.toFloat(), 2.0f);
        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
        g.drawText(mixer_math::formatDbReadout(lb.volumeDb), dbR, juce::Justification::centred, false);

        g.setColour(theme::accentCyan);
        g.fillRoundedRectangle(nameR.toFloat(), 2.5f);
        g.setColour(juce::Colour(0xff0b0e14));
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        g.drawText("LISTEN", nameR, juce::Justification::centred, false);
    }

    void handleListenMouseDown(const juce::MouseEvent& e, juce::Rectangle<int> area)
    {
        auto r = area.reduced(4, 0);
        r.removeFromTop(6);
        r.removeFromBottom(24); // name
        r.removeFromBottom(20); // dB
        auto dimBtnR = r.removeFromTop(18);
        r.removeFromTop(2);
        auto soloBtnR = r.removeFromTop(18);
        r.removeFromTop(20);

        if (dimBtnR.contains(e.getPosition()))
        {
            owner.audioEngine.mutateMixerFast([](Project& p) { p.listenBus.dimActive = !p.listenBus.dimActive; }, false, true);
            owner.notifyProjectChanged();
            return;
        }
        if (soloBtnR.contains(e.getPosition()))
        {
            owner.audioEngine.mutateMixerFast([](Project& p) { p.listenBus.soloThroughListenBus = !p.listenBus.soloThroughListenBus; }, true, true);
            owner.notifyProjectChanged();
            return;
        }
        if (e.mods.isCommandDown())
        {
            owner.audioEngine.mutateMixerFast([](Project& p) { p.listenBus.volumeDb = 0.0f; }, false, true);
            owner.notifyProjectChanged();
            return;
        }
        dragTarget = DragTarget::ListenFader;
        dragFaderRect = r;
        dragStartY = e.y;
        dragStartNorm = mixer_math::dbToFaderNorm(owner.cachedProject.listenBus.volumeDb);
        owner.audioEngine.mutateMixerFast([](Project&) {}, false, true);
    }

    void handleMainMouseDown(const juce::MouseEvent& e, juce::Rectangle<int> area)
    {
        const auto ml = computeMainLayout(area);
        const auto& p = owner.cachedProject;

        if (ml.showPreIns && ml.preInsAdd.contains(e.getPosition()))
        {
            owner.showAddInsertMenu(kMainChannelId, true, false, e.getScreenPosition());
            return;
        }
        if (ml.showPostIns && ml.postInsAdd.contains(e.getPosition()))
        {
            owner.showAddInsertMenu(kMainChannelId, false, true, e.getScreenPosition());
            return;
        }

        auto checkMainInsList = [&](juce::Rectangle<int> listR, bool isPre) -> bool {
            if (!listR.contains(e.getPosition()))
                return false;
            const auto& devs = isPre ? p.mainChannel.preFaderInserts : p.mainChannel.postFaderInserts;
            const int slot = (e.y - listR.getY()) / 15;
            if (slot < 0 || slot >= static_cast<int>(devs.size()))
            {
                owner.showAddInsertMenu(kMainChannelId, isPre, !isPre, e.getScreenPosition());
                return true;
            }
            if (e.mods.isRightButtonDown())
            {
                juce::PopupMenu m;
                m.addItem(1, devs[static_cast<size_t>(slot)].bypassed ? "Ukljuci" : "Bypass");
                m.addItem(2, "Ukloni plugin");
                m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ e.getScreenX(), e.getScreenY(), 1, 1 }),
                                [this, isPre, slot](int c) {
                    owner.audioEngine.mutateProject([isPre, slot, c](Project& pr) {
                        auto& list = isPre ? pr.mainChannel.preFaderInserts : pr.mainChannel.postFaderInserts;
                        if (slot >= static_cast<int>(list.size()))
                            return;
                        if (c == 1)
                            list[static_cast<size_t>(slot)].bypassed = !list[static_cast<size_t>(slot)].bypassed;
                        else if (c == 2)
                            list.erase(list.begin() + slot);
                    }, true);
                    owner.notifyProjectChanged();
                });
                return true;
            }
            // Click toggles bypass
            owner.audioEngine.mutateMixerFast([isPre, slot](Project& pr) {
                auto& list = isPre ? pr.mainChannel.preFaderInserts : pr.mainChannel.postFaderInserts;
                if (slot < static_cast<int>(list.size()))
                    list[static_cast<size_t>(slot)].bypassed = !list[static_cast<size_t>(slot)].bypassed;
            }, false, true);
            owner.notifyProjectChanged();
            return true;
        };

        if (ml.showPreIns && checkMainInsList(ml.preInsList, true))
            return;
        if (ml.showPostIns && checkMainInsList(ml.postInsList, false))
            return;

        if (ml.btnMetro.contains(e.getPosition()))
        {
            owner.audioEngine.mutateMixerFast([](Project& pr) { pr.metronomeEnabled = !pr.metronomeEnabled; }, false, false);
            owner.notifyProjectChanged();
            return;
        }
        if (ml.btnMono.contains(e.getPosition()))
        {
            owner.audioEngine.mutateMixerFast([](Project& pr) { pr.mainChannel.monoCheck = !pr.mainChannel.monoCheck; }, false, true);
            owner.notifyProjectChanged();
            return;
        }
        if (ml.btnLim.contains(e.getPosition()))
        {
            owner.audioEngine.mutateMixerFast([](Project& pr) { pr.masterLimiterEnabled = !pr.masterLimiterEnabled; }, false, true);
            owner.notifyProjectChanged();
            return;
        }
        if (ml.btnDim.contains(e.getPosition()))
        {
            owner.audioEngine.mutateMixerFast([](Project& pr) { pr.dimSoloEnabled = !pr.dimSoloEnabled; }, true, true);
            owner.notifyProjectChanged();
            return;
        }
        if (ml.btnMute.contains(e.getPosition()))
        {
            owner.audioEngine.mutateMixerFast([](Project& pr) { pr.mainChannel.muted = !pr.mainChannel.muted; }, false, true);
            owner.notifyProjectChanged();
            return;
        }
        if (ml.meterRect.contains(e.getPosition()) || ml.peakReadoutRect.contains(e.getPosition()))
        {
            owner.audioEngine.resetMainClip();
            owner.mainMeterBallistics.resetClipVisual();
            repaint();
            return;
        }
        if (ml.lufsRect.contains(e.getPosition()))
        {
            owner.audioEngine.resetLufsMeter();
            owner.notifyStatus("Resetirano integrirano LUFS mjerenje");
            repaint();
            return;
        }
        if (ml.dbRect.contains(e.getPosition()))
        {
            openMainDbEditor(ml.dbRect);
            return;
        }
        if (ml.faderTrack.contains(e.getPosition()))
        {
            if (e.mods.isCommandDown())
            {
                owner.audioEngine.mutateMixerFast([](Project& pr) {
                    pr.masterVolumeDb = 0.0f;
                }, false, true);
                owner.notifyProjectChanged();
                return;
            }
            dragTarget = DragTarget::MainFader;
            dragFaderRect = ml.faderTrack;
            dragStartY = e.y;
            dragStartNorm = mixer_math::dbToFaderNorm(p.masterVolumeDb);
            owner.audioEngine.mutateMixerFast([](Project&) {}, false, true);
        }
    }

    void dismissEditor() { dbEditor.reset(); }

    void openMainDbEditor(juce::Rectangle<int> rect)
    {
        dbEditor = std::make_unique<juce::TextEditor>();
        dbEditor->setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        dbEditor->setColour(juce::TextEditor::backgroundColourId, theme::bgDarkest);
        dbEditor->setColour(juce::TextEditor::textColourId, theme::textPrimary);
        dbEditor->setColour(juce::TextEditor::outlineColourId, theme::accentAmber);
        dbEditor->setJustification(juce::Justification::centred);
        dbEditor->setText(mixer_math::formatDbReadout(owner.cachedProject.masterVolumeDb), false);
        dbEditor->selectAll();
        dbEditor->setBounds(rect.expanded(1, 1));
        dbEditor->onReturnKey = [this] { commitMainDbEditor(); };
        dbEditor->onEscapeKey = [this] { dismissEditor(); };
        dbEditor->onFocusLost = [this] { commitMainDbEditor(); };
        addAndMakeVisible(*dbEditor);
        dbEditor->grabKeyboardFocus();
    }

    void commitMainDbEditor()
    {
        if (!dbEditor)
            return;
        const auto txt = dbEditor->getText();
        dismissEditor();
        float db = 0.0f;
        if (mixer_math::parseDbInput(txt, db))
        {
            owner.audioEngine.mutateMixerFast([db](Project& pr) {
                pr.masterVolumeDb = db;
            }, false, true);
            owner.notifyProjectChanged();
        }
    }

    ConsoleMixerView& owner;
    DragTarget dragTarget = DragTarget::None;
    juce::Rectangle<int> dragFaderRect;
    int dragStartY = 0;
    float dragStartNorm = 0.75f;
    std::unique_ptr<juce::TextEditor> dbEditor;
};

// =============================================================================
// ConsoleMixerView
// =============================================================================
ConsoleMixerView::ConsoleMixerView(AudioEngine& engine) : audioEngine(engine)
{
    toolColumn = std::make_unique<ToolColumn>(*this);
    channelListDrawer = std::make_unique<ChannelListDrawer>(*this);
    stripsCanvas = std::make_unique<VirtualizedStripsCanvas>(*this);
    mainAndListenPanel = std::make_unique<MainAndListenPanel>(*this);

    addAndMakeVisible(*toolColumn);
    addChildComponent(*channelListDrawer);

    viewport.setViewedComponent(stripsCanvas.get(), false);
    viewport.setScrollBarsShown(false, true, false, true);
    viewport.setScrollBarThickness(10);
    addAndMakeVisible(viewport);

    addAndMakeVisible(*mainAndListenPanel);

    cachedProject = audioEngine.getProjectCopy();
    cachedPlan = audioEngine.getMixerPlanCopy();
    rebuildVisibleIndices();
    ensureValidSelection();

    // 60 fps dedicated meter ballistics timer (100% lock-free audio telemetry!)
    startTimerHz(60);
}

ConsoleMixerView::~ConsoleMixerView()
{
    stopTimer();
    viewport.setViewedComponent(nullptr, false);
}

int ConsoleMixerView::getStripWidth() const noexcept
{
    return cachedProject.mixerSettings.narrowChannels ? kNarrowStripWidth : kWideStripWidth;
}

int ConsoleMixerView::getLastRenderedChannelCount() const noexcept
{
    return stripsCanvas ? stripsCanvas->getLastRenderedCount() : 0;
}

void ConsoleMixerView::setDetachedState(bool detached)
{
    detachedState = detached;
    if (toolColumn)
        toolColumn->syncButtons(cachedProject.mixerSettings, detachedState, showChannelListDrawer);
}

void ConsoleMixerView::timerCallback()
{
    if (!isVisible())
        return;

    // 60 fps lock-free telemetry poll
    const auto tel = audioEngine.getTelemetry();
    lastTelemetry = tel;

    if (channelMeters.size() != tel.trackMeters.size())
        channelMeters.resize(tel.trackMeters.size());

    for (size_t i = 0; i < tel.trackMeters.size(); ++i)
        channelMeters[i].update60Fps(tel.trackMeters[i]);

    mainMeterBallistics.update60Fps(tel.masterMeter);
    listenMeterBallistics.update60Fps(tel.listenBusMeter);

    // Also pick up project revisions if detached window is running independently
    const uint64_t rev = audioEngine.getProjectRevision();
    if (rev != lastSyncedRevision)
    {
        lastSyncedRevision = rev;
        cachedProject = audioEngine.getProjectCopy();
        cachedPlan = audioEngine.getMixerPlanCopy();
        rebuildVisibleIndices();
        ensureValidSelection();
        if (toolColumn)
            toolColumn->syncButtons(cachedProject.mixerSettings, detachedState, showChannelListDrawer);
        resized();
    }

    if (stripsCanvas)
        stripsCanvas->repaint();
    if (mainAndListenPanel)
        mainAndListenPanel->repaint();
}

void ConsoleMixerView::syncFromEngine(const Project& project, const EngineTelemetry& tel, int selIdx)
{
    lastTelemetry = tel;
    lastSyncedRevision = audioEngine.getProjectRevision();
    const bool listenChanged = (cachedProject.listenBus.enabled != project.listenBus.enabled);
    const bool widthChanged = (cachedProject.mixerSettings.narrowChannels != project.mixerSettings.narrowChannels);
    const size_t prevVisibleCount = visibleTrackIndices.size();

    cachedProject = project;
    cachedPlan = audioEngine.getMixerPlanCopy();
    selectedTrackIndex = std::clamp(selIdx, 0, std::max(0, static_cast<int>(cachedProject.tracks.size()) - 1));

    // Keep primary selection synced with Arrangement by unique Track::id!
    if (selectedTrackIndex >= 0 && selectedTrackIndex < static_cast<int>(cachedProject.tracks.size()))
    {
        const auto primaryId = cachedProject.tracks[static_cast<size_t>(selectedTrackIndex)].id;
        if (selectedChannelIds.empty() || selectedChannelIds.count(primaryId) == 0)
        {
            selectedChannelIds.clear();
            selectedChannelIds.insert(primaryId);
            anchorChannelId = primaryId;
        }
    }

    rebuildVisibleIndices();
    ensureValidSelection();

    if (channelMeters.size() != tel.trackMeters.size())
        channelMeters.resize(tel.trackMeters.size());
    for (size_t i = 0; i < tel.trackMeters.size(); ++i)
        channelMeters[i].update60Fps(tel.trackMeters[i]);
    mainMeterBallistics.update60Fps(tel.masterMeter);
    listenMeterBallistics.update60Fps(tel.listenBusMeter);

    if (toolColumn)
        toolColumn->syncButtons(cachedProject.mixerSettings, detachedState, showChannelListDrawer);

    if (listenChanged || widthChanged || visibleTrackIndices.size() != prevVisibleCount)
        resized();

    if (stripsCanvas)
        stripsCanvas->repaint();
    if (mainAndListenPanel)
        mainAndListenPanel->repaint();
    if (showChannelListDrawer && channelListDrawer)
        channelListDrawer->repaint();
}

void ConsoleMixerView::rebuildVisibleIndices()
{
    visibleTrackIndices.clear();
    const uint32_t mask = cachedProject.mixerSettings.channelTypeFilterMask;
    visibleTrackIndices.reserve(cachedProject.tracks.size());
    for (size_t i = 0; i < cachedProject.tracks.size(); ++i)
    {
        const auto& tr = cachedProject.tracks[i];
        if (tr.hiddenInMixer)
            continue;
        if ((mask & filterBitForTrackType(tr.type)) == 0u)
            continue;
        visibleTrackIndices.push_back(static_cast<int>(i));
    }
}

void ConsoleMixerView::ensureValidSelection()
{
    for (auto it = selectedChannelIds.begin(); it != selectedChannelIds.end(); )
    {
        if (cachedProject.findTrackById(*it) == nullptr)
            it = selectedChannelIds.erase(it);
        else
            ++it;
    }
    if (selectedChannelIds.empty() && !cachedProject.tracks.empty())
    {
        const int idx = std::clamp(selectedTrackIndex, 0, static_cast<int>(cachedProject.tracks.size()) - 1);
        selectedChannelIds.insert(cachedProject.tracks[static_cast<size_t>(idx)].id);
        anchorChannelId = cachedProject.tracks[static_cast<size_t>(idx)].id;
    }
}

void ConsoleMixerView::selectChannelById(const juce::String& trackId, bool toggleCtrl, bool rangeShift)
{
    const int clickedIdx = cachedProject.findTrackIndexById(trackId);
    if (clickedIdx < 0)
        return;

    if (rangeShift && anchorChannelId.isNotEmpty())
    {
        int visA = -1, visB = -1;
        for (size_t i = 0; i < visibleTrackIndices.size(); ++i)
        {
            const auto& id = cachedProject.tracks[static_cast<size_t>(visibleTrackIndices[i])].id;
            if (id == anchorChannelId) visA = static_cast<int>(i);
            if (id == trackId) visB = static_cast<int>(i);
        }
        if (visA >= 0 && visB >= 0)
        {
            if (!toggleCtrl)
                selectedChannelIds.clear();
            const int lo = std::min(visA, visB);
            const int hi = std::max(visA, visB);
            for (int i = lo; i <= hi; ++i)
                selectedChannelIds.insert(cachedProject.tracks[static_cast<size_t>(visibleTrackIndices[static_cast<size_t>(i)])].id);
        }
        else
        {
            selectedChannelIds.insert(trackId);
        }
    }
    else if (toggleCtrl)
    {
        if (selectedChannelIds.count(trackId) > 0 && selectedChannelIds.size() > 1)
            selectedChannelIds.erase(trackId);
        else
            selectedChannelIds.insert(trackId);
        anchorChannelId = trackId;
    }
    else
    {
        selectedChannelIds.clear();
        selectedChannelIds.insert(trackId);
        anchorChannelId = trackId;
    }

    selectedTrackIndex = clickedIdx;
    if (onTrackSelected)
        onTrackSelected(clickedIdx);

    if (stripsCanvas) stripsCanvas->repaint();
    if (channelListDrawer) channelListDrawer->repaint();
}

std::set<juce::String> ConsoleMixerView::collectAffectedChannels(const juce::String& primaryTrackId,
                                                                 bool checkLinkFader,
                                                                 bool checkLinkMute,
                                                                 bool checkLinkSolo,
                                                                 bool checkLinkRecord) const
{
    std::set<juce::String> result;
    result.insert(primaryTrackId);

    // Include all multi-selected channels if primary is part of selection
    if (selectedChannelIds.count(primaryTrackId) > 0)
    {
        for (const auto& id : selectedChannelIds)
            result.insert(id);
    }

    // Expand across active non-suspended MixerGroups
    if (!cachedProject.mixerSettings.groupsSuspended)
    {
        std::set<juce::String> groupIds;
        for (const auto& id : result)
        {
            if (const auto* t = cachedProject.findTrackById(id))
                if (t->groupId.isNotEmpty())
                    groupIds.insert(t->groupId);
        }
        for (const auto& gid : groupIds)
        {
            const auto* grp = cachedProject.findGroupById(gid);
            if (grp == nullptr || !grp->enabled)
                continue;
            const bool linked = (!checkLinkFader || grp->linkFader)
                             && (!checkLinkMute || grp->linkMute)
                             && (!checkLinkSolo || grp->linkSolo)
                             && (!checkLinkRecord || grp->linkRecord);
            if (!linked)
                continue;
            for (const auto& memberId : grp->memberChannelIds)
                if (cachedProject.findTrackById(memberId) != nullptr)
                    result.insert(memberId);
        }
    }

    return result;
}

// =============================================================================
// Programmatic Mixer Actions (Copy/Paste, Groups, VCA/Bus Creation, Presets)
// =============================================================================
bool ConsoleMixerView::copyChannelSettings(const juce::String& sourceTrackId)
{
    const auto* t = cachedProject.findTrackById(sourceTrackId);
    if (t == nullptr)
        return false;

    clipboard.valid = true;
    clipboard.volumeDb = t->volumeDb;
    clipboard.trimDb = t->trimDb;
    clipboard.pan = t->pan;
    clipboard.phaseInvert = t->phaseInvert;
    clipboard.insertsBypassed = t->insertsBypassed;
    clipboard.busMonoMode = t->busMonoMode;
    clipboard.busMixFx = t->busMixFx;
    clipboard.busMixFxDrive = t->busMixFxDrive;
    clipboard.automationMode = t->automationMode;
    clipboard.devices = t->devices;
    clipboard.sends = t->sends;

    notifyStatus("Kopirane postavke kanala '" + t->name + "'");
    return true;
}

bool ConsoleMixerView::pasteChannelSettings(const std::set<juce::String>& targetTrackIds)
{
    if (!clipboard.valid || targetTrackIds.empty())
        return false;

    const auto clip = clipboard;
    audioEngine.mutateProject([targetTrackIds, clip](Project& p) {
        for (const auto& id : targetTrackIds)
        {
            auto* t = p.findTrackById(id);
            if (t == nullptr)
                continue;
            // Specification Rule: Paste NEVER changes track name, colour, or input!
            t->volumeDb = clip.volumeDb;
            t->trimDb = clip.trimDb;
            t->pan = clip.pan;
            t->phaseInvert = clip.phaseInvert;
            t->insertsBypassed = clip.insertsBypassed;
            t->automationMode = clip.automationMode;
            if (t->type == TrackType::Bus)
            {
                t->busMonoMode = clip.busMonoMode;
                t->busMixFx = clip.busMixFx;
                t->busMixFxDrive = clip.busMixFxDrive;
            }
            if (t->type != TrackType::Vca)
            {
                // Keep any existing instruments on destination track; replace audio effect inserts with fresh IDs
                std::vector<DeviceState> kept;
                for (const auto& d : t->devices)
                    if (d.type == DeviceType::PolySynth || d.type == DeviceType::DrumRack)
                        kept.push_back(d);
                for (auto d : clip.devices)
                {
                    if (d.type == DeviceType::PolySynth || d.type == DeviceType::DrumRack)
                        continue;
                    d.id = makeUniqueId("dev");
                    kept.push_back(std::move(d));
                }
                t->devices = std::move(kept);

                // Copy sends only if they don't form a feedback cycle on destination channel
                t->sends.clear();
                for (auto s : clip.sends)
                {
                    juce::String reason;
                    if (!MixerRoutingGraph::wouldCreateCycle(p, t->id, s.targetChannelId, reason))
                    {
                        s.id = makeUniqueId("snd");
                        t->sends.push_back(std::move(s));
                    }
                }
            }
        }
    }, true);

    notifyStatus("Zalijepljene postavke kanala (naziv, boja i ulaz su sacuvani)");
    notifyProjectChanged();
    return true;
}

bool ConsoleMixerView::groupSelectedTracks()
{
    if (selectedChannelIds.size() < 2)
        return false;

    const auto selIds = selectedChannelIds;
    audioEngine.mutateProject([selIds](Project& p) {
        MixerGroup grp;
        grp.id = makeUniqueId("grp");
        grp.name = "Group " + juce::String(p.mixerGroups.size() + 1);
        static const juce::uint32 kGroupPalette[6] = {
            0xff38bdf8, 0xfff59e0b, 0xff22c55e, 0xffa78bfa, 0xfff43f5e, 0xff14b8a6
        };
        grp.colour = juce::Colour(kGroupPalette[p.mixerGroups.size() % 6]);

        for (const auto& id : selIds)
        {
            if (auto* t = p.findTrackById(id))
            {
                // Detach from any previous group first
                if (t->groupId.isNotEmpty())
                {
                    if (auto* oldG = p.findGroupById(t->groupId))
                    {
                        oldG->memberChannelIds.erase(
                            std::remove(oldG->memberChannelIds.begin(), oldG->memberChannelIds.end(), id),
                            oldG->memberChannelIds.end());
                    }
                }
                t->groupId = grp.id;
                grp.memberChannelIds.push_back(id);
            }
        }
        p.mixerGroups.push_back(std::move(grp));
    }, true);

    notifyStatus("Stvorena grupa za " + juce::String(selectedChannelIds.size()) + " kanala (Ctrl+G)");
    notifyProjectChanged();
    return true;
}

bool ConsoleMixerView::dissolveGroupForChannel(const juce::String& trackId)
{
    const auto* tr = cachedProject.findTrackById(trackId);
    if (tr == nullptr || tr->groupId.isEmpty())
        return false;
    const auto gid = tr->groupId;

    audioEngine.mutateProject([gid](Project& p) {
        for (auto& t : p.tracks)
            if (t.groupId == gid)
                t.groupId.clear();
        p.mixerGroups.erase(
            std::remove_if(p.mixerGroups.begin(), p.mixerGroups.end(), [&gid](const MixerGroup& g) { return g.id == gid; }),
            p.mixerGroups.end());
    }, true);

    notifyStatus("Grupa je rasformirana (Ctrl+Shift+G)");
    notifyProjectChanged();
    return true;
}

juce::String ConsoleMixerView::addVcaForSelectedChannels()
{
    const auto selIds = selectedChannelIds;
    juce::String newVcaId;
    audioEngine.mutateProject([selIds, &newVcaId](Project& p) {
        Track vca = Track::makeNew(TrackType::Vca, static_cast<int>(p.tracks.size()));
        newVcaId = vca.id;
        for (const auto& id : selIds)
        {
            if (auto* t = p.findTrackById(id))
                if (t->type != TrackType::Vca)
                    t->vcaChannelId = newVcaId;
        }
        p.tracks.push_back(std::move(vca));
    }, true);

    notifyStatus("Dodan VCA kanal za odabrane kanale");
    notifyProjectChanged();
    return newVcaId;
}

juce::String ConsoleMixerView::addBusForSelectedChannels()
{
    const auto selIds = selectedChannelIds;
    juce::String newBusId;
    audioEngine.mutateProject([selIds, &newBusId](Project& p) {
        Track bus = Track::makeNew(TrackType::Bus, static_cast<int>(p.tracks.size()));
        newBusId = bus.id;
        p.tracks.push_back(std::move(bus));

        for (const auto& id : selIds)
        {
            if (auto* t = p.findTrackById(id))
            {
                if (t->type == TrackType::Vca || t->id == newBusId)
                    continue;
                juce::String reason;
                if (!MixerRoutingGraph::wouldCreateCycle(p, t->id, newBusId, reason))
                    t->outputTargetId = newBusId;
            }
        }
    }, true);

    notifyStatus("Stvoren Bus kanal i preusmjereni izlazi odabranih kanala");
    notifyProjectChanged();
    return newBusId;
}

juce::String ConsoleMixerView::addChannelOfType(TrackType type)
{
    juce::String newId;
    audioEngine.mutateProject([type, &newId](Project& p) {
        Track t = Track::makeNew(type, static_cast<int>(p.tracks.size()));
        newId = t.id;
        p.tracks.push_back(std::move(t));
    }, true);

    notifyStatus("Dodan novi " + juce::String(shortTypeTag(type)) + " kanal");
    notifyProjectChanged();
    return newId;
}

void ConsoleMixerView::applyTrackPreset(const juce::String& trackId, const juce::String& presetName)
{
    audioEngine.mutateProject([trackId, presetName](Project& p) {
        auto* t = p.findTrackById(trackId);
        if (t == nullptr || t->type == TrackType::Vca)
            return;

        std::vector<DeviceState> kept;
        for (const auto& d : t->devices)
            if (d.type == DeviceType::PolySynth || d.type == DeviceType::DrumRack)
                kept.push_back(d);

        if (presetName == "Vocal Chain")
        {
            auto eq = DeviceState::makeDefault(DeviceType::ParametricEQ);
            eq.setParam("lowGain", -3.0f);
            eq.setParam("hmFreq", 3200.0f);
            eq.setParam("hmGain", 2.8f);
            eq.setParam("highGain", 2.5f);
            auto comp = DeviceState::makeDefault(DeviceType::StudioCompressor);
            comp.setParam("threshold", -18.0f);
            comp.setParam("ratio", 4.0f);
            comp.setParam("makeupDb", 3.0f);
            kept.push_back(std::move(eq));
            kept.push_back(std::move(comp));
        }
        else if (presetName == "Punchy Drums")
        {
            auto eq = DeviceState::makeDefault(DeviceType::ParametricEQ);
            eq.setParam("lowFreq", 75.0f);
            eq.setParam("lowGain", 3.2f);
            eq.setParam("highGain", 2.0f);
            auto comp = DeviceState::makeDefault(DeviceType::StudioCompressor);
            comp.setParam("threshold", -14.0f);
            comp.setParam("ratio", 5.0f);
            comp.setParam("attackMs", 24.0f);
            comp.setParam("releaseMs", 90.0f);
            comp.setParam("makeupDb", 3.5f);
            kept.push_back(std::move(eq));
            kept.push_back(std::move(comp));
        }
        else if (presetName == "Clean Twin Guitar")
        {
            auto amp = DeviceState::makeDefault(DeviceType::FenderAmp);
            amp.setParam("model", 0.0f);
            amp.setParam("gain", 0.28f);
            amp.setParam("springVerb", 0.30f);
            kept.push_back(std::move(amp));
        }
        else if (presetName == "Warm Synth Bus")
        {
            if (t->type == TrackType::Bus)
            {
                t->busMixFx = BusMixFxType::TapeWarmth;
                t->busMixFxDrive = 0.42f;
            }
            auto comp = DeviceState::makeDefault(DeviceType::StudioCompressor);
            comp.setParam("threshold", -16.0f);
            comp.setParam("ratio", 2.5f);
            comp.setParam("makeupDb", 1.5f);
            kept.push_back(std::move(comp));
        }
        else if (presetName == "Lush Plate FX")
        {
            auto verb = DeviceState::makeDefault(DeviceType::StudioVerb);
            verb.setParam("size", 0.84f);
            verb.setParam("damping", 0.32f);
            verb.setParam("mix", 1.0f);
            kept.push_back(std::move(verb));
        }
        else if (presetName == "Reset Channel")
        {
            t->volumeDb = 0.0f;
            t->trimDb = 0.0f;
            t->pan = 0.0f;
            t->phaseInvert = false;
            t->insertsBypassed = false;
        }

        t->devices = std::move(kept);
    }, true);

    notifyStatus("Primijenjen Track Preset: " + presetName);
    notifyProjectChanged();
}

void ConsoleMixerView::toggleSuspendGroups()
{
    audioEngine.mutateMixerFast([](Project& p) {
        p.mixerSettings.groupsSuspended = !p.mixerSettings.groupsSuspended;
    }, false, false);
    const bool susp = audioEngine.getProjectCopy().mixerSettings.groupsSuspended;
    notifyStatus(susp ? "Grupe su privremeno iskljucene (Alt+G)" : "Grupe su ponovo aktivne (Alt+G)");
    notifyProjectChanged();
}

// =============================================================================
// Exact Section 4 Right-Click Channel Context Menu
// =============================================================================
void ConsoleMixerView::showChannelContextMenu(const juce::String& trackId, juce::Point<int> screenPos)
{
    const auto* tr = cachedProject.findTrackById(trackId);
    if (tr == nullptr)
        return;

    const bool canPaste = clipboard.valid;
    const bool canGroup = selectedChannelIds.size() >= 2;
    const bool inGroup = tr->groupId.isNotEmpty();
    const bool hasSelectedNonVca = [&] {
        for (const auto& id : selectedChannelIds)
            if (const auto* t = cachedProject.findTrackById(id))
                if (t->type != TrackType::Vca)
                    return true;
        return false;
    }();

    juce::PopupMenu presetSub;
    presetSub.addItem(101, "Vocal Chain");
    presetSub.addItem(102, "Punchy Drums");
    presetSub.addItem(103, "Clean Twin Guitar");
    presetSub.addItem(104, "Warm Synth Bus");
    presetSub.addItem(105, "Lush Plate FX");
    presetSub.addSeparator();
    presetSub.addItem(106, "Reset Channel");

    juce::PopupMenu dimLevelSub;
    const float curDim = cachedProject.mixerSettings.dimSoloLevelDb;
    dimLevelSub.addItem(201, "-6 dB",  true, std::abs(curDim - (-6.0f))  < 0.5f);
    dimLevelSub.addItem(202, "-12 dB", true, std::abs(curDim - (-12.0f)) < 0.5f);
    dimLevelSub.addItem(203, "-18 dB", true, std::abs(curDim - (-18.0f)) < 0.5f);
    dimLevelSub.addItem(204, "-24 dB", true, std::abs(curDim - (-24.0f)) < 0.5f);

    juce::PopupMenu m;
    m.addItem(1, "Hide");
    m.addSeparator();
    m.addItem(2, "Copy Channel Settings\tCtrl+C");
    m.addItem(3, "Paste Channel Settings\tCtrl+V", canPaste);
    m.addSeparator();
    m.addSubMenu("Apply Track Preset...", presetSub, tr->type != TrackType::Vca);
    m.addSeparator();
    m.addItem(4, "Group Selected Tracks\tCtrl+G", canGroup);
    m.addItem(5, "Dissolve Group\tCtrl+Shift+G", inGroup);
    m.addSeparator();
    m.addItem(6, "Add VCA for Selected Channels", hasSelectedNonVca);
    m.addItem(7, "Add Bus for Selected Channels", hasSelectedNonVca);
    m.addSeparator();
    m.addItem(8, "Add Bus Channel");
    m.addItem(9, "Add FX Channel");
    m.addItem(10, "Add VCA Channel");
    m.addItem(11, "Add Aux Channel");
    m.addSeparator();
    m.addItem(12, "Dim Solo", true, cachedProject.dimSoloEnabled);
    m.addSubMenu("Dim Level", dimLevelSub);
    m.addItem(13, "Solo through Listen Bus", true, cachedProject.listenBus.soloThroughListenBus);
    m.addSeparator();
    m.addItem(14, "Enable Listen Bus", true, cachedProject.listenBus.enabled);
    m.addSeparator();
    m.addItem(15, "Audio I/O Setup");

    m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ screenPos.x, screenPos.y, 1, 1 }),
                    [this, trackId](int choice) {
        switch (choice)
        {
            case 1:
                audioEngine.mutateProject([trackId](Project& p) {
                    if (auto* t = p.findTrackById(trackId))
                        t->hiddenInMixer = true;
                }, true);
                notifyStatus("Kanal sakriven (otvori Popis kanala 'LST' za povratak)");
                notifyProjectChanged();
                break;
            case 2:
                copyChannelSettings(trackId);
                break;
            case 3:
                pasteChannelSettings(selectedChannelIds.empty() ? std::set<juce::String>{ trackId } : selectedChannelIds);
                break;
            case 4:
                groupSelectedTracks();
                break;
            case 5:
                dissolveGroupForChannel(trackId);
                break;
            case 6:
                addVcaForSelectedChannels();
                break;
            case 7:
                addBusForSelectedChannels();
                break;
            case 8:  addChannelOfType(TrackType::Bus); break;
            case 9:  addChannelOfType(TrackType::Fx);  break;
            case 10: addChannelOfType(TrackType::Vca); break;
            case 11: addChannelOfType(TrackType::Aux); break;
            case 12:
                audioEngine.mutateMixerFast([](Project& p) { p.dimSoloEnabled = !p.dimSoloEnabled; }, true, true);
                notifyProjectChanged();
                break;
            case 13:
                audioEngine.mutateMixerFast([](Project& p) {
                    p.listenBus.soloThroughListenBus = !p.listenBus.soloThroughListenBus;
                    if (p.listenBus.soloThroughListenBus)
                        p.listenBus.enabled = true;
                }, true, true);
                notifyProjectChanged();
                break;
            case 14:
                audioEngine.mutateMixerFast([](Project& p) {
                    p.listenBus.enabled = !p.listenBus.enabled;
                    if (!p.listenBus.enabled)
                        p.listenBus.soloThroughListenBus = false;
                }, true, true);
                notifyProjectChanged();
                break;
            case 15:
                if (onAudioIoSetupRequested)
                    onAudioIoSetupRequested();
                break;
            case 101: applyTrackPreset(trackId, "Vocal Chain"); break;
            case 102: applyTrackPreset(trackId, "Punchy Drums"); break;
            case 103: applyTrackPreset(trackId, "Clean Twin Guitar"); break;
            case 104: applyTrackPreset(trackId, "Warm Synth Bus"); break;
            case 105: applyTrackPreset(trackId, "Lush Plate FX"); break;
            case 106: applyTrackPreset(trackId, "Reset Channel"); break;
            case 201:
            case 202:
            case 203:
            case 204:
            {
                static constexpr float kLevels[4] = { -6.0f, -12.0f, -18.0f, -24.0f };
                const float lvl = kLevels[choice - 201];
                audioEngine.mutateMixerFast([lvl](Project& p) { p.mixerSettings.dimSoloLevelDb = lvl; }, true, true);
                notifyStatus("Dim Solo razina postavljena na " + juce::String(static_cast<int>(lvl)) + " dB");
                notifyProjectChanged();
                break;
            }
            default:
                break;
        }
    });
}

// =============================================================================
// Popups: Add Insert, Add Send, Output Routing (with Cycle Guard!), Input, Settings, Filter
// =============================================================================
void ConsoleMixerView::showAddInsertMenu(const juce::String& trackId, bool isMainPre, bool isMainPost, juce::Point<int> screenPos)
{
    juce::PopupMenu m;
    m.addSectionHeader("Ugradjeni Studio Efekti");
    m.addItem(1, "Pro EQ 4-Band");
    m.addItem(2, "Studio Comp VCA");
    m.addItem(3, "Twin & Tweed Amp");
    m.addItem(4, "Studio Verb");
    m.addItem(5, "Sync Stereo Delay");
    m.addItem(6, "PDC Latency Delay (256 smp)");

    const auto vstList = audioEngine.getPluginHost().getAvailablePlugins();
    if (!vstList.empty())
    {
        m.addSeparator();
        m.addSectionHeader("VST3 Pluginovi");
        for (size_t i = 0; i < std::min<size_t>(vstList.size(), 40); ++i)
            m.addItem(100 + static_cast<int>(i), vstList[i].name + " (" + vstList[i].manufacturerName + ")");
    }

    m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ screenPos.x, screenPos.y, 1, 1 }),
                    [this, trackId, isMainPre, isMainPost, vstList](int c) {
        if (c <= 0)
            return;

        DeviceState dev;
        if (c == 1) dev = DeviceState::makeDefault(DeviceType::ParametricEQ);
        else if (c == 2) dev = DeviceState::makeDefault(DeviceType::StudioCompressor);
        else if (c == 3) dev = DeviceState::makeDefault(DeviceType::FenderAmp);
        else if (c == 4) dev = DeviceState::makeDefault(DeviceType::StudioVerb);
        else if (c == 5) dev = DeviceState::makeDefault(DeviceType::StereoDelay);
        else if (c == 6) dev = DeviceState::makeDefault(DeviceType::LatencyDelay);
        else if (c >= 100 && static_cast<size_t>(c - 100) < vstList.size())
        {
            const auto& desc = vstList[static_cast<size_t>(c - 100)];
            dev = DeviceState::makeDefault(DeviceType::Vst3Plugin);
            dev.name = desc.name;
            dev.pluginIdentifier = desc.createIdentifierString();
            audioEngine.getPluginHost().getOrCreateInstance(dev.id, dev.pluginIdentifier, audioEngine.getCurrentSampleRate(), 512);
        }
        else
        {
            return;
        }

        audioEngine.mutateProject([trackId, isMainPre, isMainPost, dev](Project& p) {
            if (isMainPre)
                p.mainChannel.preFaderInserts.push_back(dev);
            else if (isMainPost)
                p.mainChannel.postFaderInserts.push_back(dev);
            else if (auto* t = p.findTrackById(trackId))
                t->devices.push_back(dev);
        }, true);
        notifyProjectChanged();
    });
}

void ConsoleMixerView::showAddSendMenu(const juce::String& trackId, juce::Point<int> screenPos)
{
    juce::PopupMenu m;
    std::vector<juce::String> candidates;
    int itemId = 1;
    for (const auto& t : cachedProject.tracks)
    {
        if (t.id == trackId || t.type == TrackType::Vca)
            continue;
        if (t.type == TrackType::Fx || t.type == TrackType::Bus)
        {
            candidates.push_back(t.id);
            m.addItem(itemId++, juce::String(shortTypeTag(t.type)) + ": " + t.name);
        }
    }
    if (candidates.empty())
        m.addItem(999, "Stvori novi FX kanal i posalji");

    m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ screenPos.x, screenPos.y, 1, 1 }),
                    [this, trackId, candidates](int c) {
        if (c <= 0)
            return;
        if (c == 999)
        {
            const auto fxId = addChannelOfType(TrackType::Fx);
            audioEngine.mutateProject([trackId, fxId](Project& p) {
                if (auto* t = p.findTrackById(trackId))
                {
                    SendSlot s;
                    s.id = makeUniqueId("snd");
                    s.targetChannelId = fxId;
                    s.levelDb = -12.0f;
                    t->sends.push_back(std::move(s));
                }
            }, true);
            notifyProjectChanged();
            return;
        }
        const size_t idx = static_cast<size_t>(c - 1);
        if (idx >= candidates.size())
            return;
        const auto dstId = candidates[idx];

        juce::String reason;
        const auto latest = audioEngine.getProjectCopy();
        if (MixerRoutingGraph::wouldCreateCycle(latest, trackId, dstId, reason))
        {
            showCycleRejectedMessage(reason);
            return;
        }

        audioEngine.mutateProject([trackId, dstId](Project& p) {
            if (auto* t = p.findTrackById(trackId))
            {
                SendSlot s;
                s.id = makeUniqueId("snd");
                s.targetChannelId = dstId;
                s.levelDb = -12.0f;
                s.preFader = false;
                s.bypassed = false;
                t->sends.push_back(std::move(s));
            }
        }, true);
        notifyProjectChanged();
    });
}

void ConsoleMixerView::showOutputRoutingMenu(const juce::String& trackId, juce::Point<int> screenPos)
{
    const auto* tr = cachedProject.findTrackById(trackId);
    if (tr == nullptr || tr->type == TrackType::Vca)
        return;

    juce::PopupMenu m;
    m.addItem(1, "Main Out", true, tr->outputTargetId.isEmpty() || tr->outputTargetId == kMainChannelId);
    m.addSeparator();

    std::vector<juce::String> candidates;
    int itemId = 2;
    for (const auto& t : cachedProject.tracks)
    {
        if (t.id == trackId || t.type == TrackType::Vca)
            continue;
        if (t.type == TrackType::Bus || t.type == TrackType::Fx)
        {
            candidates.push_back(t.id);
            m.addItem(itemId++, juce::String(shortTypeTag(t.type)) + ": " + t.name, true, tr->outputTargetId == t.id);
        }
    }

    m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ screenPos.x, screenPos.y, 1, 1 }),
                    [this, trackId, candidates](int c) {
        if (c <= 0)
            return;
        const juce::String newTarget = (c == 1) ? juce::String(kMainChannelId) : candidates[static_cast<size_t>(c - 2)];
        juce::String reason;
        const auto latest = audioEngine.getProjectCopy();
        if (MixerRoutingGraph::wouldCreateCycle(latest, trackId, newTarget, reason))
        {
            showCycleRejectedMessage(reason);
            return;
        }
        audioEngine.mutateProject([trackId, newTarget](Project& p) {
            if (auto* t = p.findTrackById(trackId))
                t->outputTargetId = newTarget;
        }, true);
        notifyProjectChanged();
    });
}

void ConsoleMixerView::showInputRoutingMenu(const juce::String& trackId, juce::Point<int> screenPos)
{
    const auto* tr = cachedProject.findTrackById(trackId);
    if (tr == nullptr)
        return;

    static const char* kInputs[5] = { "In 1-2", "In 1 (Mono)", "In 2 (Mono)", "All MIDI", "No Input" };
    juce::PopupMenu m;
    for (int i = 0; i < 5; ++i)
        m.addItem(i + 1, kInputs[i], true, tr->inputBus == kInputs[i]);

    m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ screenPos.x, screenPos.y, 1, 1 }),
                    [this, trackId](int c) {
        if (c < 1 || c > 5)
            return;
        const juce::String val(kInputs[c - 1]);
        audioEngine.mutateProject([trackId, val](Project& p) {
            if (auto* t = p.findTrackById(trackId))
                t->inputBus = val;
        }, true);
        notifyProjectChanged();
    });
}

void ConsoleMixerView::showSettingsMenu(juce::Component* target)
{
    const auto& ms = cachedProject.mixerSettings;
    juce::PopupMenu panSub;
    panSub.addItem(11, "0 dB",    true, ms.panLaw == PanLaw::ZeroDb);
    panSub.addItem(12, "-3 dB",   true, ms.panLaw == PanLaw::Minus3Db);
    panSub.addItem(13, "-4.5 dB", true, ms.panLaw == PanLaw::Minus4_5Db);
    panSub.addItem(14, "-6 dB",   true, ms.panLaw == PanLaw::Minus6Db);

    juce::PopupMenu m;
    m.addSubMenu("Pan Law", panSub);
    m.addSeparator();
    m.addItem(21, "Mjerenje: Pre-Fader",  true, ms.meterTapMode == MeterTapMode::PreFader);
    m.addItem(22, "Mjerenje: Post-Fader", true, ms.meterTapMode == MeterTapMode::PostFader);
    m.addItem(23, "Prikazi RMS mjerace",  true, ms.showRmsMeters);
    m.addSeparator();
    m.addItem(31, "Dim Solo", true, cachedProject.dimSoloEnabled);
    m.addItem(32, "Enable Listen Bus", true, cachedProject.listenBus.enabled);
    m.addItem(33, "Solo through Listen Bus", true, cachedProject.listenBus.soloThroughListenBus);
    m.addItem(34, "Privremeno iskljuci grupe (Alt+G)", true, ms.groupsSuspended);
    m.addSeparator();
    m.addItem(41, "Ponisti sve clip indikatore");
    m.addItem(42, "Resetiraj integrirani LUFS");
    m.addItem(43, "Audio I/O Setup...");

    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(target), [this](int c) {
        switch (c)
        {
            case 11: case 12: case 13: case 14:
            {
                const auto law = static_cast<PanLaw>(c - 11);
                audioEngine.mutateMixerFast([law](Project& p) { p.mixerSettings.panLaw = law; }, false, true);
                notifyStatus("Pan Law: " + juce::String(mixer_math::panLawName(law)));
                notifyProjectChanged();
                break;
            }
            case 21:
                audioEngine.mutateMixerFast([](Project& p) { p.mixerSettings.meterTapMode = MeterTapMode::PreFader; }, false, true);
                notifyProjectChanged();
                break;
            case 22:
                audioEngine.mutateMixerFast([](Project& p) { p.mixerSettings.meterTapMode = MeterTapMode::PostFader; }, false, true);
                notifyProjectChanged();
                break;
            case 23:
                audioEngine.mutateMixerFast([](Project& p) { p.mixerSettings.showRmsMeters = !p.mixerSettings.showRmsMeters; }, false, false);
                notifyProjectChanged();
                break;
            case 31:
                audioEngine.mutateMixerFast([](Project& p) { p.dimSoloEnabled = !p.dimSoloEnabled; }, true, true);
                notifyProjectChanged();
                break;
            case 32:
                audioEngine.mutateMixerFast([](Project& p) {
                    p.listenBus.enabled = !p.listenBus.enabled;
                    if (!p.listenBus.enabled) p.listenBus.soloThroughListenBus = false;
                }, true, true);
                notifyProjectChanged();
                break;
            case 33:
                audioEngine.mutateMixerFast([](Project& p) {
                    p.listenBus.soloThroughListenBus = !p.listenBus.soloThroughListenBus;
                    if (p.listenBus.soloThroughListenBus) p.listenBus.enabled = true;
                }, true, true);
                notifyProjectChanged();
                break;
            case 34:
                toggleSuspendGroups();
                break;
            case 41:
                audioEngine.resetAllClips();
                for (auto& mb : channelMeters) mb.resetClipVisual();
                mainMeterBallistics.resetClipVisual();
                listenMeterBallistics.resetClipVisual();
                repaint();
                break;
            case 42:
                audioEngine.resetLufsMeter();
                break;
            case 43:
                if (onAudioIoSetupRequested)
                    onAudioIoSetupRequested();
                break;
            default:
                break;
        }
    });
}

void ConsoleMixerView::showFilterMenu(juce::Component* target)
{
    const uint32_t mask = cachedProject.mixerSettings.channelTypeFilterMask;
    juce::PopupMenu m;
    m.addItem(1, "Audio / Guitar", true, (mask & kFilterAudio) != 0u);
    m.addItem(2, "Instrument / MIDI / Drum", true, (mask & kFilterInstrument) != 0u);
    m.addItem(3, "Bus", true, (mask & kFilterBus) != 0u);
    m.addItem(4, "FX", true, (mask & kFilterFx) != 0u);
    m.addItem(5, "VCA", true, (mask & kFilterVca) != 0u);
    m.addItem(6, "Aux", true, (mask & kFilterAux) != 0u);
    m.addSeparator();
    m.addItem(10, "Prikazi sve vrste");

    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(target), [this](int c) {
        if (c == 10)
        {
            audioEngine.mutateMixerFast([](Project& p) { p.mixerSettings.channelTypeFilterMask = kFilterAll; }, false, false);
            notifyProjectChanged();
            return;
        }
        if (c >= 1 && c <= 6)
        {
            const uint32_t bit = 1u << static_cast<uint32_t>(c - 1);
            audioEngine.mutateMixerFast([bit](Project& p) { p.mixerSettings.channelTypeFilterMask ^= bit; }, false, false);
            notifyProjectChanged();
        }
    });
}

void ConsoleMixerView::showCycleRejectedMessage(const juce::String& reason)
{
    notifyStatus(reason);
    juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
                                           "Usmjeravanje odbijeno (povratna petlja)",
                                           reason,
                                           "U redu");
}

void ConsoleMixerView::notifyStatus(const juce::String& msg)
{
    if (onInfoStatus)
        onInfoStatus(msg);
}

void ConsoleMixerView::notifyProjectChanged()
{
    cachedProject = audioEngine.getProjectCopy();
    cachedPlan = audioEngine.getMixerPlanCopy();
    lastSyncedRevision = audioEngine.getProjectRevision();
    rebuildVisibleIndices();
    ensureValidSelection();
    if (toolColumn)
        toolColumn->syncButtons(cachedProject.mixerSettings, detachedState, showChannelListDrawer);
    resized();
    if (stripsCanvas) stripsCanvas->repaint();
    if (mainAndListenPanel) mainAndListenPanel->repaint();
    if (channelListDrawer) channelListDrawer->repaint();
    if (onProjectChanged)
        onProjectChanged();
}

// =============================================================================
// Keyboard Shortcuts (Ctrl+C, Ctrl+V, Ctrl+G, Ctrl+Shift+G, Alt+G)
// =============================================================================
bool ConsoleMixerView::handleKeyPress(const juce::KeyPress& key)
{
    const auto lower = juce::CharacterFunctions::toLowerCase(key.getTextCharacter());
    const auto mods = key.getModifiers();

    if (mods.isCommandDown() && !mods.isAltDown())
    {
        if (lower == 'c' && !mods.isShiftDown())
        {
            if (selectedTrackIndex >= 0 && selectedTrackIndex < static_cast<int>(cachedProject.tracks.size()))
                return copyChannelSettings(cachedProject.tracks[static_cast<size_t>(selectedTrackIndex)].id);
            return false;
        }
        if (lower == 'v' && !mods.isShiftDown())
        {
            return pasteChannelSettings(selectedChannelIds);
        }
        if (lower == 'g')
        {
            if (mods.isShiftDown())
            {
                if (selectedTrackIndex >= 0 && selectedTrackIndex < static_cast<int>(cachedProject.tracks.size()))
                    return dissolveGroupForChannel(cachedProject.tracks[static_cast<size_t>(selectedTrackIndex)].id);
                return false;
            }
            return groupSelectedTracks();
        }
    }

    if (mods.isAltDown() && !mods.isCommandDown() && lower == 'g')
    {
        toggleSuspendGroups();
        return true;
    }

    return false;
}

// =============================================================================
// Layout & Paint
// =============================================================================
void ConsoleMixerView::paint(juce::Graphics& g)
{
    g.fillAll(theme::bgDarkest);
}

void ConsoleMixerView::resized()
{
    auto area = getLocalBounds();
    toolColumn->setBounds(area.removeFromLeft(kToolColWidth));

    channelListDrawer->setVisible(showChannelListDrawer);
    if (showChannelListDrawer)
        channelListDrawer->setBounds(area.removeFromLeft(kChannelListWidth));

    const int rightPanelW = kMainStripWidth + (cachedProject.listenBus.enabled ? kListenStripWidth : 0);
    mainAndListenPanel->setBounds(area.removeFromRight(std::min(rightPanelW, std::max(120, area.getWidth() / 2))));

    viewport.setBounds(area);

    const int stripW = getStripWidth();
    const int contentW = std::max(area.getWidth(), static_cast<int>(visibleTrackIndices.size()) * stripW);
    const int contentH = std::max(80, area.getHeight() - (contentW > area.getWidth() ? 10 : 0));
    stripsCanvas->setSize(contentW, contentH);
}

} // namespace sluga
