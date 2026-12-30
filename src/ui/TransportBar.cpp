#include "ui/TransportBar.h"
#include "ui/SlugaLookAndFeel.h"

#include <cmath>

namespace sluga
{

TransportBar::TransportBar(AudioEngine& engine) : audioEngine(engine)
{
    auto setupBtn = [this](juce::TextButton& b, const juce::Colour& onCol, const juce::String& tip) {
        b.setColour(juce::TextButton::buttonOnColourId, onCol);
        b.setTooltip(tip);
        addAndMakeVisible(b);
    };

    setupBtn(fileBtn, theme::accentCyan, "Project file actions: New, Open .sluga, Save, Import Audio, Export WAV");
    setupBtn(editBtn, theme::accentCyan, "Track & Undo/Redo actions");
    setupBtn(studioBtn, theme::accentCyan, "Audio/MIDI Device Settings, VST3 Plugin Scanner & Demo Reset");

    fileBtn.onClick = [this] { if (onFileMenu) onFileMenu(); };
    editBtn.onClick = [this] { if (onEditMenu) onEditMenu(); };
    studioBtn.onClick = [this] { if (onStudioMenu) onStudioMenu(); };

    bpmSlider.setSliderStyle(juce::Slider::LinearBar);
    bpmSlider.setRange(40.0, 240.0, 0.5);
    bpmSlider.setTextValueSuffix(" BPM");
    bpmSlider.setColour(juce::Slider::trackColourId, theme::accentAmber.withAlpha(0.32f));
    bpmSlider.setColour(juce::Slider::backgroundColourId, theme::bgDarkest);
    bpmSlider.onValueChange = [this] {
        if (updatingUi) return;
        const double val = bpmSlider.getValue();
        audioEngine.mutateProject([val](Project& p) { p.bpm = val; }, false);
        if (onProjectChanged) onProjectChanged();
    };
    addAndMakeVisible(bpmSlider);

    for (int i = 0; i < 12; ++i)
        keyRootBox.addItem(MusicTheory::getNoteName(i), i + 1);
    keyRootBox.onChange = [this] {
        if (updatingUi) return;
        const int root = keyRootBox.getSelectedId() - 1;
        audioEngine.mutateProject([root](Project& p) { p.keyRoot = std::clamp(root, 0, 11); }, false);
        if (onProjectChanged) onProjectChanged();
    };
    addAndMakeVisible(keyRootBox);

    const auto scales = MusicTheory::getAllScales();
    for (size_t i = 0; i < scales.size(); ++i)
        keyScaleBox.addItem(MusicTheory::getScaleName(scales[i]), static_cast<int>(i) + 1);
    keyScaleBox.onChange = [this] {
        if (updatingUi) return;
        const int idx = keyScaleBox.getSelectedId() - 1;
        const auto all = MusicTheory::getAllScales();
        if (idx >= 0 && idx < static_cast<int>(all.size()))
        {
            audioEngine.mutateProject([sc = all[static_cast<size_t>(idx)]](Project& p) { p.keyScale = sc; }, false);
            if (onProjectChanged) onProjectChanged();
        }
    };
    addAndMakeVisible(keyScaleBox);

    metroBtn.setClickingTogglesState(true);
    setupBtn(metroBtn, theme::accentAmber, "Toggle Metronome");
    metroBtn.onClick = [this] {
        const bool on = metroBtn.getToggleState();
        audioEngine.mutateProject([on](Project& p) { p.metronomeEnabled = on; }, false);
    };

    metroModeBtn.setClickingTogglesState(true);
    setupBtn(metroModeBtn, theme::accentCyan, "Fender Studio Pro Drum Metronome vs Precision Click");
    metroModeBtn.onClick = [this] {
        const bool drum = metroModeBtn.getToggleState();
        metroModeBtn.setButtonText(drum ? "Drum" : "Beep");
        audioEngine.mutateProject([drum](Project& p) {
            p.metronomeMode = drum ? MetronomeMode::DrumGroove : MetronomeMode::Click;
        }, false);
    };

    setupBtn(rtzBtn, theme::accentCyan, "Return to Bar 1 (Home)");
    setupBtn(playBtn, theme::accentGreen, "Play / Pause (Space)");
    setupBtn(stopBtn, theme::accentAmber, "Stop Transport");
    setupBtn(recBtn, theme::accentRed, "Record Audio onto Armed Track");
    setupBtn(loopBtn, theme::accentAmber, "Toggle Loop Cycle (L)");
    playBtn.setClickingTogglesState(true);
    recBtn.setClickingTogglesState(true);
    loopBtn.setClickingTogglesState(true);

    rtzBtn.onClick = [this] { audioEngine.returnToZero(); };
    playBtn.onClick = [this] { audioEngine.togglePlay(); };
    stopBtn.onClick = [this] { audioEngine.stop(); };
    recBtn.onClick = [this] { audioEngine.toggleRecord(); };
    loopBtn.onClick = [this] {
        const bool on = loopBtn.getToggleState();
        audioEngine.mutateProject([on](Project& p) { p.loopEnabled = on; }, false);
        if (onProjectChanged) onProjectChanged();
    };

    setupBtn(arrViewBtn, theme::accentCyan, "Arrangement Timeline View (Tab)");
    setupBtn(sessViewBtn, theme::accentAmber, "Ableton-style Session Clip Launcher (Tab)");
    setupBtn(splitViewBtn, theme::accentViolet, "Split Hybrid View: Session + Arrangement Side-by-Side");
    arrViewBtn.setClickingTogglesState(false);
    sessViewBtn.setClickingTogglesState(false);
    splitViewBtn.setClickingTogglesState(false);

    arrViewBtn.onClick = [this] { if (onViewModeChanged) onViewModeChanged(MainViewMode::Arrangement); };
    sessViewBtn.onClick = [this] { if (onViewModeChanged) onViewModeChanged(MainViewMode::Session); };
    splitViewBtn.onClick = [this] { if (onViewModeChanged) onViewModeChanged(MainViewMode::Split); };

    inspToggleBtn.setClickingTogglesState(true);
    brwsToggleBtn.setClickingTogglesState(true);
    dockToggleBtn.setClickingTogglesState(true);
    setupBtn(inspToggleBtn, theme::accentCyan, "Toggle Left Studio Pro Track Inspector & Chord Assistant");
    setupBtn(brwsToggleBtn, theme::accentCyan, "Toggle Right Smart Browser");
    setupBtn(dockToggleBtn, theme::accentCyan, "Toggle Bottom Workbench (Devices / Piano Roll / Drums / Mixer)");

    inspToggleBtn.onClick = [this] { if (onInspectorToggled) onInspectorToggled(inspToggleBtn.getToggleState()); };
    brwsToggleBtn.onClick = [this] { if (onBrowserToggled) onBrowserToggled(brwsToggleBtn.getToggleState()); };
    dockToggleBtn.onClick = [this] { if (onBottomToggled) onBottomToggled(dockToggleBtn.getToggleState()); };
}

void TransportBar::setActiveViewMode(MainViewMode mode)
{
    arrViewBtn.setToggleState(mode == MainViewMode::Arrangement, juce::dontSendNotification);
    sessViewBtn.setToggleState(mode == MainViewMode::Session, juce::dontSendNotification);
    splitViewBtn.setToggleState(mode == MainViewMode::Split, juce::dontSendNotification);
}

void TransportBar::setPanelToggles(bool showInspector, bool showBrowser, bool showBottom)
{
    inspToggleBtn.setToggleState(showInspector, juce::dontSendNotification);
    brwsToggleBtn.setToggleState(showBrowser, juce::dontSendNotification);
    dockToggleBtn.setToggleState(showBottom, juce::dontSendNotification);
}

void TransportBar::syncFromEngine(const Project& proj, const EngineTelemetry& tel)
{
    updatingUi = true;
    lastTelemetry = tel;
    cachedBpm = proj.bpm;
    cachedTimeSigNum = proj.timeSigNumerator;

    if (!bpmSlider.isMouseButtonDown())
        bpmSlider.setValue(proj.bpm, juce::dontSendNotification);
    keyRootBox.setSelectedId(proj.keyRoot + 1, juce::dontSendNotification);
    keyScaleBox.setSelectedId(static_cast<int>(proj.keyScale) + 1, juce::dontSendNotification);

    metroBtn.setToggleState(proj.metronomeEnabled, juce::dontSendNotification);
    const bool drumMode = proj.metronomeMode == MetronomeMode::DrumGroove;
    metroModeBtn.setToggleState(drumMode, juce::dontSendNotification);
    metroModeBtn.setButtonText(drumMode ? "Drum" : "Beep");

    playBtn.setToggleState(tel.playing, juce::dontSendNotification);
    recBtn.setToggleState(tel.recording, juce::dontSendNotification);
    loopBtn.setToggleState(proj.loopEnabled, juce::dontSendNotification);
    updatingUi = false;
    repaint();
}

void TransportBar::resized()
{
    auto area = getLocalBounds().reduced(6, 8);
    const int h = area.getHeight();

    brandRect = area.removeFromLeft(88);
    area.removeFromLeft(4);

    fileBtn.setBounds(area.removeFromLeft(42));
    area.removeFromLeft(2);
    editBtn.setBounds(area.removeFromLeft(42));
    area.removeFromLeft(2);
    studioBtn.setBounds(area.removeFromLeft(52));
    area.removeFromLeft(8);

    // Tempo & Global Key/Scale (Ableton Live 12 + Studio Pro)
    bpmSlider.setBounds(area.removeFromLeft(80));
    area.removeFromLeft(3);
    keyRootBox.setBounds(area.removeFromLeft(54));
    area.removeFromLeft(2);
    keyScaleBox.setBounds(area.removeFromLeft(90));
    area.removeFromLeft(4);
    metroBtn.setBounds(area.removeFromLeft(46));
    area.removeFromLeft(2);
    metroModeBtn.setBounds(area.removeFromLeft(48));
    area.removeFromLeft(6);

    // Right side first so center transport stays balanced
    cpuRect = area.removeFromRight(56);
    area.removeFromRight(4);
    meterRect = area.removeFromRight(62);
    area.removeFromRight(8);

    dockToggleBtn.setBounds(area.removeFromRight(52));
    area.removeFromRight(2);
    brwsToggleBtn.setBounds(area.removeFromRight(54));
    area.removeFromRight(2);
    inspToggleBtn.setBounds(area.removeFromRight(50));
    area.removeFromRight(8);

    splitViewBtn.setBounds(area.removeFromRight(52));
    area.removeFromRight(2);
    sessViewBtn.setBounds(area.removeFromRight(52));
    area.removeFromRight(2);
    arrViewBtn.setBounds(area.removeFromRight(48));
    area.removeFromRight(8);

    // Center Transport & LCD Timecode
    const int transportW = 28 + 52 + 52 + 46 + 52 + 18 + 104;
    auto center = area.withSizeKeepingCentre(std::min(area.getWidth(), transportW), h);
    rtzBtn.setBounds(center.removeFromLeft(28));
    center.removeFromLeft(2);
    playBtn.setBounds(center.removeFromLeft(52));
    center.removeFromLeft(2);
    stopBtn.setBounds(center.removeFromLeft(52));
    center.removeFromLeft(2);
    recBtn.setBounds(center.removeFromLeft(46));
    center.removeFromLeft(2);
    loopBtn.setBounds(center.removeFromLeft(52));
    center.removeFromLeft(6);
    timecodeRect = center;
}

void TransportBar::paint(juce::Graphics& g)
{
    g.fillAll(theme::bgPanel);
    g.setColour(theme::borderSubtle);
    g.fillRect(0, getHeight() - 1, getWidth(), 1);

    // Brand emblem: 5-bar waveform + SLUGA wordmark
    {
        auto b = brandRect.toFloat();
        const float heights[5] = { 0.36f, 0.72f, 0.92f, 0.58f, 0.34f };
        for (int i = 0; i < 5; ++i)
        {
            const float t = static_cast<float>(i) / 4.0f;
            const auto col = theme::accentAmber.interpolatedWith(theme::accentCyan, t);
            const float bh = (b.getHeight() - 6.0f) * heights[i];
            g.setColour(col);
            g.fillRoundedRectangle(b.getX() + i * 4.5f, b.getCentreY() - bh * 0.5f, 3.0f, bh, 1.2f);
        }
        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(16.0f, juce::Font::bold)));
        g.drawText("SLUGA", brandRect.withTrimmedLeft(26), juce::Justification::centredLeft, false);
    }

    // Dual LCD Timecode (Bars.Beats.Sixteenths + MM:SS)
    if (timecodeRect.getWidth() > 40)
    {
        auto r = timecodeRect.toFloat();
        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(r, 4.0f);
        g.setColour(theme::borderStrong);
        g.drawRoundedRectangle(r, 4.0f, 1.0f);

        const double beat = std::max(0.0, lastTelemetry.playheadBeat);
        const int beatsPerBar = std::max(1, cachedTimeSigNum);
        const int bar = static_cast<int>(beat / beatsPerBar) + 1;
        const int beatInBar = static_cast<int>(std::fmod(beat, beatsPerBar)) + 1;
        const int six = static_cast<int>(std::fmod(beat * 4.0, 4.0)) + 1;

        const double sec = (beat * 60.0) / std::max(40.0, cachedBpm);
        const int mins = static_cast<int>(sec / 60.0);
        const int secs = static_cast<int>(std::fmod(sec, 60.0));
        const int cs = static_cast<int>(std::fmod(sec * 100.0, 100.0));

        const auto barStr = juce::String::formatted("%03d.%d.%d", bar, beatInBar, six);
        const auto secStr = juce::String::formatted("%02d:%02d.%02d", mins, secs, cs);

        g.setColour(theme::accentCyan);
        g.setFont(juce::Font(juce::FontOptions(12.5f, juce::Font::bold)));
        g.drawText(barStr, timecodeRect.withTrimmedBottom(timecodeRect.getHeight() / 2), juce::Justification::centred, false);

        g.setColour(theme::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(10.0f)));
        g.drawText(secStr, timecodeRect.withTrimmedTop(timecodeRect.getHeight() / 2 - 1), juce::Justification::centred, false);
    }

    // Master Meter
    SlugaLookAndFeel::drawStereoMeter(g, meterRect.toFloat().reduced(0.0f, 4.0f),
                                      lastTelemetry.masterMeter.peakL,
                                      lastTelemetry.masterMeter.peakR,
                                      lastTelemetry.masterMeter.rmsL,
                                      lastTelemetry.masterMeter.rmsR,
                                      false);

    // CPU badge
    {
        auto r = cpuRect.toFloat().reduced(0.0f, 3.0f);
        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(r, 4.0f);
        g.setColour(theme::borderSubtle);
        g.drawRoundedRectangle(r, 4.0f, 1.0f);
        const int pct = std::clamp(static_cast<int>(std::round(lastTelemetry.cpuLoad * 100.0f)), 0, 99);
        g.setColour(pct > 75 ? theme::accentRed : theme::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
        g.drawText("CPU " + juce::String(pct) + "%", cpuRect, juce::Justification::centred, false);
    }
}

} // namespace sluga
