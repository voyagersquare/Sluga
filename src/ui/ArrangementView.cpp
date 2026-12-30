#include "ui/ArrangementView.h"
#include "ui/SlugaLookAndFeel.h"

#include <algorithm>
#include <cmath>

namespace sluga
{

ArrangementView::ArrangementView(AudioEngine& engine) : audioEngine(engine)
{
    addTrackBtn.setColour(juce::TextButton::buttonColourId, theme::accentAmber.withAlpha(0.24f));
    addTrackBtn.onClick = [this] { showAddTrackMenu(addTrackBtn.getScreenPosition()); };
    addAndMakeVisible(addTrackBtn);

    snapBox.addItem("Snap 1 Bar", 1);
    snapBox.addItem("Snap 1/4", 2);
    snapBox.addItem("Snap 1/8", 3);
    snapBox.addItem("Snap 1/16", 4);
    snapBox.addItem("Snap Off", 5);
    snapBox.setSelectedId(3, juce::dontSendNotification);
    snapBox.onChange = [this] {
        switch (snapBox.getSelectedId())
        {
            case 1: gridSnapBeats = 4.0; break;
            case 2: gridSnapBeats = 1.0; break;
            case 3: gridSnapBeats = 0.5; break;
            case 4: gridSnapBeats = 0.25; break;
            case 5: gridSnapBeats = 0.0; break;
            default: gridSnapBeats = 0.5; break;
        }
    };
    addAndMakeVisible(snapBox);
}

void ArrangementView::syncFromEngine(const Project& project, const EngineTelemetry& tel, int selectedTrackIdx)
{
    cachedProject = project;
    lastTelemetry = tel;
    selectedTrack = std::clamp(selectedTrackIdx, 0, std::max(0, static_cast<int>(project.tracks.size()) - 1));
    repaint();
}

double ArrangementView::xToBeat(int x) const
{
    return std::max(0.0, scrollBeats + static_cast<double>(x - kHeaderWidth) / pixelsPerBeat);
}

int ArrangementView::beatToX(double beat) const
{
    return kHeaderWidth + static_cast<int>(std::round((beat - scrollBeats) * pixelsPerBeat));
}

double ArrangementView::snapBeat(double beat) const
{
    if (gridSnapBeats <= 0.0)
        return std::max(0.0, beat);
    return std::max(0.0, std::round(beat / gridSnapBeats) * gridSnapBeats);
}

int ArrangementView::getTrackTotalHeight(int trackIndex) const
{
    if (trackIndex < 0 || trackIndex >= static_cast<int>(cachedProject.tracks.size()))
        return kTrackHeight;
    return cachedProject.tracks[static_cast<size_t>(trackIndex)].showAutomation
        ? (kTrackHeight + kAutoLaneHeight)
        : kTrackHeight;
}

int ArrangementView::getTrackRowTop(int trackIndex) const
{
    int y = kTopFixedHeight - scrollY;
    for (int i = 0; i < trackIndex && i < static_cast<int>(cachedProject.tracks.size()); ++i)
        y += getTrackTotalHeight(i);
    return y;
}

int ArrangementView::hitTestTrack(int y, bool* outInAutoLane) const
{
    if (y < kTopFixedHeight)
        return -1;
    int curY = kTopFixedHeight - scrollY;
    for (int i = 0; i < static_cast<int>(cachedProject.tracks.size()); ++i)
    {
        const int h = getTrackTotalHeight(i);
        if (y >= curY && y < curY + h)
        {
            if (outInAutoLane)
                *outInAutoLane = (y >= curY + kTrackHeight);
            return i;
        }
        curY += h;
    }
    return -1;
}

int ArrangementView::hitTestClip(int trackIndex, int x) const
{
    if (trackIndex < 0 || trackIndex >= static_cast<int>(cachedProject.tracks.size()) || x < kHeaderWidth)
        return -1;
    const auto& clips = cachedProject.tracks[static_cast<size_t>(trackIndex)].arrangementClips;
    for (int i = static_cast<int>(clips.size()) - 1; i >= 0; --i)
    {
        const int x0 = beatToX(clips[static_cast<size_t>(i)].startBeat);
        const int x1 = beatToX(clips[static_cast<size_t>(i)].startBeat + clips[static_cast<size_t>(i)].lengthBeats);
        if (x >= x0 && x <= x1)
            return i;
    }
    return -1;
}

void ArrangementView::resized()
{
    addTrackBtn.setBounds(6, kTopFixedHeight - 24, 82, 20);
    snapBox.setBounds(92, kTopFixedHeight - 24, kHeaderWidth - 98, 20);
}

double ArrangementView::getOverviewTotalBeats() const
{
    const int timelineW = std::max(1, getWidth() - kHeaderWidth);
    const double visBeats = static_cast<double>(timelineW) / pixelsPerBeat;
    double maxClipEnd = std::max(32.0, cachedProject.loopEndBeat + 8.0);
    for (const auto& tr : cachedProject.tracks)
        for (const auto& c : tr.arrangementClips)
            maxClipEnd = std::max(maxClipEnd, c.startBeat + c.lengthBeats + 8.0);
    return std::max({ 64.0, maxClipEnd, scrollBeats + visBeats + 4.0 });
}

void ArrangementView::paint(juce::Graphics& g)
{
    g.fillAll(theme::bgDarkest);

    const int w = getWidth();
    const int h = getHeight();
    const int timelineW = std::max(1, w - kHeaderWidth);
    const double totalSongBeats = getOverviewTotalBeats();

    // -------------------------------------------------------------------------
    // Top-Left Corner Header Panel
    // -------------------------------------------------------------------------
    g.setColour(theme::bgPanel);
    g.fillRect(0, 0, kHeaderWidth, kTopFixedHeight);
    g.setColour(theme::textMuted);
    g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
    g.drawText("OVERVIEW", 8, 2, kHeaderWidth - 16, kOverviewHeight - 2, juce::Justification::centredLeft, false);
    g.drawText("MARKERS", 8, kOverviewHeight + 1, kHeaderWidth - 16, kMarkerHeight - 2, juce::Justification::centredLeft, false);
    g.drawText("CHORD TRACK", 8, kOverviewHeight + kMarkerHeight + 1, kHeaderWidth - 16, kChordHeight - 2, juce::Justification::centredLeft, false);

    // -------------------------------------------------------------------------
    // 1. Fender Studio Pro 8 Arrangement Overview Minimap
    // -------------------------------------------------------------------------
    {
        auto ov = juce::Rectangle<int>(kHeaderWidth, 0, timelineW, kOverviewHeight);
        g.setColour(theme::bgPanel.darker(0.25f));
        g.fillRect(ov);
        g.saveState();
        g.reduceClipRegion(ov);

        const int numT = std::max(1, static_cast<int>(cachedProject.tracks.size()));
        const float laneH = static_cast<float>(ov.getHeight() - 4) / static_cast<float>(numT);
        for (size_t ti = 0; ti < cachedProject.tracks.size(); ++ti)
        {
            const auto& tr = cachedProject.tracks[ti];
            for (const auto& c : tr.arrangementClips)
            {
                const float cx0 = static_cast<float>(ov.getX()) + static_cast<float>(c.startBeat / totalSongBeats) * timelineW;
                const float cw = std::max(2.0f, static_cast<float>(c.lengthBeats / totalSongBeats) * timelineW);
                g.setColour(c.colour.withAlpha(0.75f));
                g.fillRect(cx0, 2.0f + ti * laneH, cw, std::max(1.5f, laneH - 1.0f));
            }
        }

        // Visible viewport box
        const double visBeats = static_cast<double>(timelineW) / pixelsPerBeat;
        const float vx0 = static_cast<float>(ov.getX()) + static_cast<float>(scrollBeats / totalSongBeats) * timelineW;
        const float maxW = std::max(8.0f, static_cast<float>(ov.getRight()) - vx0);
        const float vw = std::clamp(static_cast<float>(visBeats / totalSongBeats) * timelineW, 12.0f, maxW);
        g.setColour(theme::accentCyan.withAlpha(0.18f));
        g.fillRect(vx0, 1.0f, vw, static_cast<float>(kOverviewHeight - 2));
        g.setColour(theme::accentCyan.withAlpha(0.75f));
        g.drawRect(vx0, 1.0f, vw, static_cast<float>(kOverviewHeight - 2), 1.0f);
        g.restoreState();
    }

    // -------------------------------------------------------------------------
    // 2. Markers Track
    // -------------------------------------------------------------------------
    {
        auto mr = juce::Rectangle<int>(kHeaderWidth, kOverviewHeight, timelineW, kMarkerHeight);
        g.setColour(theme::bgSurface.darker(0.15f));
        g.fillRect(mr);
        g.saveState();
        g.reduceClipRegion(mr);
        for (const auto& m : cachedProject.markers)
        {
            const int mx = beatToX(m.beat);
            juce::Path flag;
            flag.startNewSubPath(static_cast<float>(mx), static_cast<float>(mr.getY() + 2));
            flag.lineTo(static_cast<float>(mx + 64), static_cast<float>(mr.getY() + 2));
            flag.lineTo(static_cast<float>(mx + 58), static_cast<float>(mr.getBottom() - 2));
            flag.lineTo(static_cast<float>(mx), static_cast<float>(mr.getBottom() - 2));
            flag.closeSubPath();
            g.setColour(m.colour.withAlpha(0.28f));
            g.fillPath(flag);
            g.setColour(m.colour);
            g.fillRect(mx, mr.getY() + 2, 2, mr.getHeight() - 4);
            g.setColour(theme::textPrimary);
            g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
            g.drawText(m.name, mx + 5, mr.getY(), 56, mr.getHeight(), juce::Justification::centredLeft, true);
        }
        g.restoreState();
    }

    // -------------------------------------------------------------------------
    // 3. Chord Track (Fender Studio Pro 8 Signature!)
    // -------------------------------------------------------------------------
    {
        auto cr = juce::Rectangle<int>(kHeaderWidth, kOverviewHeight + kMarkerHeight, timelineW, kChordHeight);
        g.setColour(theme::bgPanel);
        g.fillRect(cr);
        g.saveState();
        g.reduceClipRegion(cr);
        for (const auto& ch : cachedProject.chordTrack)
        {
            const int x0 = beatToX(ch.startBeat);
            const int x1 = beatToX(ch.startBeat + ch.lengthBeats);
            auto box = juce::Rectangle<int>(x0 + 1, cr.getY() + 2, std::max(18, x1 - x0 - 2), cr.getHeight() - 4);
            g.setColour(theme::accentViolet.withAlpha(0.22f));
            g.fillRoundedRectangle(box.toFloat(), 3.0f);
            g.setColour(theme::accentViolet.withAlpha(0.65f));
            g.drawRoundedRectangle(box.toFloat(), 3.0f, 1.0f);
            g.setColour(theme::textPrimary);
            g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
            g.drawText(ch.symbol, box.reduced(6, 0), juce::Justification::centredLeft, true);
        }
        g.restoreState();
    }

    // -------------------------------------------------------------------------
    // 4. Beat Ruler + Loop Cycle Bracket
    // -------------------------------------------------------------------------
    {
        auto rr = juce::Rectangle<int>(kHeaderWidth, kTopFixedHeight - kRulerHeight, timelineW, kRulerHeight);
        g.setColour(theme::bgSurface);
        g.fillRect(rr);
        g.saveState();
        g.reduceClipRegion(rr);

        const int beatsPerBar = std::max(1, cachedProject.timeSigNumerator);
        const int firstBeat = std::max(0, static_cast<int>(std::floor(scrollBeats)));
        const int lastBeat = static_cast<int>(std::ceil(xToBeat(w))) + 1;

        for (int b = firstBeat; b <= lastBeat; ++b)
        {
            const int x = beatToX(b);
            const bool isBar = (b % beatsPerBar) == 0;
            g.setColour(isBar ? theme::borderStrong : theme::borderSubtle);
            g.drawVerticalLine(x, static_cast<float>(isBar ? rr.getY() + 4 : rr.getY() + 14), static_cast<float>(rr.getBottom()));
            if (isBar)
            {
                g.setColour(theme::textSecondary);
                g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
                g.drawText(juce::String(b / beatsPerBar + 1), x + 4, rr.getY() + 2, 36, 14, juce::Justification::centredLeft, false);
            }
        }

        // Loop Brace
        const int lx0 = beatToX(cachedProject.loopStartBeat);
        const int lx1 = beatToX(cachedProject.loopEndBeat);
        auto loopRect = juce::Rectangle<int>(lx0, rr.getBottom() - 8, std::max(8, lx1 - lx0), 7);
        g.setColour(cachedProject.loopEnabled ? theme::accentAmber : theme::textMuted.withAlpha(0.45f));
        g.fillRoundedRectangle(loopRect.toFloat(), 2.0f);
        g.restoreState();
    }

    // Horizontal top divider lines
    g.setColour(theme::borderSubtle);
    g.fillRect(0, kOverviewHeight - 1, w, 1);
    g.fillRect(0, kOverviewHeight + kMarkerHeight - 1, w, 1);
    g.fillRect(0, kTopFixedHeight - kRulerHeight - 1, w, 1);
    g.fillRect(0, kTopFixedHeight - 1, w, 1);

    // -------------------------------------------------------------------------
    // 5. Tracks & Clips Canvas
    // -------------------------------------------------------------------------
    g.saveState();
    g.reduceClipRegion(0, kTopFixedHeight, w, std::max(1, h - kTopFixedHeight));

    const int beatsPerBar = std::max(1, cachedProject.timeSigNumerator);
    const int firstBeat = std::max(0, static_cast<int>(std::floor(scrollBeats)));
    const int lastBeat = static_cast<int>(std::ceil(xToBeat(w))) + 1;

    for (int ti = 0; ti < static_cast<int>(cachedProject.tracks.size()); ++ti)
    {
        const auto& track = cachedProject.tracks[static_cast<size_t>(ti)];
        const int rowY = getTrackRowTop(ti);
        const int totalH = getTrackTotalHeight(ti);
        const bool isSelected = (ti == selectedTrack);

        // --- Track Header (Left) ---
        auto hdr = juce::Rectangle<int>(0, rowY, kHeaderWidth, totalH);
        g.setColour(isSelected ? theme::bgElevated : theme::bgPanel);
        g.fillRect(hdr);

        // Color strip
        g.setColour(track.colour);
        g.fillRect(0, rowY + 1, 5, totalH - 2);

        // Track name & index
        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(12.5f, juce::Font::bold)));
        g.drawText(juce::String(ti + 1) + "  " + track.name, 12, rowY + 6, kHeaderWidth - 36, 18, juce::Justification::centredLeft, true);

        // M / S / R / A indicator pills inside track header
        auto drawBadge = [&](int x, int y, const juce::String& txt, bool on, const juce::Colour& onCol) {
            auto r = juce::Rectangle<float>(static_cast<float>(x), static_cast<float>(y), 22.0f, 18.0f);
            g.setColour(on ? onCol : theme::bgDarkest);
            g.fillRoundedRectangle(r, 3.0f);
            g.setColour(on ? theme::bgDarkest : theme::textSecondary);
            g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
            g.drawText(txt, r, juce::Justification::centred, false);
        };
        drawBadge(12, rowY + 30, "M", track.muted, theme::accentRed);
        drawBadge(38, rowY + 30, "S", track.soloed, theme::accentSolo);
        drawBadge(64, rowY + 30, "R", track.armed, theme::accentRed);
        drawBadge(90, rowY + 30, "A", track.showAutomation, theme::accentAmber);

        // Volume dB text
        g.setColour(theme::textMuted);
        g.setFont(juce::Font(juce::FontOptions(10.0f)));
        g.drawText(mixer_math::formatDbReadout(track.volumeDb) + " dB", 118, rowY + 30, 52, 18, juce::Justification::centredLeft, false);

        // Vertical Mini Peak Meter on right edge of track header
        MeterSnapshot ms;
        if (ti < static_cast<int>(lastTelemetry.trackMeters.size()))
            ms = lastTelemetry.trackMeters[static_cast<size_t>(ti)];
        SlugaLookAndFeel::drawStereoMeter(g, juce::Rectangle<float>(static_cast<float>(kHeaderWidth - 16), static_cast<float>(rowY + 6), 10.0f, static_cast<float>(kTrackHeight - 12)),
                                          ms.peakL, ms.peakR, ms.rmsL, ms.rmsR, true);

        // --- Timeline Grid Row & Clips (STRICTLY clipped right of Track Header!) ---
        g.saveState();
        g.reduceClipRegion(kHeaderWidth, rowY, timelineW, totalH);

        auto lane = juce::Rectangle<int>(kHeaderWidth, rowY, timelineW, kTrackHeight);
        g.setColour((ti % 2 == 0) ? theme::bgDarkest : theme::bgDarkest.brighter(0.03f));
        g.fillRect(lane);

        if (cachedProject.loopEnabled)
        {
            const int lx0 = std::max(kHeaderWidth, beatToX(cachedProject.loopStartBeat));
            const int lx1 = std::min(w, beatToX(cachedProject.loopEndBeat));
            if (lx1 > lx0)
            {
                g.setColour(theme::accentAmber.withAlpha(0.035f));
                g.fillRect(lx0, rowY, lx1 - lx0, kTrackHeight);
            }
        }

        for (int b = firstBeat; b <= lastBeat; ++b)
        {
            const int gx = beatToX(b);
            if (gx < kHeaderWidth) continue;
            const bool isBar = (b % beatsPerBar) == 0;
            g.setColour(isBar ? theme::borderSubtle.withAlpha(0.85f) : theme::borderSubtle.withAlpha(0.32f));
            g.drawVerticalLine(gx, static_cast<float>(rowY), static_cast<float>(rowY + totalH));
        }

        // --- Draw Clips ---
        for (const auto& clip : track.arrangementClips)
        {
            const int x0 = beatToX(clip.startBeat);
            const int x1 = beatToX(clip.startBeat + clip.lengthBeats);
            if (x1 <= kHeaderWidth || x0 >= w)
                continue;

            const int visX0 = std::max(kHeaderWidth, x0);
            const int visX1 = std::min(w, x1);
            auto cr = juce::Rectangle<int>(visX0, rowY + 4, std::max(4, visX1 - visX0), kTrackHeight - 8);
            const auto col = clip.muted ? theme::textMuted : clip.colour;

            // Clip body
            g.setColour(col.withAlpha(0.24f));
            g.fillRoundedRectangle(cr.toFloat(), 4.0f);

            // Clip title header strip (sticky inside visible portion of clip)
            auto chdr = cr.withHeight(17);
            g.setColour(col.withAlpha(0.85f));
            g.fillRoundedRectangle(chdr.toFloat(), 3.0f);
            g.setColour(theme::bgDarkest);
            g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
            g.drawText(clip.name, chdr.reduced(5, 0), juce::Justification::centredLeft, true);

            // Content preview strictly clipped inside visible clip body!
            auto body = cr.withTrimmedTop(18).reduced(2, 2);
            if (body.getWidth() > 2 && body.getHeight() > 2)
            {
                g.saveState();
                g.reduceClipRegion(body);

                if (clip.type == ClipType::Audio && !clip.audio.waveformPeaks.empty())
                {
                    g.setColour(col.brighter(0.35f));
                    const auto& peaks = clip.audio.waveformPeaks;
                    const float cy = static_cast<float>(body.getCentreY());
                    const float halfH = static_cast<float>(body.getHeight()) * 0.48f;
                    const int fullW = std::max(1, x1 - x0);
                    for (int px = body.getX(); px < body.getRight(); ++px)
                    {
                        const float norm = static_cast<float>(px - x0) / static_cast<float>(fullW);
                        if (norm < 0.0f || norm > 1.0f) continue;
                        const size_t idx = static_cast<size_t>(norm * static_cast<float>(peaks.size()));
                        const float p = peaks[std::min(idx, peaks.size() - 1)];
                        const float barH = std::max(1.0f, p * halfH);
                        g.drawVerticalLine(px, cy - barH, cy + barH);
                    }
                }
                else if (clip.type == ClipType::Midi && !clip.notes.empty())
                {
                    int minP = 127, maxP = 0;
                    for (const auto& n : clip.notes)
                    {
                        minP = std::min(minP, n.pitch);
                        maxP = std::max(maxP, n.pitch);
                    }
                    const int spanP = std::max(12, maxP - minP + 2);
                    const double loopL = clip.looping ? std::max(0.5, clip.loopLengthBeats) : std::max(0.5, clip.lengthBeats);
                    const int reps = clip.looping ? static_cast<int>(std::ceil(clip.lengthBeats / loopL)) : 1;

                    g.setColour(col.brighter(0.45f));
                    for (int rep = 0; rep < reps; ++rep)
                    {
                        for (const auto& n : clip.notes)
                        {
                            const double ns = clip.startBeat + rep * loopL + n.startBeat;
                            const double ne = std::min(clip.startBeat + clip.lengthBeats, ns + n.lengthBeats);
                            if (ns >= clip.startBeat + clip.lengthBeats) continue;
                            const int nx0 = beatToX(ns);
                            const int nx1 = std::max(nx0 + 2, beatToX(ne));
                            if (nx1 < body.getX() || nx0 > body.getRight()) continue;
                            const float normY = 1.0f - static_cast<float>(n.pitch - minP) / static_cast<float>(spanP);
                            const float ny = static_cast<float>(body.getY()) + normY * static_cast<float>(body.getHeight() - 4);
                            g.fillRect(static_cast<float>(nx0), ny, static_cast<float>(nx1 - nx0), 3.0f);
                        }
                    }
                }

                g.restoreState();
            }

            // Border
            g.setColour(col.brighter(0.15f));
            g.drawRoundedRectangle(cr.toFloat(), 4.0f, 1.1f);
        }

        // --- Automation Lane (when toggled on via 'A') ---
        if (track.showAutomation)
        {
            auto autoRect = juce::Rectangle<int>(kHeaderWidth, rowY + kTrackHeight, timelineW, kAutoLaneHeight);
            g.setColour(theme::bgPanel.darker(0.32f));
            g.fillRect(autoRect);

            const auto& pts = track.volumeAutomation.points;
            if (!pts.empty())
            {
                juce::Path curve;
                for (size_t i = 0; i < pts.size(); ++i)
                {
                    const float px = static_cast<float>(beatToX(pts[i].beat));
                    const float py = static_cast<float>(autoRect.getBottom() - 4) - pts[i].value * static_cast<float>(autoRect.getHeight() - 8);
                    if (i == 0) curve.startNewSubPath(px, py);
                    else curve.lineTo(px, py);
                }
                g.setColour(theme::accentAmber);
                g.strokePath(curve, juce::PathStrokeType(1.8f));

                for (const auto& pt : pts)
                {
                    const float px = static_cast<float>(beatToX(pt.beat));
                    const float py = static_cast<float>(autoRect.getBottom() - 4) - pt.value * static_cast<float>(autoRect.getHeight() - 8);
                    g.setColour(theme::textPrimary);
                    g.fillEllipse(px - 3.5f, py - 3.5f, 7.0f, 7.0f);
                }
            }
        }

        g.restoreState();

        if (track.showAutomation)
        {
            g.setColour(theme::accentAmber.withAlpha(0.75f));
            g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
            g.drawText("VOL AUTO", 12, rowY + kTrackHeight + 4, kHeaderWidth - 24, 14, juce::Justification::centredLeft, false);
        }

        // Track bottom border
        g.setColour(theme::borderSubtle);
        g.fillRect(0, rowY + totalH - 1, w, 1);
    }

    g.restoreState();

    // Header/Timeline vertical divider
    g.setColour(theme::borderStrong);
    g.fillRect(kHeaderWidth - 1, 0, 1, h);

    // -------------------------------------------------------------------------
    // 6. Live Playhead Needle
    // -------------------------------------------------------------------------
    const int phX = beatToX(lastTelemetry.playheadBeat);
    if (phX >= kHeaderWidth && phX <= w)
    {
        g.setColour(theme::accentAmber);
        g.fillRect(phX, kTopFixedHeight - kRulerHeight, 2, h - (kTopFixedHeight - kRulerHeight));
        juce::Path cap;
        cap.addTriangle(static_cast<float>(phX - 5), static_cast<float>(kTopFixedHeight - kRulerHeight),
                        static_cast<float>(phX + 7), static_cast<float>(kTopFixedHeight - kRulerHeight),
                        static_cast<float>(phX + 1), static_cast<float>(kTopFixedHeight - kRulerHeight + 8));
        g.fillPath(cap);
    }
}

void ArrangementView::mouseDown(const juce::MouseEvent& e)
{
    dragMode = DragMode::None;

    // 1. Overview bar -> horizontal scroll scrub; Ruler/Markers/Chords -> seek playhead or drag loop locators
    if (e.x >= kHeaderWidth && e.y < kTopFixedHeight)
    {
        if (e.y < kOverviewHeight)
        {
            dragMode = DragMode::ScrubOverview;
            const int timelineW = std::max(1, getWidth() - kHeaderWidth);
            const double norm = std::clamp(static_cast<double>(e.x - kHeaderWidth) / static_cast<double>(timelineW), 0.0, 1.0);
            const double visBeats = static_cast<double>(timelineW) / pixelsPerBeat;
            scrollBeats = std::max(0.0, norm * getOverviewTotalBeats() - visBeats * 0.25);
            repaint();
            return;
        }
        if (e.y >= kTopFixedHeight - kRulerHeight)
        {
            const int lx0 = beatToX(cachedProject.loopStartBeat);
            const int lx1 = beatToX(cachedProject.loopEndBeat);
            if (e.y >= kTopFixedHeight - 10 && std::abs(e.x - lx0) < 8)
            {
                dragMode = DragMode::LoopStart;
                return;
            }
            if (e.y >= kTopFixedHeight - 10 && std::abs(e.x - lx1) < 8)
            {
                dragMode = DragMode::LoopEnd;
                return;
            }
        }
        dragMode = DragMode::SeekPlayhead;
        audioEngine.setPlayheadBeat(snapBeat(xToBeat(e.x)));
        repaint();
        return;
    }

    bool inAutoLane = false;
    const int ti = hitTestTrack(e.y, &inAutoLane);
    if (ti < 0)
        return;

    selectedTrack = ti;
    audioEngine.setSelectedTrackIndex(ti);
    if (onTrackSelected) onTrackSelected(ti);

    // 2. Click inside Track Header (M / S / R / A buttons)
    if (e.x < kHeaderWidth)
    {
        const int rowY = getTrackRowTop(ti);
        const int relY = e.y - rowY;
        if (relY >= 28 && relY <= 50)
        {
            if (e.x >= 12 && e.x <= 34)
                audioEngine.mutateProject([ti](Project& p) { p.tracks[static_cast<size_t>(ti)].muted = !p.tracks[static_cast<size_t>(ti)].muted; }, false);
            else if (e.x >= 38 && e.x <= 60)
                audioEngine.mutateProject([ti](Project& p) { p.tracks[static_cast<size_t>(ti)].soloed = !p.tracks[static_cast<size_t>(ti)].soloed; }, false);
            else if (e.x >= 64 && e.x <= 86)
                audioEngine.mutateProject([ti](Project& p) { p.tracks[static_cast<size_t>(ti)].armed = !p.tracks[static_cast<size_t>(ti)].armed; }, false);
            else if (e.x >= 90 && e.x <= 112)
                audioEngine.mutateProject([ti](Project& p) {
                    auto& t = p.tracks[static_cast<size_t>(ti)];
                    t.showAutomation = !t.showAutomation;
                    if (t.showAutomation) t.volumeAutomation.enabled = true;
                }, false);
            if (onProjectChanged) onProjectChanged();
        }
        repaint();
        return;
    }

    // 3. Automation Lane point drawing
    if (inAutoLane)
    {
        dragMode = DragMode::DrawAutomation;
        dragTrackIdx = ti;
        const int laneTop = getTrackRowTop(ti) + kTrackHeight;
        const float norm = std::clamp(1.0f - static_cast<float>(e.y - laneTop - 4) / static_cast<float>(kAutoLaneHeight - 8), 0.0f, 1.0f);
        const double beat = snapBeat(xToBeat(e.x));
        audioEngine.mutateProject([ti, beat, norm](Project& p) {
            auto& lane = p.tracks[static_cast<size_t>(ti)].volumeAutomation;
            lane.enabled = true;
            lane.setPoint(beat, norm);
        }, false);
        if (onProjectChanged) onProjectChanged();
        return;
    }

    // 4. Clip interaction
    const int ci = hitTestClip(ti, e.x);
    if (ci >= 0)
    {
        if (e.mods.isPopupMenu())
        {
            showClipContextMenu(ti, ci, e.getScreenPosition());
            return;
        }
        const auto& clip = cachedProject.tracks[static_cast<size_t>(ti)].arrangementClips[static_cast<size_t>(ci)];
        const int clipRightX = beatToX(clip.startBeat + clip.lengthBeats);
        dragTrackIdx = ti;
        dragClipIdx = ci;
        if (std::abs(e.x - clipRightX) <= 8)
        {
            dragMode = DragMode::ResizeClip;
        }
        else
        {
            dragMode = DragMode::MoveClip;
            dragStartBeatOffset = xToBeat(e.x) - clip.startBeat;
        }
    }
}

void ArrangementView::mouseDrag(const juce::MouseEvent& e)
{
    if (dragMode == DragMode::ScrubOverview)
    {
        const int timelineW = std::max(1, getWidth() - kHeaderWidth);
        const double norm = std::clamp(static_cast<double>(e.x - kHeaderWidth) / static_cast<double>(timelineW), 0.0, 1.0);
        const double visBeats = static_cast<double>(timelineW) / pixelsPerBeat;
        scrollBeats = std::max(0.0, norm * getOverviewTotalBeats() - visBeats * 0.25);
        repaint();
    }
    else if (dragMode == DragMode::SeekPlayhead)
    {
        audioEngine.setPlayheadBeat(snapBeat(xToBeat(e.x)));
        repaint();
    }
    else if (dragMode == DragMode::LoopStart)
    {
        const double b = snapBeat(xToBeat(e.x));
        audioEngine.mutateProject([b](Project& p) {
            p.loopStartBeat = std::clamp(b, 0.0, std::max(0.0, p.loopEndBeat - 1.0));
        }, false);
        if (onProjectChanged) onProjectChanged();
    }
    else if (dragMode == DragMode::LoopEnd)
    {
        const double b = snapBeat(xToBeat(e.x));
        audioEngine.mutateProject([b](Project& p) {
            p.loopEndBeat = std::max(p.loopStartBeat + 1.0, b);
        }, false);
        if (onProjectChanged) onProjectChanged();
    }
    else if (dragMode == DragMode::MoveClip && dragTrackIdx >= 0 && dragClipIdx >= 0)
    {
        const double newStart = snapBeat(std::max(0.0, xToBeat(e.x) - dragStartBeatOffset));
        audioEngine.mutateProject([this, newStart](Project& p) {
            if (dragTrackIdx < static_cast<int>(p.tracks.size()))
            {
                auto& clips = p.tracks[static_cast<size_t>(dragTrackIdx)].arrangementClips;
                if (dragClipIdx < static_cast<int>(clips.size()))
                    clips[static_cast<size_t>(dragClipIdx)].startBeat = newStart;
            }
        }, false);
        if (onProjectChanged) onProjectChanged();
    }
    else if (dragMode == DragMode::ResizeClip && dragTrackIdx >= 0 && dragClipIdx >= 0)
    {
        const double endBeat = snapBeat(xToBeat(e.x));
        audioEngine.mutateProject([this, endBeat](Project& p) {
            if (dragTrackIdx < static_cast<int>(p.tracks.size()))
            {
                auto& clips = p.tracks[static_cast<size_t>(dragTrackIdx)].arrangementClips;
                if (dragClipIdx < static_cast<int>(clips.size()))
                {
                    auto& c = clips[static_cast<size_t>(dragClipIdx)];
                    c.lengthBeats = std::max(0.5, endBeat - c.startBeat);
                }
            }
        }, false);
        if (onProjectChanged) onProjectChanged();
    }
    else if (dragMode == DragMode::DrawAutomation && dragTrackIdx >= 0)
    {
        const int laneTop = getTrackRowTop(dragTrackIdx) + kTrackHeight;
        const float norm = std::clamp(1.0f - static_cast<float>(e.y - laneTop - 4) / static_cast<float>(kAutoLaneHeight - 8), 0.0f, 1.0f);
        const double beat = snapBeat(xToBeat(e.x));
        audioEngine.mutateProject([this, beat, norm](Project& p) {
            if (dragTrackIdx < static_cast<int>(p.tracks.size()))
                p.tracks[static_cast<size_t>(dragTrackIdx)].volumeAutomation.setPoint(beat, norm);
        }, false);
        if (onProjectChanged) onProjectChanged();
    }
}

void ArrangementView::mouseUp(const juce::MouseEvent&)
{
    dragMode = DragMode::None;
}

void ArrangementView::mouseDoubleClick(const juce::MouseEvent& e)
{
    if (e.x < kHeaderWidth || e.y < kTopFixedHeight)
        return;

    bool inAuto = false;
    const int ti = hitTestTrack(e.y, &inAuto);
    if (ti < 0 || inAuto)
        return;

    const int ci = hitTestClip(ti, e.x);
    if (ci >= 0)
    {
        if (onClipOpenedForEdit)
            onClipOpenedForEdit({ ti, false, ci });
    }
    else
    {
        // Double-clicking empty timeline creates a new 4-beat MIDI clip and opens Piano Roll!
        const double beat = std::floor(xToBeat(e.x) / 4.0) * 4.0;
        int newIdx = 0;
        audioEngine.mutateProject([ti, beat, &newIdx](Project& p) {
            auto& track = p.tracks[static_cast<size_t>(ti)];
            Clip c;
            c.id = makeUniqueId("clip");
            c.name = track.name + " Clip";
            c.type = ClipType::Midi;
            c.startBeat = beat;
            c.lengthBeats = 4.0;
            c.loopLengthBeats = 4.0;
            c.colour = track.colour;
            track.arrangementClips.push_back(std::move(c));
            newIdx = static_cast<int>(track.arrangementClips.size()) - 1;
        });
        if (onProjectChanged) onProjectChanged();
        if (onClipOpenedForEdit) onClipOpenedForEdit({ ti, false, newIdx });
    }
}

void ArrangementView::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    if (e.mods.isCtrlDown())
    {
        const double factor = wheel.deltaY > 0 ? 1.15 : 0.87;
        pixelsPerBeat = std::clamp(pixelsPerBeat * factor, 14.0, 140.0);
    }
    else if (e.mods.isShiftDown() || std::abs(wheel.deltaX) > std::abs(wheel.deltaY))
    {
        const double d = (std::abs(wheel.deltaX) > 0.01f) ? -wheel.deltaX : -wheel.deltaY;
        scrollBeats = std::max(0.0, scrollBeats + d * 4.0);
    }
    else
    {
        scrollY = std::max(0, scrollY - static_cast<int>(wheel.deltaY * 45.0f));
    }
    repaint();
}

bool ArrangementView::isInterestedInFileDrag(const juce::StringArray& files)
{
    for (const auto& f : files)
    {
        const auto ext = juce::File(f).getFileExtension().toLowerCase();
        if (ext == ".wav" || ext == ".aiff" || ext == ".aif" || ext == ".flac" || ext == ".ogg" || ext == ".mp3")
            return true;
    }
    return false;
}

void ArrangementView::filesDropped(const juce::StringArray& files, int x, int y)
{
    int ti = hitTestTrack(y);
    if (ti < 0) ti = selectedTrack;
    const double beat = snapBeat(xToBeat(x));
    for (const auto& f : files)
    {
        juce::String err;
        if (audioEngine.importAudioFileToTrack(juce::File(f), ti, beat, &err))
        {
            if (onInfoStatus) onInfoStatus("Imported audio file: " + juce::File(f).getFileName());
            if (onProjectChanged) onProjectChanged();
        }
    }
}

void ArrangementView::showClipContextMenu(int trackIndex, int clipIndex, juce::Point<int> pos)
{
    juce::PopupMenu m;
    m.addItem(1, "Edit in Piano Roll");
    m.addItem(2, "Duplicate Clip");
    m.addItem(3, "Split at Playhead");
    m.addItem(4, "Send Copy to Session Slot 1");
    m.addItem(5, "Toggle Mute Clip");
    m.addSeparator();
    m.addItem(6, "Delete Clip");

    m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ pos.x, pos.y, 1, 1 }), [this, trackIndex, clipIndex](int choice) {
        if (choice == 1)
        {
            if (onClipOpenedForEdit) onClipOpenedForEdit({ trackIndex, false, clipIndex });
            return;
        }
        if (choice <= 0) return;

        audioEngine.mutateProject([this, trackIndex, clipIndex, choice](Project& p) {
            if (trackIndex < 0 || trackIndex >= static_cast<int>(p.tracks.size())) return;
            auto& track = p.tracks[static_cast<size_t>(trackIndex)];
            if (clipIndex < 0 || clipIndex >= static_cast<int>(track.arrangementClips.size())) return;
            auto& clip = track.arrangementClips[static_cast<size_t>(clipIndex)];

            switch (choice)
            {
                case 2: // Duplicate
                {
                    Clip dup = clip;
                    dup.id = makeUniqueId("clip");
                    dup.startBeat = clip.startBeat + clip.lengthBeats;
                    track.arrangementClips.push_back(std::move(dup));
                    break;
                }
                case 3: // Split at playhead
                {
                    const double ph = audioEngine.getPlayheadBeat();
                    if (ph > clip.startBeat + 0.25 && ph < clip.startBeat + clip.lengthBeats - 0.25)
                    {
                        Clip right = clip;
                        right.id = makeUniqueId("clip");
                        const double cutLocal = ph - clip.startBeat;
                        right.startBeat = ph;
                        right.lengthBeats = clip.lengthBeats - cutLocal;
                        clip.lengthBeats = cutLocal;
                        track.arrangementClips.push_back(std::move(right));
                    }
                    break;
                }
                case 4: // Copy to Session Slot 1
                {
                    Clip sc = clip;
                    sc.id = makeUniqueId("sess");
                    sc.startBeat = 0.0;
                    track.sessionClips[0] = std::move(sc);
                    break;
                }
                case 5:
                    clip.muted = !clip.muted;
                    break;
                case 6:
                    track.arrangementClips.erase(track.arrangementClips.begin() + clipIndex);
                    break;
                default: break;
            }
        });
        if (onProjectChanged) onProjectChanged();
    });
}

void ArrangementView::showAddTrackMenu(juce::Point<int> pos)
{
    juce::PopupMenu m;
    m.addItem(1, "Add MIDI / Synth Track");
    m.addItem(2, "Add Drum Track (Impact Drum Rack)");
    m.addItem(3, "Add Guitar / Bass Track (Twin & Tweed Amp)");
    m.addItem(4, "Add Audio Track");

    m.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ pos.x, pos.y, 1, 1 }), [this](int choice) {
        if (choice <= 0) return;
        TrackType tt = TrackType::Midi;
        if (choice == 2) tt = TrackType::Drum;
        else if (choice == 3) tt = TrackType::Guitar;
        else if (choice == 4) tt = TrackType::Audio;

        int newIdx = 0;
        audioEngine.mutateProject([tt, &newIdx](Project& p) {
            newIdx = static_cast<int>(p.tracks.size());
            p.tracks.push_back(Track::makeNew(tt, newIdx));
        });
        selectedTrack = newIdx;
        audioEngine.setSelectedTrackIndex(newIdx);
        if (onTrackSelected) onTrackSelected(newIdx);
        if (onProjectChanged) onProjectChanged();
    });
}

} // namespace sluga
