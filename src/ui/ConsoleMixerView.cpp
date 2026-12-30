#include "ui/ConsoleMixerView.h"
#include "ui/SlugaLookAndFeel.h"

namespace sluga
{

// =============================================================================
// ChannelStrip
// =============================================================================
class ConsoleMixerView::ChannelStrip : public juce::Component
{
public:
    ChannelStrip(AudioEngine& eng, int idx, const Track& t,
                 std::function<void(int)> onSel, std::function<void()> onChg)
        : engine(eng), trackIndex(idx), trackCopy(t), onSelect(std::move(onSel)), onChange(std::move(onChg))
    {
        auto initKnob = [this](juce::Slider& s, double minV, double maxV, double val, const juce::Colour& col) {
            s.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            s.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            s.setRange(minV, maxV, 0.05);
            s.setValue(val, juce::dontSendNotification);
            s.setColour(juce::Slider::rotarySliderFillColourId, col);
            addAndMakeVisible(s);
        };

        initKnob(trimKnob, -18.0, 18.0, t.trimDb, theme::accentAmber);
        initKnob(sendAKnob, -60.0, 0.0, t.sendADb, theme::accentGreen);
        initKnob(panKnob, -1.0, 1.0, t.pan, theme::accentViolet);

        trimKnob.setTooltip("Trim Gain (Fender Studio Pro 8.2): fine level offset without altering automation");
        sendAKnob.setTooltip("Send A -> Studio Verb Return");
        panKnob.setTooltip("Stereo Pan");

        trimKnob.onValueChange = [this] {
            if (updating) return;
            const float v = static_cast<float>(trimKnob.getValue());
            engine.mutateProject([this, v](Project& p) {
                if (trackIndex < static_cast<int>(p.tracks.size()))
                    p.tracks[static_cast<size_t>(trackIndex)].trimDb = v;
            }, false);
        };
        sendAKnob.onValueChange = [this] {
            if (updating) return;
            const float v = static_cast<float>(sendAKnob.getValue());
            engine.mutateProject([this, v](Project& p) {
                if (trackIndex < static_cast<int>(p.tracks.size()))
                    p.tracks[static_cast<size_t>(trackIndex)].sendADb = v;
            }, false);
        };
        panKnob.onValueChange = [this] {
            if (updating) return;
            const float v = static_cast<float>(panKnob.getValue());
            engine.mutateProject([this, v](Project& p) {
                if (trackIndex < static_cast<int>(p.tracks.size()))
                    p.tracks[static_cast<size_t>(trackIndex)].pan = v;
            }, false);
        };

        fader.setSliderStyle(juce::Slider::LinearVertical);
        fader.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        fader.setRange(-60.0, 6.0, 0.2);
        fader.setValue(t.volumeDb, juce::dontSendNotification);
        fader.setColour(juce::Slider::trackColourId, t.colour);
        fader.onValueChange = [this] {
            if (updating) return;
            const float v = static_cast<float>(fader.getValue());
            trackCopy.volumeDb = v;
            engine.mutateProject([this, v](Project& p) {
                if (trackIndex < static_cast<int>(p.tracks.size()))
                    p.tracks[static_cast<size_t>(trackIndex)].volumeDb = v;
            }, false);
            repaint();
        };
        addAndMakeVisible(fader);

        auto initBtn = [this](juce::TextButton& b, const juce::Colour& onCol, bool state) {
            b.setClickingTogglesState(true);
            b.setToggleState(state, juce::dontSendNotification);
            b.setColour(juce::TextButton::buttonOnColourId, onCol);
            addAndMakeVisible(b);
        };
        initBtn(muteBtn, theme::accentMute, t.muted);
        initBtn(soloBtn, theme::accentSolo, t.soloed);
        initBtn(armBtn, theme::accentRed, t.armed);

        muteBtn.onClick = [this] {
            engine.mutateProject([this](Project& p) {
                if (trackIndex < static_cast<int>(p.tracks.size()))
                    p.tracks[static_cast<size_t>(trackIndex)].muted = muteBtn.getToggleState();
            }, false);
            if (onChange) onChange();
        };
        soloBtn.onClick = [this] {
            engine.mutateProject([this](Project& p) {
                if (trackIndex < static_cast<int>(p.tracks.size()))
                    p.tracks[static_cast<size_t>(trackIndex)].soloed = soloBtn.getToggleState();
            }, false);
            if (onChange) onChange();
        };
        armBtn.onClick = [this] {
            engine.mutateProject([this](Project& p) {
                if (trackIndex < static_cast<int>(p.tracks.size()))
                    p.tracks[static_cast<size_t>(trackIndex)].armed = armBtn.getToggleState();
            }, false);
            if (onChange) onChange();
        };
    }

    void sync(const Track& t, const MeterSnapshot& m, bool isSel)
    {
        updating = true;
        trackCopy = t;
        meter = m;
        selected = isSel;
        if (!fader.isMouseButtonDown()) fader.setValue(t.volumeDb, juce::dontSendNotification);
        if (!trimKnob.isMouseButtonDown()) trimKnob.setValue(t.trimDb, juce::dontSendNotification);
        if (!sendAKnob.isMouseButtonDown()) sendAKnob.setValue(t.sendADb, juce::dontSendNotification);
        if (!panKnob.isMouseButtonDown()) panKnob.setValue(t.pan, juce::dontSendNotification);
        muteBtn.setToggleState(t.muted, juce::dontSendNotification);
        soloBtn.setToggleState(t.soloed, juce::dontSendNotification);
        armBtn.setToggleState(t.armed, juce::dontSendNotification);
        updating = false;
        repaint();
    }

    void mouseDown(const juce::MouseEvent&) override
    {
        engine.setSelectedTrackIndex(trackIndex);
        if (onSelect) onSelect(trackIndex);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced(5);
        area.removeFromTop(24); // track name banner

        // Top knobs row: Trim + Send A
        auto kRow1 = area.removeFromTop(34);
        trimKnob.setBounds(kRow1.removeFromLeft(kRow1.getWidth() / 2).reduced(2));
        sendAKnob.setBounds(kRow1.reduced(2));
        area.removeFromTop(10); // mini labels

        // Pan knob + M/S/R buttons
        auto midRow = area.removeFromTop(22);
        const int bw = (midRow.getWidth() - 4) / 3;
        muteBtn.setBounds(midRow.removeFromLeft(bw)); midRow.removeFromLeft(2);
        soloBtn.setBounds(midRow.removeFromLeft(bw)); midRow.removeFromLeft(2);
        armBtn.setBounds(midRow);
        area.removeFromTop(4);

        panKnob.setBounds(area.removeFromTop(28).withSizeKeepingCentre(28, 28));
        area.removeFromTop(2);

        // Bottom dB readout reserve
        auto dbArea = area.removeFromBottom(16);
        (void)dbArea;

        // Left: Fader, Right: Stereo LED Meter
        meterRect = area.removeFromRight(18).reduced(2, 4);
        fader.setBounds(area.reduced(2, 0));
    }

    void paint(juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat().reduced(1.5f);
        g.setColour(selected ? theme::bgElevated : theme::bgCard);
        g.fillRoundedRectangle(b, 5.0f);

        // Top color header bar
        g.setColour(trackCopy.colour);
        g.fillRoundedRectangle(b.getX(), b.getY(), b.getWidth(), 4.0f, 2.0f);

        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
        g.drawText(trackCopy.name, 6, 7, getWidth() - 12, 16, juce::Justification::centred, true);

        g.setColour(theme::textMuted);
        g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
        g.drawText("TRIM", 5, 61, (getWidth() - 10) / 2, 11, juce::Justification::centred, false);
        g.drawText("VERB", 5 + (getWidth() - 10) / 2, 61, (getWidth() - 10) / 2, 11, juce::Justification::centred, false);

        SlugaLookAndFeel::drawStereoMeter(g, meterRect.toFloat(), meter.peakL, meter.peakR, meter.rmsL, meter.rmsR, true);

        g.setColour(theme::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
        g.drawText(juce::String(trackCopy.volumeDb, 1) + " dB", 4, getHeight() - 19, getWidth() - 8, 14, juce::Justification::centred, false);

        g.setColour(selected ? trackCopy.colour : theme::borderSubtle);
        g.drawRoundedRectangle(b, 5.0f, selected ? 1.4f : 1.0f);
    }

private:
    AudioEngine& engine;
    int trackIndex = 0;
    Track trackCopy;
    MeterSnapshot meter;
    bool selected = false;
    bool updating = false;
    std::function<void(int)> onSelect;
    std::function<void()> onChange;

    juce::Slider trimKnob, sendAKnob, panKnob, fader;
    juce::TextButton muteBtn { "M" }, soloBtn { "S" }, armBtn { "R" };
    juce::Rectangle<int> meterRect;
};

// =============================================================================
// MasterStrip (Returns A/B + Fender Dim Solo + Master Brickwall Limiter + Export)
// =============================================================================
class ConsoleMixerView::MasterStrip : public juce::Component
{
public:
    MasterStrip(AudioEngine& eng, std::function<void()> onExp)
        : engine(eng), onExport(std::move(onExp))
    {
        auto initKnob = [this](juce::Slider& s, const juce::Colour& col) {
            s.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            s.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            s.setRange(-48.0, 6.0, 0.5);
            s.setColour(juce::Slider::rotarySliderFillColourId, col);
            addAndMakeVisible(s);
        };
        initKnob(retAKnob, theme::accentGreen);
        initKnob(retBKnob, theme::accentCyan);
        retAKnob.onValueChange = [this] {
            if (updating) return;
            const float v = static_cast<float>(retAKnob.getValue());
            engine.mutateProject([v](Project& p) { p.returnAVerbDb = v; }, false);
        };
        retBKnob.onValueChange = [this] {
            if (updating) return;
            const float v = static_cast<float>(retBKnob.getValue());
            engine.mutateProject([v](Project& p) { p.returnBDelayDb = v; }, false);
        };

        dimSoloBtn.setClickingTogglesState(true);
        dimSoloBtn.setColour(juce::TextButton::buttonOnColourId, theme::accentAmber);
        dimSoloBtn.setTooltip("Fender Studio Pro 8.2 Dim Solo: dims other tracks by -12 dB instead of hard muting");
        dimSoloBtn.onClick = [this] {
            const bool on = dimSoloBtn.getToggleState();
            engine.mutateProject([on](Project& p) { p.dimSoloEnabled = on; }, false);
        };
        addAndMakeVisible(dimSoloBtn);

        limiterBtn.setClickingTogglesState(true);
        limiterBtn.setColour(juce::TextButton::buttonOnColourId, theme::accentGreen);
        limiterBtn.onClick = [this] {
            const bool on = limiterBtn.getToggleState();
            engine.mutateProject([on](Project& p) { p.masterLimiterEnabled = on; }, false);
        };
        addAndMakeVisible(limiterBtn);

        exportBtn.setColour(juce::TextButton::buttonColourId, theme::accentCyan.withAlpha(0.28f));
        exportBtn.onClick = [this] { if (onExport) onExport(); };
        addAndMakeVisible(exportBtn);

        masterFader.setSliderStyle(juce::Slider::LinearVertical);
        masterFader.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        masterFader.setRange(-60.0, 6.0, 0.2);
        masterFader.setColour(juce::Slider::trackColourId, theme::accentAmber);
        masterFader.onValueChange = [this] {
            if (updating) return;
            const float v = static_cast<float>(masterFader.getValue());
            masterDb = v;
            engine.mutateProject([v](Project& p) { p.masterVolumeDb = v; }, false);
            repaint();
        };
        addAndMakeVisible(masterFader);
    }

    void sync(const Project& p, const EngineTelemetry& tel)
    {
        updating = true;
        masterDb = p.masterVolumeDb;
        telemetry = tel;
        if (!masterFader.isMouseButtonDown()) masterFader.setValue(p.masterVolumeDb, juce::dontSendNotification);
        if (!retAKnob.isMouseButtonDown()) retAKnob.setValue(p.returnAVerbDb, juce::dontSendNotification);
        if (!retBKnob.isMouseButtonDown()) retBKnob.setValue(p.returnBDelayDb, juce::dontSendNotification);
        dimSoloBtn.setToggleState(p.dimSoloEnabled, juce::dontSendNotification);
        limiterBtn.setToggleState(p.masterLimiterEnabled, juce::dontSendNotification);
        updating = false;
        repaint();
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced(6);
        area.removeFromTop(22);

        auto retRow = area.removeFromTop(32);
        retAKnob.setBounds(retRow.removeFromLeft(retRow.getWidth() / 2).reduced(2));
        retBKnob.setBounds(retRow.reduced(2));
        area.removeFromTop(10);

        auto togRow = area.removeFromTop(22);
        dimSoloBtn.setBounds(togRow.removeFromLeft(togRow.getWidth() / 2 - 2));
        togRow.removeFromLeft(4);
        limiterBtn.setBounds(togRow);
        area.removeFromTop(4);

        exportBtn.setBounds(area.removeFromBottom(22));
        area.removeFromBottom(16); // master dB readout

        meterRect = area.removeFromRight(28).reduced(2, 4);
        masterFader.setBounds(area.reduced(8, 0));
    }

    void paint(juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat().reduced(1.5f);
        g.setColour(theme::bgSurface);
        g.fillRoundedRectangle(b, 5.0f);
        g.setColour(theme::accentAmber);
        g.fillRoundedRectangle(b.getX(), b.getY(), b.getWidth(), 4.0f, 2.0f);

        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
        g.drawText("MASTER BUS", 6, 7, getWidth() - 12, 16, juce::Justification::centred, false);

        g.setColour(theme::textMuted);
        g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
        g.drawText("RET A", 6, 59, (getWidth() - 12) / 2, 11, juce::Justification::centred, false);
        g.drawText("RET B", 6 + (getWidth() - 12) / 2, 59, (getWidth() - 12) / 2, 11, juce::Justification::centred, false);

        SlugaLookAndFeel::drawStereoMeter(g, meterRect.toFloat(),
                                          telemetry.masterMeter.peakL, telemetry.masterMeter.peakR,
                                          telemetry.masterMeter.rmsL, telemetry.masterMeter.rmsR, true);

        g.setColour(theme::accentAmber);
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        const juce::String grTxt = telemetry.limiterGrDb > 0.1f
            ? ("  GR -" + juce::String(telemetry.limiterGrDb, 1))
            : "";
        g.drawText(juce::String(masterDb, 1) + " dB" + grTxt, 4, getHeight() - 42, getWidth() - 8, 14, juce::Justification::centred, false);

        g.setColour(theme::borderStrong);
        g.drawRoundedRectangle(b, 5.0f, 1.2f);
    }

private:
    AudioEngine& engine;
    std::function<void()> onExport;
    EngineTelemetry telemetry;
    float masterDb = -1.0f;
    bool updating = false;

    juce::Slider retAKnob, retBKnob, masterFader;
    juce::TextButton dimSoloBtn { "DIM SOLO" };
    juce::TextButton limiterBtn { "LIMIT" };
    juce::TextButton exportBtn { "Export WAV" };
    juce::Rectangle<int> meterRect;
};

// =============================================================================
// ConsoleMixerView
// =============================================================================
ConsoleMixerView::ConsoleMixerView(AudioEngine& engine) : audioEngine(engine)
{
    viewport.setViewedComponent(&stripsContainer, false);
    viewport.setScrollBarsShown(false, true);
    addAndMakeVisible(viewport);

    masterStrip = std::make_unique<MasterStrip>(audioEngine, [this] {
        if (onExportWavRequested) onExportWavRequested();
    });
    addAndMakeVisible(*masterStrip);
}

ConsoleMixerView::~ConsoleMixerView() = default;

void ConsoleMixerView::syncFromEngine(const Project& project, const EngineTelemetry& tel, int selectedTrackIdx)
{
    cachedProject = project;
    lastTelemetry = tel;
    selectedTrack = std::clamp(selectedTrackIdx, 0, std::max(0, static_cast<int>(project.tracks.size()) - 1));
    rebuildStripsIfNeeded();

    for (size_t i = 0; i < strips.size() && i < project.tracks.size(); ++i)
    {
        MeterSnapshot ms;
        if (i < tel.trackMeters.size())
            ms = tel.trackMeters[i];
        strips[i]->sync(project.tracks[i], ms, static_cast<int>(i) == selectedTrack);
    }
    if (masterStrip)
        masterStrip->sync(project, tel);
}

void ConsoleMixerView::rebuildStripsIfNeeded()
{
    juce::String sig;
    for (const auto& t : cachedProject.tracks)
        sig += t.id + ";";
    if (sig == lastStripSignature)
        return;

    lastStripSignature = sig;
    strips.clear();
    for (size_t i = 0; i < cachedProject.tracks.size(); ++i)
    {
        auto s = std::make_unique<ChannelStrip>(audioEngine, static_cast<int>(i), cachedProject.tracks[i],
                                                onTrackSelected, onProjectChanged);
        stripsContainer.addAndMakeVisible(*s);
        strips.push_back(std::move(s));
    }
    resized();
}

void ConsoleMixerView::resized()
{
    auto area = getLocalBounds().reduced(4);
    if (masterStrip)
    {
        masterStrip->setBounds(area.removeFromRight(154));
        area.removeFromRight(4);
    }
    viewport.setBounds(area);

    const int stripW = 104;
    const int stripH = std::max(150, area.getHeight() - 4);
    int x = 2;
    for (auto& s : strips)
    {
        s->setBounds(x, 2, stripW, stripH);
        x += stripW + 4;
    }
    stripsContainer.setSize(std::max(area.getWidth(), x + 6), stripH + 4);
}

void ConsoleMixerView::paint(juce::Graphics& g)
{
    g.fillAll(theme::bgDarkest);
}

} // namespace sluga
