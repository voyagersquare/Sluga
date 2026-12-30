#include "ui/SessionView.h"
#include "ui/SlugaLookAndFeel.h"

#include <algorithm>
#include <cmath>

namespace sluga
{

SessionView::SessionView(AudioEngine& engine) : audioEngine(engine)
{
    quantizeBox.addItem("Launch: Immediate", 1);
    quantizeBox.addItem("Launch: 1 Beat", 2);
    quantizeBox.addItem("Launch: 1 Bar", 3);
    quantizeBox.setSelectedId(3, juce::dontSendNotification);
    quantizeBox.onChange = [this] {
        const auto q = static_cast<LaunchQuantize>(std::clamp(quantizeBox.getSelectedId() - 1, 0, 2));
        audioEngine.mutateProject([q](Project& p) { p.launchQuantize = q; }, false);
    };
    addAndMakeVisible(quantizeBox);

    stopAllBtn.setColour(juce::TextButton::buttonColourId, theme::accentRed.withAlpha(0.28f));
    stopAllBtn.onClick = [this] {
        audioEngine.stopAllSessionClips();
        if (onProjectChanged) onProjectChanged();
    };
    addAndMakeVisible(stopAllBtn);

    printSceneBtn.setColour(juce::TextButton::buttonColourId, theme::accentAmber.withAlpha(0.26f));
    printSceneBtn.onClick = [this] {
        const double targetBeat = std::floor(audioEngine.getPlayheadBeat() / 4.0) * 4.0;
        audioEngine.printSceneToArrangement(lastLaunchedScene, targetBeat);
        if (onInfoStatus)
            onInfoStatus("Printed Scene " + juce::String(lastLaunchedScene + 1) + " into Arrangement at Bar " + juce::String(static_cast<int>(targetBeat / 4.0) + 1));
        if (onProjectChanged) onProjectChanged();
    };
    addAndMakeVisible(printSceneBtn);
}

void SessionView::syncFromEngine(const Project& project, const EngineTelemetry& tel, int selectedTrackIdx)
{
    cachedProject = project;
    lastTelemetry = tel;
    selectedTrack = std::clamp(selectedTrackIdx, 0, std::max(0, static_cast<int>(project.tracks.size()) - 1));
    quantizeBox.setSelectedId(static_cast<int>(project.launchQuantize) + 1, juce::dontSendNotification);
    repaint();
}

int SessionView::getTrackColumnWidth() const
{
    const int masterW = (getWidth() < 560) ? 108 : kMasterColW;
    const int count = std::max(1, static_cast<int>(cachedProject.tracks.size()));
    const int avail = std::max(100, getWidth() - masterW - 18 - (count - 1) * 4);
    return std::clamp(avail / count, 56, 172);
}

void SessionView::resized()
{
    auto top = getLocalBounds().removeFromTop(kTopBarHeight).reduced(6, 4);
    const bool compact = getWidth() < 560;
    top.removeFromLeft(compact ? 68 : 126); // title space
    quantizeBox.setBounds(top.removeFromLeft(compact ? 110 : 132));
    top.removeFromLeft(4);
    printSceneBtn.setBounds(top.removeFromLeft(compact ? 108 : 126));
    top.removeFromLeft(4);
    stopAllBtn.setBounds(top.removeFromRight(std::min(compact ? 74 : 102, std::max(54, top.getWidth()))));
}

void SessionView::paint(juce::Graphics& g)
{
    g.fillAll(theme::bgDarkest);
    const bool compact = getWidth() < 560;
    const int masterW = compact ? 108 : kMasterColW;

    // Header bar
    g.setColour(theme::bgPanel);
    g.fillRect(0, 0, getWidth(), kTopBarHeight);
    g.setColour(theme::borderSubtle);
    g.fillRect(0, kTopBarHeight - 1, getWidth(), 1);
    g.setColour(theme::accentAmber);
    g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
    g.drawText(compact ? "SESSION" : "SESSION LAUNCHER", 8, 0, compact ? 66 : 124, kTopBarHeight, juce::Justification::centredLeft, true);

    const int colW = getTrackColumnWidth();
    const int gridTop = kTopBarHeight + 6;
    const int startX = 6;
    const int masterX = getWidth() - masterW - 6;

    // Track Columns (clipped strictly left of Master Scenes!)
    g.saveState();
    g.reduceClipRegion(0, gridTop, std::max(1, masterX - 4), getHeight() - gridTop);
    for (int ti = 0; ti < static_cast<int>(cachedProject.tracks.size()); ++ti)
    {
        const auto& tr = cachedProject.tracks[static_cast<size_t>(ti)];
        const int x = startX + ti * (colW + 4);
        const bool isSel = (ti == selectedTrack);

        // Track Header Card
        auto hdr = juce::Rectangle<int>(x, gridTop, colW, kTrackHeaderH);
        g.setColour(isSel ? theme::bgElevated : theme::bgSurface);
        g.fillRoundedRectangle(hdr.toFloat(), 4.0f);
        g.setColour(tr.colour);
        g.fillRoundedRectangle(static_cast<float>(x), static_cast<float>(gridTop), static_cast<float>(colW), 4.0f, 2.0f);
        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(compact ? 10.0f : 11.5f, juce::Font::bold)));
        g.drawText(tr.name, hdr.reduced(4, 5), juce::Justification::centredLeft, true);

        // Clip Slots (Scenes 0..7)
        const int slotsTop = gridTop + kTrackHeaderH + 4;
        for (int s = 0; s < kNumSessionScenes; ++s)
        {
            const int sy = slotsTop + s * (kSlotHeight + 3);
            auto slotRect = juce::Rectangle<int>(x, sy, colW, kSlotHeight);
            const auto& opt = tr.sessionClips[static_cast<size_t>(s)];
            const bool isPlayingSlot = (tr.activeSessionSlot == s && lastTelemetry.playing);
            const bool isQueuedSlot = (tr.queuedSessionSlot == s);

            if (opt.has_value())
            {
                const auto col = opt->colour;
                g.setColour(isPlayingSlot ? col.withAlpha(0.88f) : col.withAlpha(0.26f));
                g.fillRoundedRectangle(slotRect.toFloat(), 4.0f);

                if (isPlayingSlot)
                {
                    const double prog = std::fmod(lastTelemetry.playheadBeat, std::max(0.5, opt->loopLengthBeats))
                                      / std::max(0.5, opt->loopLengthBeats);
                    g.setColour(juce::Colours::white.withAlpha(0.22f));
                    g.fillRoundedRectangle(static_cast<float>(slotRect.getX()), static_cast<float>(slotRect.getBottom() - 4),
                                           static_cast<float>(slotRect.getWidth() * prog), 3.0f, 1.5f);
                }

                juce::Path tri;
                const float tx = static_cast<float>(slotRect.getX() + 6);
                const float ty = static_cast<float>(slotRect.getCentreY());
                tri.addTriangle(tx, ty - 4.5f, tx, ty + 4.5f, tx + 7.0f, ty);
                g.setColour(isPlayingSlot ? theme::bgDarkest : (isQueuedSlot ? theme::accentAmber : col.brighter(0.35f)));
                g.fillPath(tri);

                g.setColour(isPlayingSlot ? theme::bgDarkest : theme::textPrimary);
                g.setFont(juce::Font(juce::FontOptions(compact ? 9.5f : 11.0f, juce::Font::bold)));
                g.drawText(opt->name, slotRect.withTrimmedLeft(17).reduced(2, 0), juce::Justification::centredLeft, true);

                g.setColour(isQueuedSlot ? theme::accentAmber : col.brighter(0.15f));
                g.drawRoundedRectangle(slotRect.toFloat(), 4.0f, isQueuedSlot ? 1.8f : 1.0f);
            }
            else
            {
                g.setColour(theme::bgPanel);
                g.fillRoundedRectangle(slotRect.toFloat(), 4.0f);
                g.setColour(theme::borderSubtle.withAlpha(0.55f));
                g.drawRoundedRectangle(slotRect.toFloat(), 4.0f, 0.8f);
                g.setColour(theme::textMuted.withAlpha(0.45f));
                g.drawRect(slotRect.getX() + 8, slotRect.getCentreY() - 3, 6, 6);
            }
        }

        // Track Stop & Meter Footer
        const int footY = slotsTop + kNumSessionScenes * (kSlotHeight + 3) + 4;
        auto foot = juce::Rectangle<int>(x, footY, colW, kFooterHeight);
        g.setColour(theme::bgSurface);
        g.fillRoundedRectangle(foot.toFloat(), 4.0f);
        g.setColour(theme::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
        g.drawText(compact ? "STOP" : "STOP TRACK", foot.withHeight(18), juce::Justification::centred, false);

        MeterSnapshot ms;
        if (ti < static_cast<int>(lastTelemetry.trackMeters.size()))
            ms = lastTelemetry.trackMeters[static_cast<size_t>(ti)];
        SlugaLookAndFeel::drawStereoMeter(g, foot.withTrimmedTop(20).reduced(5, 4).toFloat(),
                                          ms.peakL, ms.peakR, ms.rmsL, ms.rmsR, false);
    }
    g.restoreState();

    // Master Scenes Column (Right side, Ableton Live 12 style)
    auto mHdr = juce::Rectangle<int>(masterX, gridTop, masterW, kTrackHeaderH);
    g.setColour(theme::bgElevated);
    g.fillRoundedRectangle(mHdr.toFloat(), 4.0f);
    g.setColour(theme::accentAmber);
    g.fillRoundedRectangle(static_cast<float>(masterX), static_cast<float>(gridTop), static_cast<float>(masterW), 4.0f, 2.0f);
    g.setColour(theme::textPrimary);
    g.setFont(juce::Font(juce::FontOptions(compact ? 10.0f : 11.5f, juce::Font::bold)));
    g.drawText(compact ? "SCENES" : "MASTER SCENES", mHdr.reduced(6, 5), juce::Justification::centredLeft, true);

    const int slotsTop = gridTop + kTrackHeaderH + 4;
    for (int s = 0; s < kNumSessionScenes; ++s)
    {
        const int sy = slotsTop + s * (kSlotHeight + 3);
        auto sr = juce::Rectangle<int>(masterX, sy, masterW, kSlotHeight);
        const bool isLast = (s == lastLaunchedScene);

        g.setColour(isLast ? theme::accentAmber.withAlpha(0.24f) : theme::bgSurface);
        g.fillRoundedRectangle(sr.toFloat(), 4.0f);
        g.setColour(isLast ? theme::accentAmber : theme::borderSubtle);
        g.drawRoundedRectangle(sr.toFloat(), 4.0f, 1.0f);

        juce::Path tri;
        const float tx = static_cast<float>(sr.getX() + 7);
        const float ty = static_cast<float>(sr.getCentreY());
        tri.addTriangle(tx, ty - 4.5f, tx, ty + 4.5f, tx + 7.0f, ty);
        g.setColour(theme::accentAmber);
        g.fillPath(tri);

        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(compact ? 10.0f : 11.0f, juce::Font::bold)));
        g.drawText(cachedProject.sceneNames[static_cast<size_t>(s)], sr.withTrimmedLeft(19).reduced(2, 0),
                   juce::Justification::centredLeft, true);
    }
}

void SessionView::mouseDown(const juce::MouseEvent& e)
{
    const int gridTop = kTopBarHeight + 6;
    const int slotsTop = gridTop + kTrackHeaderH + 4;
    const int masterW = (getWidth() < 560) ? 108 : kMasterColW;
    const int masterX = getWidth() - masterW - 6;

    // Click in Master Scenes Column
    if (e.x >= masterX && e.y >= slotsTop)
    {
        const int sceneIdx = (e.y - slotsTop) / (kSlotHeight + 3);
        if (sceneIdx >= 0 && sceneIdx < kNumSessionScenes)
        {
            lastLaunchedScene = sceneIdx;
            audioEngine.launchScene(sceneIdx);
            if (onInfoStatus)
                onInfoStatus("Launched Scene: " + cachedProject.sceneNames[static_cast<size_t>(sceneIdx)]);
            if (onProjectChanged) onProjectChanged();
        }
        return;
    }

    // Click in Track Columns
    const int colW = getTrackColumnWidth();
    const int ti = (e.x - 8) / (colW + 4);
    if (ti < 0 || ti >= static_cast<int>(cachedProject.tracks.size()))
        return;

    selectedTrack = ti;
    audioEngine.setSelectedTrackIndex(ti);
    if (onTrackSelected) onTrackSelected(ti);

    const int footY = slotsTop + kNumSessionScenes * (kSlotHeight + 3) + 4;
    if (e.y >= footY)
    {
        audioEngine.stopSessionTrack(ti);
        if (onProjectChanged) onProjectChanged();
        return;
    }

    if (e.y >= slotsTop)
    {
        const int sceneIdx = (e.y - slotsTop) / (kSlotHeight + 3);
        if (sceneIdx >= 0 && sceneIdx < kNumSessionScenes)
        {
            const auto& opt = cachedProject.tracks[static_cast<size_t>(ti)].sessionClips[static_cast<size_t>(sceneIdx)];
            if (opt.has_value())
            {
                lastLaunchedScene = sceneIdx;
                audioEngine.launchSessionClip(ti, sceneIdx);
                if (onProjectChanged) onProjectChanged();
            }
            else
            {
                // Click empty slot -> create a fresh MIDI clip ready for Piano Roll!
                audioEngine.mutateProject([ti, sceneIdx](Project& p) {
                    auto& tr = p.tracks[static_cast<size_t>(ti)];
                    Clip c;
                    c.id = makeUniqueId("sclip");
                    c.name = tr.name + " " + juce::String(sceneIdx + 1);
                    c.type = ClipType::Midi;
                    c.lengthBeats = 4.0;
                    c.loopLengthBeats = 4.0;
                    c.colour = tr.colour;
                    tr.sessionClips[static_cast<size_t>(sceneIdx)] = std::move(c);
                });
                if (onProjectChanged) onProjectChanged();
            }
        }
    }
}

void SessionView::mouseDoubleClick(const juce::MouseEvent& e)
{
    const int gridTop = kTopBarHeight + 6;
    const int slotsTop = gridTop + kTrackHeaderH + 4;
    const int colW = getTrackColumnWidth();
    const int ti = (e.x - 8) / (colW + 4);
    if (ti < 0 || ti >= static_cast<int>(cachedProject.tracks.size()) || e.y < slotsTop)
        return;

    const int sceneIdx = (e.y - slotsTop) / (kSlotHeight + 3);
    if (sceneIdx >= 0 && sceneIdx < kNumSessionScenes
        && cachedProject.tracks[static_cast<size_t>(ti)].sessionClips[static_cast<size_t>(sceneIdx)].has_value())
    {
        if (onClipOpenedForEdit)
            onClipOpenedForEdit({ ti, true, sceneIdx });
    }
}

} // namespace sluga
