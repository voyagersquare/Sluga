#include "ui/StepSequencerView.h"
#include "dsp/Instruments.h"
#include "ui/SlugaLookAndFeel.h"

#include <cmath>
#include <random>

namespace sluga
{

StepSequencerView::StepSequencerView(AudioEngine& engine) : audioEngine(engine)
{
    kitBox.addItemList(ImpactDrumRack::getKitNames(), 1);
    kitBox.setSelectedId(1, juce::dontSendNotification);
    kitBox.onChange = [this] {
        const int kitIdx = kitBox.getSelectedId() - 1;
        audioEngine.mutateProject([this, kitIdx](Project& p) {
            if (selectedTrack < static_cast<int>(p.tracks.size()))
            {
                auto& tr = p.tracks[static_cast<size_t>(selectedTrack)];
                tr.stepPattern.kitIndex = kitIdx;
                for (auto& d : tr.devices)
                    if (d.type == DeviceType::DrumRack)
                        d.setParam("kit", static_cast<float>(kitIdx));
            }
        }, false);
    };
    addAndMakeVisible(kitBox);

    swingSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    swingSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 52, 20);
    swingSlider.setRange(0.0, 75.0, 1.0);
    swingSlider.setTextValueSuffix("%");
    swingSlider.setColour(juce::Slider::trackColourId, theme::accentAmber);
    swingSlider.onValueChange = [this] {
        const float sw = static_cast<float>(swingSlider.getValue() * 0.01);
        audioEngine.mutateProject([this, sw](Project& p) {
            if (selectedTrack < static_cast<int>(p.tracks.size()))
            {
                p.tracks[static_cast<size_t>(selectedTrack)].stepPattern.swing = sw;
                commitPatternToTrackClip(p, selectedTrack);
            }
        }, false);
    };
    addAndMakeVisible(swingSlider);

    randomBtn.setColour(juce::TextButton::buttonColourId, theme::accentAmber.withAlpha(0.26f));
    randomBtn.onClick = [this] {
        std::mt19937 rng(++rngSeed);
        std::uniform_real_distribution<float> dist(0.0f, 1.0f);
        audioEngine.mutateProject([this, &rng, &dist](Project& p) {
            if (selectedTrack < static_cast<int>(p.tracks.size()))
            {
                auto& st = p.tracks[static_cast<size_t>(selectedTrack)].stepPattern.steps;
                for (auto& row : st) row.fill(0.0f);
                // Musical studio beat generator
                st[0][0] = 0.96f;
                for (int s = 1; s < 16; ++s)
                    if ((s == 8 && dist(rng) < 0.85f) || ((s == 6 || s == 10 || s == 14) && dist(rng) < 0.45f))
                        st[0][static_cast<size_t>(s)] = 0.75f + dist(rng) * 0.2f;
                st[1][4] = 0.95f; st[1][12] = 0.95f;
                if (dist(rng) < 0.5f) st[2][4] = 0.65f;
                if (dist(rng) < 0.5f) st[2][12] = 0.68f;
                for (int s = 0; s < 16; ++s)
                    if (s % 2 == 0 || dist(rng) < 0.30f)
                        st[3][static_cast<size_t>(s)] = (s % 4 == 0) ? 0.82f : (0.45f + dist(rng) * 0.3f);
                if (dist(rng) < 0.75f) st[4][14] = 0.65f;
                if (dist(rng) < 0.55f) st[6][7] = 0.52f;
                commitPatternToTrackClip(p, selectedTrack);
            }
        });
        if (onInfoStatus) onInfoStatus("Generated new Studio Drum Pattern groove");
        if (onProjectChanged) onProjectChanged();
    };
    addAndMakeVisible(randomBtn);

    clearBtn.setColour(juce::TextButton::buttonColourId, theme::accentRed.withAlpha(0.24f));
    clearBtn.onClick = [this] {
        audioEngine.mutateProject([this](Project& p) {
            if (selectedTrack < static_cast<int>(p.tracks.size()))
            {
                for (auto& row : p.tracks[static_cast<size_t>(selectedTrack)].stepPattern.steps)
                    row.fill(0.0f);
                commitPatternToTrackClip(p, selectedTrack);
            }
        });
        if (onProjectChanged) onProjectChanged();
    };
    addAndMakeVisible(clearBtn);

    applyBtn.setColour(juce::TextButton::buttonColourId, theme::accentCyan.withAlpha(0.26f));
    applyBtn.onClick = [this] {
        audioEngine.mutateProject([this](Project& p) {
            commitPatternToTrackClip(p, selectedTrack);
        });
        if (onInfoStatus) onInfoStatus("Synced Step Pattern to track MIDI clip");
        if (onProjectChanged) onProjectChanged();
    };
    addAndMakeVisible(applyBtn);
}

void StepSequencerView::commitPatternToTrackClip(Project& p, int trackIdx)
{
    if (trackIdx < 0 || trackIdx >= static_cast<int>(p.tracks.size()))
        return;
    auto& tr = p.tracks[static_cast<size_t>(trackIdx)];
    const auto notes = tr.stepPattern.toMidiNotes(4.0);
    if (tr.arrangementClips.empty())
    {
        Clip c;
        c.id = makeUniqueId("pat");
        c.name = "Pattern Groove";
        c.type = ClipType::Midi;
        c.startBeat = 0.0;
        c.lengthBeats = 16.0;
        c.loopLengthBeats = 4.0;
        c.looping = true;
        c.colour = tr.colour;
        c.notes = notes;
        tr.arrangementClips.push_back(std::move(c));
    }
    else
    {
        tr.arrangementClips[0].loopLengthBeats = 4.0;
        tr.arrangementClips[0].looping = true;
        tr.arrangementClips[0].notes = notes;
    }
}

void StepSequencerView::syncFromEngine(const Project& project, const EngineTelemetry& tel, int selectedTrackIdx)
{
    cachedProject = project;
    lastTelemetry = tel;
    selectedTrack = std::clamp(selectedTrackIdx, 0, std::max(0, static_cast<int>(project.tracks.size()) - 1));
    if (!project.tracks.empty())
    {
        const auto& pat = project.tracks[static_cast<size_t>(selectedTrack)].stepPattern;
        kitBox.setSelectedId(pat.kitIndex + 1, juce::dontSendNotification);
        if (!swingSlider.isMouseButtonDown())
            swingSlider.setValue(pat.swing * 100.0, juce::dontSendNotification);
    }
    repaint();
}

void StepSequencerView::resized()
{
    auto bar = getLocalBounds().removeFromTop(kToolbarHeight).reduced(6, 4);
    bar.removeFromLeft(156);
    kitBox.setBounds(bar.removeFromLeft(140)); bar.removeFromLeft(8);
    swingSlider.setBounds(bar.removeFromLeft(140)); bar.removeFromLeft(8);
    randomBtn.setBounds(bar.removeFromLeft(90)); bar.removeFromLeft(4);
    applyBtn.setBounds(bar.removeFromLeft(94)); bar.removeFromLeft(4);
    clearBtn.setBounds(bar.removeFromRight(62));
}

void StepSequencerView::paint(juce::Graphics& g)
{
    g.fillAll(theme::bgDarkest);

    g.setColour(theme::bgPanel);
    g.fillRect(0, 0, getWidth(), kToolbarHeight);
    g.setColour(theme::borderSubtle);
    g.fillRect(0, kToolbarHeight - 1, getWidth(), 1);
    g.setColour(theme::accentAmber);
    g.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
    g.drawText("PATTERN SEQUENCER", 8, 0, 152, kToolbarHeight, juce::Justification::centredLeft, false);

    if (selectedTrack < 0 || selectedTrack >= static_cast<int>(cachedProject.tracks.size()))
        return;

    const auto& pat = cachedProject.tracks[static_cast<size_t>(selectedTrack)].stepPattern;
    const auto& names = StepPattern::getRowNames();

    auto grid = getLocalBounds().withTrimmedTop(kToolbarHeight + 4).reduced(6, 2);
    const int rowH = std::max(16, grid.getHeight() / kNumDrumRows);
    const int cellW = std::max(18, (grid.getWidth() - kLabelWidth) / kNumStepSeqSteps);
    const int activeStep = lastTelemetry.playing ? (static_cast<int>(std::floor(lastTelemetry.playheadBeat * 4.0)) % kNumStepSeqSteps) : -1;

    static const juce::uint32 kRowCols[kNumDrumRows] = {
        0xfff59e0b, 0xffef4444, 0xfff472b6, 0xff38bdf8,
        0xff60a5fa, 0xff34d399, 0xffa78bfa, 0xfffacc15
    };

    for (int r = 0; r < kNumDrumRows; ++r)
    {
        const int y = grid.getY() + r * rowH;
        const auto rowCol = juce::Colour(kRowCols[r]);

        // Row trigger label button
        auto lbl = juce::Rectangle<int>(grid.getX(), y + 1, kLabelWidth - 6, rowH - 2);
        g.setColour(theme::bgSurface);
        g.fillRoundedRectangle(lbl.toFloat(), 3.0f);
        g.setColour(rowCol);
        g.fillRect(lbl.getX(), lbl.getY() + 2, 3, lbl.getHeight() - 4);
        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
        g.drawText(names[static_cast<size_t>(r)], lbl.withTrimmedLeft(8), juce::Justification::centredLeft, false);

        for (int s = 0; s < kNumStepSeqSteps; ++s)
        {
            const int x = grid.getX() + kLabelWidth + s * cellW;
            auto pad = juce::Rectangle<int>(x + 2, y + 2, cellW - 4, rowH - 4);
            const float vel = pat.steps[static_cast<size_t>(r)][static_cast<size_t>(s)];
            const bool altBeatGroup = ((s / 4) % 2 == 1);
            const bool isPlayStep = (s == activeStep);

            if (vel > 0.05f)
            {
                g.setColour(rowCol.withAlpha(0.35f + vel * 0.65f));
                g.fillRoundedRectangle(pad.toFloat(), 3.0f);
                g.setColour(rowCol.brighter(0.35f));
                g.drawRoundedRectangle(pad.toFloat(), 3.0f, isPlayStep ? 2.0f : 1.0f);
            }
            else
            {
                g.setColour(altBeatGroup ? theme::bgSurface : theme::bgPanel);
                g.fillRoundedRectangle(pad.toFloat(), 3.0f);
                g.setColour(isPlayStep ? theme::accentAmber : theme::borderSubtle.withAlpha(0.6f));
                g.drawRoundedRectangle(pad.toFloat(), 3.0f, isPlayStep ? 1.5f : 0.8f);
            }
        }
    }
}

void StepSequencerView::mouseDown(const juce::MouseEvent& e)
{
    auto grid = getLocalBounds().withTrimmedTop(kToolbarHeight + 4).reduced(6, 2);
    if (!grid.contains(e.getPosition()))
        return;

    const int rowH = std::max(16, grid.getHeight() / kNumDrumRows);
    const int r = (e.y - grid.getY()) / rowH;
    if (r < 0 || r >= kNumDrumRows)
        return;

    // Click row header -> audition drum sound!
    if (e.x < grid.getX() + kLabelWidth)
    {
        audioEngine.sendLiveNoteOn(selectedTrack, StepPattern::getRowMidiPitches()[static_cast<size_t>(r)], 0.92f);
        return;
    }

    const int cellW = std::max(18, (grid.getWidth() - kLabelWidth) / kNumStepSeqSteps);
    const int s = (e.x - (grid.getX() + kLabelWidth)) / cellW;
    if (s < 0 || s >= kNumStepSeqSteps)
        return;

    audioEngine.mutateProject([this, r, s, rightClick = e.mods.isPopupMenu()](Project& p) {
        if (selectedTrack >= static_cast<int>(p.tracks.size())) return;
        auto& cell = p.tracks[static_cast<size_t>(selectedTrack)].stepPattern.steps[static_cast<size_t>(r)][static_cast<size_t>(s)];
        if (rightClick)
            cell = 0.0f;
        else
            cell = (cell > 0.05f) ? 0.0f : 0.88f;
        commitPatternToTrackClip(p, selectedTrack);
    });
    if (onProjectChanged) onProjectChanged();
}

} // namespace sluga
