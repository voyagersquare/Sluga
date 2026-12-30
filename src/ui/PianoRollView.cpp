#include "ui/PianoRollView.h"
#include "ui/SlugaLookAndFeel.h"

#include <algorithm>
#include <cmath>

namespace sluga
{

PianoRollView::PianoRollView(AudioEngine& engine) : audioEngine(engine)
{
    gridBox.addItem("Grid 1/4", 1);
    gridBox.addItem("Grid 1/8", 2);
    gridBox.addItem("Grid 1/16", 3);
    gridBox.setSelectedId(3, juce::dontSendNotification);
    gridBox.onChange = [this] {
        if (gridBox.getSelectedId() == 1) gridSnap = 1.0;
        else if (gridBox.getSelectedId() == 2) gridSnap = 0.5;
        else gridSnap = 0.25;
    };
    addAndMakeVisible(gridBox);

    scaleLockBtn.setClickingTogglesState(true);
    scaleLockBtn.setToggleState(true, juce::dontSendNotification);
    scaleLockBtn.setColour(juce::TextButton::buttonOnColourId, theme::accentViolet);
    scaleLockBtn.onClick = [this] {
        scaleLock = scaleLockBtn.getToggleState();
        repaint();
    };
    addAndMakeVisible(scaleLockBtn);

    auto initTool = [this](juce::TextButton& b, const juce::Colour& col) {
        b.setColour(juce::TextButton::buttonColourId, col);
        addAndMakeVisible(b);
    };
    initTool(quantizeBtn, theme::bgElevated);
    initTool(humanizeBtn, theme::bgElevated);
    initTool(arpBtn, theme::accentCyan.withAlpha(0.24f));
    initTool(strumBtn, theme::accentCyan.withAlpha(0.24f));
    initTool(invertBtn, theme::bgElevated);
    initTool(euclidBtn, theme::accentAmber.withAlpha(0.26f));
    initTool(seedBtn, theme::accentViolet.withAlpha(0.28f));
    initTool(clearBtn, theme::accentRed.withAlpha(0.24f));

    quantizeBtn.onClick = [this] {
        applyTransform([this](auto& notes, const auto&, const auto&) {
            MusicTheory::quantizeNotes(notes, gridSnap, 1.0f);
        }, "Quantized MIDI notes to grid");
    };
    humanizeBtn.onClick = [this] {
        applyTransform([this](auto& notes, const auto&, const auto&) {
            MusicTheory::humanizeNotes(notes, 0.04, 0.14f, ++seedCounter);
        }, "Humanized note timing & velocity");
    };
    arpBtn.onClick = [this] {
        applyTransform([this](auto& notes, const auto&, const auto&) {
            notes = MusicTheory::arpeggiateNotes(notes, gridSnap, 1, true);
        }, "Applied Live 12 Arpeggiate MIDI Transform");
    };
    strumBtn.onClick = [this] {
        applyTransform([](auto& notes, const auto&, const auto&) {
            MusicTheory::strumNotes(notes, 0.12);
        }, "Applied Guitar Strum Transform");
    };
    invertBtn.onClick = [this] {
        applyTransform([](auto& notes, const auto&, const Project& p) {
            MusicTheory::invertNotes(notes, p.keyRoot, p.keyScale);
        }, "Inverted melody inside current Key & Scale");
    };
    euclidBtn.onClick = [this] {
        applyTransform([this](auto& notes, const Clip& c, const Project& p) {
            const int pitch = (selection.trackIndex == 0) ? 36 : (48 + p.keyRoot);
            notes = MusicTheory::generateEuclideanPattern(5, 16, std::max(4.0, c.loopLengthBeats), pitch, 0.88f);
        }, "Generated Euclidean (5/16) Rhythm Pattern");
    };
    seedBtn.onClick = [this] {
        applyTransform([this](auto& notes, const Clip& c, const Project& p) {
            notes = MusicTheory::generateScaleMelodySeed(p.keyRoot, p.keyScale, std::max(4.0, c.loopLengthBeats), 4, ++seedCounter);
        }, "Generated Scale-Locked Melody Seed");
    };
    clearBtn.onClick = [this] {
        applyTransform([](auto& notes, const auto&, const auto&) {
            notes.clear();
        }, "Cleared clip MIDI notes");
    };
}

void PianoRollView::setTargetClip(ClipSelection sel)
{
    selection = sel;
    repaint();
}

void PianoRollView::syncFromEngine(const Project& project, const EngineTelemetry& tel)
{
    cachedProject = project;
    lastTelemetry = tel;
    if (selection.trackIndex >= static_cast<int>(project.tracks.size()))
        selection.trackIndex = std::max(0, static_cast<int>(project.tracks.size()) - 1);
    repaint();
}

Clip* PianoRollView::getEditableClip(Project& p) const
{
    if (selection.trackIndex < 0 || selection.trackIndex >= static_cast<int>(p.tracks.size()))
        return nullptr;
    auto& tr = p.tracks[static_cast<size_t>(selection.trackIndex)];
    if (selection.isSession)
    {
        if (selection.clipIndex >= 0 && selection.clipIndex < kNumSessionScenes && tr.sessionClips[static_cast<size_t>(selection.clipIndex)].has_value())
            return &(*tr.sessionClips[static_cast<size_t>(selection.clipIndex)]);
        return nullptr;
    }
    if (selection.clipIndex >= 0 && selection.clipIndex < static_cast<int>(tr.arrangementClips.size()))
        return &tr.arrangementClips[static_cast<size_t>(selection.clipIndex)];
    if (!tr.arrangementClips.empty())
        return &tr.arrangementClips[0];
    return nullptr;
}

const Clip* PianoRollView::getReadOnlyClip(const Project& p) const
{
    if (selection.trackIndex < 0 || selection.trackIndex >= static_cast<int>(p.tracks.size()))
        return nullptr;
    const auto& tr = p.tracks[static_cast<size_t>(selection.trackIndex)];
    if (selection.isSession)
    {
        if (selection.clipIndex >= 0 && selection.clipIndex < kNumSessionScenes && tr.sessionClips[static_cast<size_t>(selection.clipIndex)].has_value())
            return &(*tr.sessionClips[static_cast<size_t>(selection.clipIndex)]);
        return nullptr;
    }
    if (selection.clipIndex >= 0 && selection.clipIndex < static_cast<int>(tr.arrangementClips.size()))
        return &tr.arrangementClips[static_cast<size_t>(selection.clipIndex)];
    if (!tr.arrangementClips.empty())
        return &tr.arrangementClips[0];
    return nullptr;
}

void PianoRollView::applyTransform(const std::function<void(std::vector<MidiNote>&, const Clip&, const Project&)>& fn,
                                   const juce::String& statusMsg)
{
    audioEngine.mutateProject([this, &fn](Project& p) {
        if (auto* clip = getEditableClip(p))
            fn(clip->notes, *clip, p);
    });
    if (onInfoStatus) onInfoStatus(statusMsg);
    if (onProjectChanged) onProjectChanged();
}

int PianoRollView::beatToX(double beat) const { return kKeyboardWidth + static_cast<int>(std::round(beat * pixelsPerBeat)); }
double PianoRollView::xToBeat(int x) const { return std::max(0.0, static_cast<double>(x - kKeyboardWidth) / pixelsPerBeat); }
int PianoRollView::pitchToY(int pitch) const { return kToolbarHeight + (topVisiblePitch - pitch) * rowHeight; }
int PianoRollView::yToPitch(int y) const { return std::clamp(topVisiblePitch - (y - kToolbarHeight) / rowHeight, kMinNote, kMaxNote); }
double PianoRollView::snapBeat(double beat) const { return std::max(0.0, std::floor(beat / gridSnap) * gridSnap); }

void PianoRollView::resized()
{
    auto bar = getLocalBounds().removeFromTop(kToolbarHeight).reduced(6, 4);
    bar.removeFromLeft(156); // clip name & key label
    gridBox.setBounds(bar.removeFromLeft(84)); bar.removeFromLeft(4);
    scaleLockBtn.setBounds(bar.removeFromLeft(78)); bar.removeFromLeft(8);

    quantizeBtn.setBounds(bar.removeFromLeft(64)); bar.removeFromLeft(3);
    humanizeBtn.setBounds(bar.removeFromLeft(68)); bar.removeFromLeft(3);
    arpBtn.setBounds(bar.removeFromLeft(42)); bar.removeFromLeft(3);
    strumBtn.setBounds(bar.removeFromLeft(50)); bar.removeFromLeft(3);
    invertBtn.setBounds(bar.removeFromLeft(48)); bar.removeFromLeft(6);
    euclidBtn.setBounds(bar.removeFromLeft(68)); bar.removeFromLeft(3);
    seedBtn.setBounds(bar.removeFromLeft(86)); bar.removeFromLeft(3);
    clearBtn.setBounds(bar.removeFromRight(48));
}

void PianoRollView::paint(juce::Graphics& g)
{
    g.fillAll(theme::bgDarkest);

    // Top Toolbar
    g.setColour(theme::bgPanel);
    g.fillRect(0, 0, getWidth(), kToolbarHeight);
    g.setColour(theme::borderSubtle);
    g.fillRect(0, kToolbarHeight - 1, getWidth(), 1);

    const Clip* clip = getReadOnlyClip(cachedProject);
    const juce::String title = clip ? (clip->name + "  (" + MusicTheory::getNoteName(cachedProject.keyRoot) + " "
                                       + MusicTheory::getScaleName(cachedProject.keyScale) + ")")
                                    : "No MIDI Clip Selected";
    g.setColour(theme::accentViolet);
    g.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
    g.drawText(title, 8, 0, 152, kToolbarHeight, juce::Justification::centredLeft, true);

    const int gridBottom = getHeight() - kVelocityHeight;
    const int gridH = std::max(1, gridBottom - kToolbarHeight);
    const int visibleRows = gridH / rowHeight + 2;

    g.saveState();
    g.reduceClipRegion(0, kToolbarHeight, getWidth(), gridH);

    // Draw Horizontal Piano Rows + Keyboard Keys
    for (int i = 0; i < visibleRows; ++i)
    {
        const int pitch = topVisiblePitch - i;
        if (pitch < kMinNote || pitch > kMaxNote) continue;
        const int y = kToolbarHeight + i * rowHeight;
        const int pc = pitch % 12;
        const bool isBlack = (pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10);
        const bool inScale = MusicTheory::isNoteInScale(pitch, cachedProject.keyRoot, cachedProject.keyScale);

        // Piano key
        g.setColour(isBlack ? juce::Colour(0xff14171e) : juce::Colour(0xffd7dee9));
        g.fillRect(0, y, kKeyboardWidth - 1, rowHeight - 1);
        if (inScale && scaleHighlight)
        {
            g.setColour(pitch % 12 == cachedProject.keyRoot ? theme::accentAmber : theme::accentViolet);
            g.fillRect(kKeyboardWidth - 6, y + 2, 4, rowHeight - 4);
        }
        if (pc == 0 || pc == cachedProject.keyRoot)
        {
            g.setColour(isBlack ? theme::textPrimary : theme::bgDarkest);
            g.setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
            g.drawText(MusicTheory::getMidiNoteName(pitch), 4, y, kKeyboardWidth - 12, rowHeight, juce::Justification::centredLeft, false);
        }

        // Row background (Live 12 scale highlighting!)
        juce::Colour rowCol = theme::bgDarkest;
        if (scaleHighlight && inScale)
            rowCol = (pc == cachedProject.keyRoot) ? theme::accentAmber.withAlpha(0.10f) : theme::bgSurface.withAlpha(0.55f);
        else if (isBlack)
            rowCol = theme::bgDarkest.darker(0.25f);
        g.setColour(rowCol);
        g.fillRect(kKeyboardWidth, y, getWidth() - kKeyboardWidth, rowHeight);

        g.setColour(theme::borderSubtle.withAlpha(0.35f));
        g.drawHorizontalLine(y + rowHeight - 1, static_cast<float>(kKeyboardWidth), static_cast<float>(getWidth()));
    }

    // Vertical Beat & Subdivision Grid Lines
    const double maxBeats = clip ? std::max(8.0, clip->loopLengthBeats) : 16.0;
    const int subDivs = static_cast<int>(maxBeats / gridSnap) + 1;
    for (int s = 0; s <= subDivs; ++s)
    {
        const double b = s * gridSnap;
        const int gx = beatToX(b);
        if (gx > getWidth()) break;
        const bool isBar = std::fmod(b, 4.0) < 1e-4;
        const bool isBeat = std::fmod(b, 1.0) < 1e-4;
        g.setColour(isBar ? theme::borderStrong : (isBeat ? theme::borderSubtle : theme::borderSubtle.withAlpha(0.25f)));
        g.drawVerticalLine(gx, static_cast<float>(kToolbarHeight), static_cast<float>(gridBottom));
    }

    // Draw MIDI Notes (strictly clipped right of piano keyboard)
    if (clip)
    {
        g.saveState();
        g.reduceClipRegion(kKeyboardWidth, kToolbarHeight, std::max(1, getWidth() - kKeyboardWidth), gridH);
        for (const auto& n : clip->notes)
        {
            const int x0 = beatToX(n.startBeat);
            const int w = std::max(6, beatToX(n.startBeat + n.lengthBeats) - x0);
            const int y = pitchToY(n.pitch);
            auto nr = juce::Rectangle<float>(static_cast<float>(x0 + 1), static_cast<float>(y + 1),
                                             static_cast<float>(w - 2), static_cast<float>(rowHeight - 2));
            const auto col = clip->colour.withMultipliedBrightness(0.65f + n.velocity * 0.45f);
            g.setColour(col);
            g.fillRoundedRectangle(nr, 2.5f);
            g.setColour(col.brighter(0.35f));
            g.drawRoundedRectangle(nr, 2.5f, 0.9f);
        }

        // Playhead line inside clip
        if (lastTelemetry.playing)
        {
            const double localBeat = std::fmod(std::max(0.0, lastTelemetry.playheadBeat - (selection.isSession ? 0.0 : clip->startBeat)),
                                               std::max(0.5, clip->loopLengthBeats));
            const int phX = beatToX(localBeat);
            g.setColour(theme::accentAmber);
            g.fillRect(phX, kToolbarHeight, 2, gridH);
        }
        g.restoreState();
    }

    g.restoreState();

    // Bottom Velocity Lane
    auto velRect = juce::Rectangle<int>(0, gridBottom, getWidth(), kVelocityHeight);
    g.setColour(theme::bgPanel);
    g.fillRect(velRect);
    g.setColour(theme::borderStrong);
    g.fillRect(0, gridBottom, getWidth(), 1);
    g.setColour(theme::textMuted);
    g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
    g.drawText("VEL", 6, gridBottom + 4, kKeyboardWidth - 10, 14, juce::Justification::centredLeft, false);

    if (clip)
    {
        g.saveState();
        g.reduceClipRegion(kKeyboardWidth, gridBottom, std::max(1, getWidth() - kKeyboardWidth), kVelocityHeight);
        for (const auto& n : clip->notes)
        {
            const int x = beatToX(n.startBeat) + 4;
            const int barH = static_cast<int>(n.velocity * (kVelocityHeight - 10));
            g.setColour(clip->colour.withAlpha(0.85f));
            g.fillRect(x, getHeight() - 4 - barH, 4, barH);
            g.setColour(theme::textPrimary);
            g.fillEllipse(static_cast<float>(x - 1), static_cast<float>(getHeight() - 7 - barH), 6.0f, 6.0f);
        }
        g.restoreState();
    }
}

void PianoRollView::mouseDown(const juce::MouseEvent& e)
{
    dragOp = DragOp::None;
    dragNoteIdx = -1;
    const int gridBottom = getHeight() - kVelocityHeight;

    // 1. Click Piano Keyboard to audition note live!
    if (e.x < kKeyboardWidth && e.y >= kToolbarHeight && e.y < gridBottom)
    {
        const int pitch = yToPitch(e.y);
        lastAuditionedPitch = pitch;
        audioEngine.sendLiveNoteOn(selection.trackIndex, pitch, 0.85f);
        return;
    }

    // 2. Velocity Lane click
    if (e.x >= kKeyboardWidth && e.y >= gridBottom)
    {
        const Clip* clip = getReadOnlyClip(cachedProject);
        if (!clip) return;
        const double beat = xToBeat(e.x);
        int closest = -1;
        double bestDist = 0.35;
        for (size_t i = 0; i < clip->notes.size(); ++i)
        {
            const double d = std::abs(clip->notes[i].startBeat - beat);
            if (d < bestDist) { bestDist = d; closest = static_cast<int>(i); }
        }
        if (closest >= 0)
        {
            dragOp = DragOp::Velocity;
            dragNoteIdx = closest;
            const float vel = std::clamp(static_cast<float>(getHeight() - 4 - e.y) / static_cast<float>(kVelocityHeight - 10), 0.1f, 1.0f);
            audioEngine.mutateProject([this, closest, vel](Project& p) {
                if (auto* c = getEditableClip(p))
                    if (closest < static_cast<int>(c->notes.size()))
                        c->notes[static_cast<size_t>(closest)].velocity = vel;
            }, false);
            if (onProjectChanged) onProjectChanged();
        }
        return;
    }

    // 3. Note Grid interaction
    if (e.x >= kKeyboardWidth && e.y >= kToolbarHeight && e.y < gridBottom)
    {
        const Clip* clip = getReadOnlyClip(cachedProject);
        if (!clip) return;

        // Hit test existing notes
        for (int i = static_cast<int>(clip->notes.size()) - 1; i >= 0; --i)
        {
            const auto& n = clip->notes[static_cast<size_t>(i)];
            const int x0 = beatToX(n.startBeat);
            const int x1 = std::max(x0 + 8, beatToX(n.startBeat + n.lengthBeats));
            const int y0 = pitchToY(n.pitch);
            if (e.x >= x0 && e.x <= x1 && e.y >= y0 && e.y <= y0 + rowHeight)
            {
                if (e.mods.isPopupMenu())
                {
                    audioEngine.mutateProject([this, i](Project& p) {
                        if (auto* c = getEditableClip(p))
                            if (i < static_cast<int>(c->notes.size()))
                                c->notes.erase(c->notes.begin() + i);
                    });
                    if (onProjectChanged) onProjectChanged();
                    return;
                }
                dragNoteIdx = i;
                if (std::abs(e.x - x1) <= 7)
                {
                    dragOp = DragOp::ResizeNote;
                }
                else
                {
                    dragOp = DragOp::MoveNote;
                    dragBeatOffset = xToBeat(e.x) - n.startBeat;
                    audioEngine.sendLiveNoteOn(selection.trackIndex, n.pitch, n.velocity);
                    lastAuditionedPitch = n.pitch;
                }
                return;
            }
        }

        // Empty grid click -> insert new note (locked to scale if enabled!)
        int pitch = yToPitch(e.y);
        if (scaleLock)
            pitch = MusicTheory::quantizeNoteToScale(pitch, cachedProject.keyRoot, cachedProject.keyScale);
        const double beat = snapBeat(xToBeat(e.x));

        audioEngine.mutateProject([this, beat, pitch](Project& p) {
            if (auto* c = getEditableClip(p))
                c->notes.push_back({ beat, std::max(0.25, gridSnap), pitch, 0.85f });
        });
        audioEngine.sendLiveNoteOn(selection.trackIndex, pitch, 0.85f);
        lastAuditionedPitch = pitch;
        if (onProjectChanged) onProjectChanged();
    }
}

void PianoRollView::mouseDrag(const juce::MouseEvent& e)
{
    if (dragNoteIdx < 0)
        return;

    if (dragOp == DragOp::MoveNote)
    {
        const double newBeat = snapBeat(std::max(0.0, xToBeat(e.x) - dragBeatOffset));
        int newPitch = yToPitch(e.y);
        if (scaleLock)
            newPitch = MusicTheory::quantizeNoteToScale(newPitch, cachedProject.keyRoot, cachedProject.keyScale);

        audioEngine.mutateProject([this, newBeat, newPitch](Project& p) {
            if (auto* c = getEditableClip(p))
                if (dragNoteIdx < static_cast<int>(c->notes.size()))
                {
                    c->notes[static_cast<size_t>(dragNoteIdx)].startBeat = newBeat;
                    c->notes[static_cast<size_t>(dragNoteIdx)].pitch = newPitch;
                }
        }, false);
        if (onProjectChanged) onProjectChanged();
    }
    else if (dragOp == DragOp::ResizeNote)
    {
        const double endB = std::max(gridSnap, snapBeat(xToBeat(e.x) + gridSnap));
        audioEngine.mutateProject([this, endB](Project& p) {
            if (auto* c = getEditableClip(p))
                if (dragNoteIdx < static_cast<int>(c->notes.size()))
                {
                    auto& n = c->notes[static_cast<size_t>(dragNoteIdx)];
                    n.lengthBeats = std::max(gridSnap, endB - n.startBeat);
                }
        }, false);
        if (onProjectChanged) onProjectChanged();
    }
    else if (dragOp == DragOp::Velocity)
    {
        const float vel = std::clamp(static_cast<float>(getHeight() - 4 - e.y) / static_cast<float>(kVelocityHeight - 10), 0.1f, 1.0f);
        audioEngine.mutateProject([this, vel](Project& p) {
            if (auto* c = getEditableClip(p))
                if (dragNoteIdx < static_cast<int>(c->notes.size()))
                    c->notes[static_cast<size_t>(dragNoteIdx)].velocity = vel;
        }, false);
        if (onProjectChanged) onProjectChanged();
    }
}

void PianoRollView::mouseUp(const juce::MouseEvent&)
{
    if (lastAuditionedPitch >= 0)
    {
        audioEngine.sendLiveNoteOff(selection.trackIndex, lastAuditionedPitch);
        lastAuditionedPitch = -1;
    }
    dragOp = DragOp::None;
    dragNoteIdx = -1;
}

void PianoRollView::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    if (e.mods.isCtrlDown())
        pixelsPerBeat = std::clamp(pixelsPerBeat * (wheel.deltaY > 0 ? 1.15 : 0.87), 28.0, 220.0);
    else
        topVisiblePitch = std::clamp(topVisiblePitch + (wheel.deltaY > 0 ? 2 : -2), kMinNote + 12, kMaxNote);
    repaint();
}

} // namespace sluga
