#include "ui/WarpEditor.h"
#include "ui/SlugaLookAndFeel.h"

#include <algorithm>
#include <cmath>

namespace sluga
{

namespace
{
juce::String warpModeShortName(WarpMode m)
{
    switch (m)
    {
        case WarpMode::Beats:      return "Beats";
        case WarpMode::Tones:      return "Tones";
        case WarpMode::Texture:    return "Texture";
        case WarpMode::RePitch:    return "Re-Pitch";
        case WarpMode::Complex:    return "Complex";
        case WarpMode::ComplexPro: return "Complex Pro";
        case WarpMode::Auto:       return "Auto";
    }
    return "Complex";
}
} // namespace

WarpEditor::WarpEditor(AudioEngine& engine) : audioEngine(engine)
{
    setWantsKeyboardFocus(true);

    // -------------------------------------------------------------------------
    // Left Sidebar Controls
    // -------------------------------------------------------------------------
    warpToggleBtn.setClickingTogglesState(true);
    warpToggleBtn.setColour(juce::TextButton::buttonOnColourId, theme::accentAmber);
    warpToggleBtn.onClick = [this] {
        if (updatingUi) return;
        const bool on = warpToggleBtn.getToggleState();
        mutateTargetClip([on](Clip& c, Track&, Project&) { c.warpEnabled = on; }, true,
                         on ? "Warp enabled on audio clip" : "Warp bypassed (raw unstretched playback)");
    };
    addAndMakeVisible(warpToggleBtn);

    tempoModeBox.addItem("Don't Follow", 1);
    tempoModeBox.addItem("Follow", 2);
    tempoModeBox.addItem("Timestretch", 3);
    tempoModeBox.onChange = [this] {
        if (updatingUi) return;
        const int id = tempoModeBox.getSelectedId();
        if (id < 1 || id > 3) return;
        const auto tm = static_cast<TrackTempoMode>(id - 1);
        mutateTargetClip([tm](Clip&, Track& t, Project&) { t.tempoMode = tm; }, true,
                         "Track Tempo Mode updated");
    };
    addAndMakeVisible(tempoModeBox);

    warpModeBox.addItem("Auto", 1);
    warpModeBox.addItem("Beats", 2);
    warpModeBox.addItem("Tones", 3);
    warpModeBox.addItem("Texture", 4);
    warpModeBox.addItem("Re-Pitch", 5);
    warpModeBox.addItem("Complex", 6);
    warpModeBox.addItem("Complex Pro", 7);
    warpModeBox.onChange = [this] {
        if (updatingUi) return;
        WarpMode chosen = WarpMode::Auto;
        switch (warpModeBox.getSelectedId())
        {
            case 1: chosen = WarpMode::Auto; break;
            case 2: chosen = WarpMode::Beats; break;
            case 3: chosen = WarpMode::Tones; break;
            case 4: chosen = WarpMode::Texture; break;
            case 5: chosen = WarpMode::RePitch; break;
            case 6: chosen = WarpMode::Complex; break;
            case 7: chosen = WarpMode::ComplexPro; break;
            default: return;
        }
        mutateTargetClip([chosen](Clip& c, Track&, Project&) { c.warpParams.mode = chosen; }, true,
                         "Warp mode set to " + warpModeShortName(chosen));
    };
    addAndMakeVisible(warpModeBox);

    auto initCompactSlider = [this](juce::Slider& s, double minV, double maxV, double step,
                                    const juce::String& suffix, const juce::Colour& col, int textW = 46)
    {
        s.setSliderStyle(juce::Slider::LinearHorizontal);
        s.setTextBoxStyle(juce::Slider::TextBoxRight, false, textW, 18);
        s.setRange(minV, maxV, step);
        s.setTextValueSuffix(suffix);
        s.setColour(juce::Slider::trackColourId, col);
        addAndMakeVisible(s);
    };

    initCompactSlider(pitchSemiSlider, -24.0, 24.0, 1.0, " st", theme::accentAmber, 42);
    initCompactSlider(pitchCentsSlider, -100.0, 100.0, 1.0, " ct", theme::accentCyan, 44);
    pitchSemiSlider.onValueChange = [this] { if (!updatingUi) pushRealtimeScalarParams(); };
    pitchCentsSlider.onValueChange = [this] { if (!updatingUi) pushRealtimeScalarParams(); };

    // Beats parameters
    beatsPreserveBox.addItem("Transients", 1);
    beatsPreserveBox.addItem("1/4", 2);
    beatsPreserveBox.addItem("1/8", 3);
    beatsPreserveBox.addItem("1/16", 4);
    beatsPreserveBox.addItem("1/32", 5);
    beatsPreserveBox.onChange = [this] { if (!updatingUi) pushRealtimeScalarParams(); };
    addChildComponent(beatsPreserveBox);

    beatsLoopBox.addItem("Off", 1);
    beatsLoopBox.addItem("Forward", 2);
    beatsLoopBox.addItem("Back-Forth", 3);
    beatsLoopBox.onChange = [this] { if (!updatingUi) pushRealtimeScalarParams(); };
    addChildComponent(beatsLoopBox);

    initCompactSlider(beatsEnvSlider, 0.0, 100.0, 1.0, "", theme::accentAmber, 34);
    beatsEnvSlider.setVisible(false);
    beatsEnvSlider.onValueChange = [this] { if (!updatingUi) pushRealtimeScalarParams(); };

    // Tones parameter
    initCompactSlider(tonesGrainSlider, 12.0, 100.0, 1.0, " ms", theme::accentViolet, 48);
    tonesGrainSlider.setVisible(false);
    tonesGrainSlider.onValueChange = [this] { if (!updatingUi) pushRealtimeScalarParams(); };

    // Texture parameters
    initCompactSlider(textureGrainSlider, 15.0, 260.0, 1.0, " ms", theme::accentGreen, 46);
    initCompactSlider(textureFluxSlider, 0.0, 100.0, 1.0, " %", theme::accentCyan, 42);
    textureGrainSlider.setVisible(false);
    textureFluxSlider.setVisible(false);
    textureGrainSlider.onValueChange = [this] { if (!updatingUi) pushRealtimeScalarParams(); };
    textureFluxSlider.onValueChange = [this] { if (!updatingUi) pushRealtimeScalarParams(); };

    // Complex Pro parameters
    initCompactSlider(proFormantsSlider, 0.0, 100.0, 1.0, " %", theme::accentCyan, 44);
    initCompactSlider(proEnvelopeSlider, 0.0, 256.0, 1.0, "", theme::accentAmber, 38);
    proFormantsSlider.setVisible(false);
    proEnvelopeSlider.setVisible(false);
    proFormantsSlider.onValueChange = [this] { if (!updatingUi) pushRealtimeScalarParams(); };
    proEnvelopeSlider.onValueChange = [this] { if (!updatingUi) pushRealtimeScalarParams(); };

    modeInfoLabel.setColour(juce::Label::textColourId, theme::textSecondary);
    modeInfoLabel.setFont(juce::Font(juce::FontOptions(10.5f)));
    modeInfoLabel.setJustificationType(juce::Justification::centredLeft);
    addChildComponent(modeInfoLabel);

    // Auto-Warp & Transient Sensitivity
    autoWarpBtn.setColour(juce::TextButton::buttonColourId, theme::accentAmber.withAlpha(0.28f));
    autoWarpBtn.onClick = [this] { actionAutoWarp(1.0); };
    addAndMakeVisible(autoWarpBtn);

    halfTempoBtn.onClick = [this] { actionAutoWarp(0.5); };
    doubleTempoBtn.onClick = [this] { actionAutoWarp(2.0); };
    addAndMakeVisible(halfTempoBtn);
    addAndMakeVisible(doubleTempoBtn);

    initCompactSlider(sensitivitySlider, 0.0, 100.0, 1.0, "%", theme::accentCyan, 38);
    sensitivitySlider.onDragEnd = [this] { if (!updatingUi) runTransientReanalysis(); };
    sensitivitySlider.onValueChange = [this] {
        if (updatingUi) return;
        // Re-analyze immediately when clicked/adjusted via mouse wheel or textbox
        if (!sensitivitySlider.isMouseButtonDown())
            runTransientReanalysis();
    };

    // Audio Quantize & Multi-track Drum Group
    quantGridBox.addItem("1/4", 1);
    quantGridBox.addItem("1/4T", 2);
    quantGridBox.addItem("1/8", 3);
    quantGridBox.addItem("1/8T", 4);
    quantGridBox.addItem("1/16", 5);
    quantGridBox.addItem("1/16T", 6);
    quantGridBox.addItem("1/32", 7);
    quantGridBox.addItem("1/32T", 8);
    quantGridBox.setSelectedId(5, juce::dontSendNotification);
    quantGridBox.onChange = [this] { repaint(); };
    addAndMakeVisible(quantGridBox);

    initCompactSlider(quantStrengthSlider, 0.0, 100.0, 1.0, "%", theme::accentCyan, 36);
    initCompactSlider(quantSwingSlider, 0.0, 100.0, 1.0, "%", theme::accentAmber, 36);
    quantStrengthSlider.setValue(100.0, juce::dontSendNotification);
    quantSwingSlider.setValue(0.0, juce::dontSendNotification);

    quantizeBtn.setColour(juce::TextButton::buttonColourId, theme::accentCyan.withAlpha(0.28f));
    quantizeBtn.onClick = [this] { actionQuantize(); };
    addAndMakeVisible(quantizeBtn);

    drumGroupBox.addItem("Group: Off", 1);
    drumGroupBox.addItem("Drum Grp 1", 2);
    drumGroupBox.addItem("Drum Grp 2", 3);
    drumGroupBox.addItem("Drum Grp 3", 4);
    drumGroupBox.setSelectedId(1, juce::dontSendNotification);
    drumGroupBox.onChange = [this] {
        if (updatingUi) return;
        const int gid = std::max(0, drumGroupBox.getSelectedId() - 1);
        mutateTargetClip([gid](Clip&, Track& t, Project&) { t.warpGroupId = gid; }, true,
                         gid > 0 ? ("Track linked to phase-locked Drum Group " + juce::String(gid))
                                 : "Track unlinked from Drum Group");
    };
    addAndMakeVisible(drumGroupBox);

    // -------------------------------------------------------------------------
    // Top Waveform Toolbar Commands
    // -------------------------------------------------------------------------
    auto initCmdBtn = [this](juce::TextButton& b, std::function<void()> fn) {
        b.onClick = std::move(fn);
        addAndMakeVisible(b);
    };
    initCmdBtn(cmdWarpFromHereBtn, [this] { actionWarpFromHere(); });
    initCmdBtn(cmdSet111Btn,       [this] { actionSet111Here(); });
    initCmdBtn(cmdHalveBpmBtn,     [this] { actionHalveBpm(); });
    initCmdBtn(cmdDoubleBpmBtn,    [this] { actionDoubleBpm(); });
    initCmdBtn(cmdResetWarpBtn,    [this] { actionResetWarp(); });
    initCmdBtn(undoWarpBtn,        [this] { actionUndoWarp(); });
    initCmdBtn(redoWarpBtn,        [this] { actionRedoWarp(); });
    initCmdBtn(zoomOutBtn,         [this] { pixelsPerBeat = std::clamp(pixelsPerBeat * 0.78, 24.0, 420.0); repaint(); });
    initCmdBtn(zoomInBtn,          [this] { pixelsPerBeat = std::clamp(pixelsPerBeat * 1.28, 24.0, 420.0); repaint(); });

    lockBoundsBtn.setClickingTogglesState(true);
    lockBoundsBtn.setColour(juce::TextButton::buttonOnColourId, theme::accentAmber);
    lockBoundsBtn.onClick = [this] {
        if (updatingUi) return;
        const bool locked = lockBoundsBtn.getToggleState();
        mutateTargetClip([locked](Clip& c, Track&, Project&) { c.warpMap.setBoundsLocked(locked, true); }, false,
                         locked ? "Clip start/end warp markers locked" : "Clip start/end warp markers unlocked");
    };
    addAndMakeVisible(lockBoundsBtn);

    snapToggleBtn.setClickingTogglesState(true);
    snapToggleBtn.setToggleState(true, juce::dontSendNotification);
    snapToggleBtn.setColour(juce::TextButton::buttonOnColourId, theme::accentCyan);
    snapToggleBtn.onClick = [this] { repaint(); };
    addAndMakeVisible(snapToggleBtn);

    findAudioClipBtn.setColour(juce::TextButton::buttonColourId, theme::accentAmber.withAlpha(0.26f));
    findAudioClipBtn.onClick = [this] {
        if (selectFirstAudioClipInProject() && onInfoStatus)
            onInfoStatus("Loaded audio clip into Warp Editor");
    };
    addChildComponent(findAudioClipBtn);
}

void WarpEditor::setTargetClip(ClipSelection selection)
{
    target = selection;
    selectedMarkerIndex = -1;
    hoveredMarkerIndex = -1;
    hoveredTransientIndex = -1;
    scrollBeats = 0.0;
    refreshControlsFromClip();
    repaint();
}

bool WarpEditor::selectFirstAudioClipInProject()
{
    const auto p = audioEngine.getProjectCopy();
    cachedProject = p;
    for (size_t ti = 0; ti < p.tracks.size(); ++ti)
    {
        for (size_t ci = 0; ci < p.tracks[ti].arrangementClips.size(); ++ci)
        {
            if (p.tracks[ti].arrangementClips[ci].type == ClipType::Audio
                && p.tracks[ti].arrangementClips[ci].audio.isValid())
            {
                setTargetClip({ static_cast<int>(ti), false, static_cast<int>(ci) });
                return true;
            }
        }
        for (int s = 0; s < kNumSessionScenes; ++s)
        {
            if (p.tracks[ti].sessionClips[static_cast<size_t>(s)].has_value()
                && p.tracks[ti].sessionClips[static_cast<size_t>(s)]->type == ClipType::Audio
                && p.tracks[ti].sessionClips[static_cast<size_t>(s)]->audio.isValid())
            {
                setTargetClip({ static_cast<int>(ti), true, s });
                return true;
            }
        }
    }
    return false;
}

const Clip* WarpEditor::findTargetClip(const Project& p, const Track** outTrack) const
{
    if (target.trackIndex < 0 || target.trackIndex >= static_cast<int>(p.tracks.size()))
        return nullptr;
    const auto& tr = p.tracks[static_cast<size_t>(target.trackIndex)];
    if (outTrack != nullptr)
        *outTrack = &tr;

    if (target.isSession)
    {
        if (target.clipIndex >= 0 && target.clipIndex < kNumSessionScenes
            && tr.sessionClips[static_cast<size_t>(target.clipIndex)].has_value())
        {
            const auto& c = *tr.sessionClips[static_cast<size_t>(target.clipIndex)];
            return (c.type == ClipType::Audio) ? &c : nullptr;
        }
        return nullptr;
    }

    if (target.clipIndex >= 0 && target.clipIndex < static_cast<int>(tr.arrangementClips.size()))
    {
        const auto& c = tr.arrangementClips[static_cast<size_t>(target.clipIndex)];
        return (c.type == ClipType::Audio) ? &c : nullptr;
    }
    return nullptr;
}

Clip* WarpEditor::findTargetClipMutable(Project& p, Track** outTrack) const
{
    if (target.trackIndex < 0 || target.trackIndex >= static_cast<int>(p.tracks.size()))
        return nullptr;
    auto& tr = p.tracks[static_cast<size_t>(target.trackIndex)];
    if (outTrack != nullptr)
        *outTrack = &tr;

    if (target.isSession)
    {
        if (target.clipIndex >= 0 && target.clipIndex < kNumSessionScenes
            && tr.sessionClips[static_cast<size_t>(target.clipIndex)].has_value())
        {
            auto& c = *tr.sessionClips[static_cast<size_t>(target.clipIndex)];
            return (c.type == ClipType::Audio) ? &c : nullptr;
        }
        return nullptr;
    }

    if (target.clipIndex >= 0 && target.clipIndex < static_cast<int>(tr.arrangementClips.size()))
    {
        auto& c = tr.arrangementClips[static_cast<size_t>(target.clipIndex)];
        return (c.type == ClipType::Audio) ? &c : nullptr;
    }
    return nullptr;
}

void WarpEditor::syncFromEngine(const Project& project, const EngineTelemetry& tel)
{
    cachedProject = project;
    lastTelemetry = tel;
    if (findTargetClip(cachedProject) == nullptr)
        selectFirstAudioClipInProject();
    refreshControlsFromClip();
    repaint();
}

void WarpEditor::updateModeSpecificControlVisibility(WarpMode eff)
{
    const bool isBeats = (eff == WarpMode::Beats);
    const bool isTones = (eff == WarpMode::Tones);
    const bool isTexture = (eff == WarpMode::Texture);
    const bool isPro = (eff == WarpMode::ComplexPro);
    const bool showInfo = (!isBeats && !isTones && !isTexture && !isPro);

    beatsPreserveBox.setVisible(isBeats);
    beatsLoopBox.setVisible(isBeats);
    beatsEnvSlider.setVisible(isBeats);

    tonesGrainSlider.setVisible(isTones);

    textureGrainSlider.setVisible(isTexture);
    textureFluxSlider.setVisible(isTexture);

    proFormantsSlider.setVisible(isPro);
    proEnvelopeSlider.setVisible(isPro);

    modeInfoLabel.setVisible(showInfo);
    if (eff == WarpMode::RePitch)
        modeInfoLabel.setText("Windowed-sinc tape varispeed (pitch tracks speed)", juce::dontSendNotification);
    else if (eff == WarpMode::Complex)
        modeInfoLabel.setText("Rubber Band R3 polyphonic spectral (multi-res STFT)", juce::dontSendNotification);

    const bool pitchEnabled = (eff != WarpMode::RePitch);
    pitchSemiSlider.setEnabled(pitchEnabled);
    pitchCentsSlider.setEnabled(pitchEnabled);
}

void WarpEditor::refreshControlsFromClip()
{
    updatingUi = true;

    const Track* tr = nullptr;
    const Clip* clip = findTargetClip(cachedProject, &tr);
    const bool hasClip = (clip != nullptr && tr != nullptr && clip->audio.isValid());

    findAudioClipBtn.setVisible(!hasClip);
    warpToggleBtn.setEnabled(hasClip);
    tempoModeBox.setEnabled(hasClip);
    warpModeBox.setEnabled(hasClip);
    autoWarpBtn.setEnabled(hasClip);
    halfTempoBtn.setEnabled(hasClip);
    doubleTempoBtn.setEnabled(hasClip);
    sensitivitySlider.setEnabled(hasClip);
    quantGridBox.setEnabled(hasClip);
    quantStrengthSlider.setEnabled(hasClip);
    quantSwingSlider.setEnabled(hasClip);
    quantizeBtn.setEnabled(hasClip);
    drumGroupBox.setEnabled(hasClip);
    cmdWarpFromHereBtn.setEnabled(hasClip);
    cmdSet111Btn.setEnabled(hasClip);
    cmdHalveBpmBtn.setEnabled(hasClip);
    cmdDoubleBpmBtn.setEnabled(hasClip);
    cmdResetWarpBtn.setEnabled(hasClip);
    lockBoundsBtn.setEnabled(hasClip);
    undoWarpBtn.setEnabled(hasClip && clip->warpMap.canUndo());
    redoWarpBtn.setEnabled(hasClip && clip->warpMap.canRedo());

    if (hasClip)
    {
        warpToggleBtn.setToggleState(clip->warpEnabled, juce::dontSendNotification);
        tempoModeBox.setSelectedId(static_cast<int>(tr->tempoMode) + 1, juce::dontSendNotification);
        drumGroupBox.setSelectedId(std::clamp(tr->warpGroupId, 0, 3) + 1, juce::dontSendNotification);

        // Update "Auto (...)" label to display suggested mode clearly
        warpModeBox.changeItemText(1, "Auto (" + warpModeShortName(clip->warpParams.resolvedAutoMode) + ")");
        int modeId = 1;
        switch (clip->warpParams.mode)
        {
            case WarpMode::Auto:       modeId = 1; break;
            case WarpMode::Beats:      modeId = 2; break;
            case WarpMode::Tones:      modeId = 3; break;
            case WarpMode::Texture:    modeId = 4; break;
            case WarpMode::RePitch:    modeId = 5; break;
            case WarpMode::Complex:    modeId = 6; break;
            case WarpMode::ComplexPro: modeId = 7; break;
        }
        warpModeBox.setSelectedId(modeId, juce::dontSendNotification);

        if (!pitchSemiSlider.isMouseButtonDown())
            pitchSemiSlider.setValue(clip->warpParams.pitchSemitones, juce::dontSendNotification);
        if (!pitchCentsSlider.isMouseButtonDown())
            pitchCentsSlider.setValue(clip->warpParams.pitchCents, juce::dontSendNotification);

        beatsPreserveBox.setSelectedId(static_cast<int>(clip->warpParams.beatsPreserve) + 1, juce::dontSendNotification);
        beatsLoopBox.setSelectedId(static_cast<int>(clip->warpParams.beatsLoopMode) + 1, juce::dontSendNotification);
        if (!beatsEnvSlider.isMouseButtonDown())
            beatsEnvSlider.setValue(clip->warpParams.beatsEnvelope, juce::dontSendNotification);
        if (!tonesGrainSlider.isMouseButtonDown())
            tonesGrainSlider.setValue(clip->warpParams.tonesGrainSizeMs, juce::dontSendNotification);
        if (!textureGrainSlider.isMouseButtonDown())
            textureGrainSlider.setValue(clip->warpParams.textureGrainSizeMs, juce::dontSendNotification);
        if (!textureFluxSlider.isMouseButtonDown())
            textureFluxSlider.setValue(clip->warpParams.textureFluctuation, juce::dontSendNotification);
        if (!proFormantsSlider.isMouseButtonDown())
            proFormantsSlider.setValue(clip->warpParams.formantsPercent, juce::dontSendNotification);
        if (!proEnvelopeSlider.isMouseButtonDown())
            proEnvelopeSlider.setValue(clip->warpParams.formantEnvelope, juce::dontSendNotification);
        if (!sensitivitySlider.isMouseButtonDown())
            sensitivitySlider.setValue(clip->warpParams.transientSensitivity, juce::dontSendNotification);

        lockBoundsBtn.setToggleState(clip->warpMap.areBoundsLocked(), juce::dontSendNotification);
        updateModeSpecificControlVisibility(clip->warpParams.getEffectiveMode());
    }
    else
    {
        updateModeSpecificControlVisibility(WarpMode::Complex);
    }

    updatingUi = false;
}

void WarpEditor::pushRealtimeScalarParams()
{
    const Clip* clip = findTargetClip(cachedProject);
    if (clip == nullptr)
        return;

    WarpParameters wp = clip->warpParams;
    wp.pitchSemitones = pitchSemiSlider.getValue();
    wp.pitchCents = pitchCentsSlider.getValue();
    if (beatsPreserveBox.getSelectedId() >= 1)
        wp.beatsPreserve = static_cast<BeatsPreserve>(beatsPreserveBox.getSelectedId() - 1);
    if (beatsLoopBox.getSelectedId() >= 1)
        wp.beatsLoopMode = static_cast<BeatsLoopMode>(beatsLoopBox.getSelectedId() - 1);
    wp.beatsEnvelope = static_cast<float>(beatsEnvSlider.getValue());
    wp.tonesGrainSizeMs = static_cast<float>(tonesGrainSlider.getValue());
    wp.textureGrainSizeMs = static_cast<float>(textureGrainSlider.getValue());
    wp.textureFluctuation = static_cast<float>(textureFluxSlider.getValue());
    wp.formantsPercent = static_cast<float>(proFormantsSlider.getValue());
    wp.formantEnvelope = static_cast<float>(proEnvelopeSlider.getValue());

    audioEngine.updateClipWarpParametersRealtime(target.trackIndex, target.isSession, target.clipIndex, wp, clip->sourceBpm);
    if (onProjectChanged)
        onProjectChanged();
}

void WarpEditor::mutateTargetClip(const std::function<void(Clip&, Track&, Project&)>& fn,
                                  bool pushProjectUndo,
                                  const juce::String& statusMsg)
{
    audioEngine.mutateProject([this, &fn](Project& p) {
        Track* tr = nullptr;
        Clip* clip = findTargetClipMutable(p, &tr);
        if (clip != nullptr && tr != nullptr)
            fn(*clip, *tr, p);
    }, pushProjectUndo);

    cachedProject = audioEngine.getProjectCopy();
    refreshControlsFromClip();
    if (statusMsg.isNotEmpty() && onInfoStatus)
        onInfoStatus(statusMsg);
    if (onProjectChanged)
        onProjectChanged();
    repaint();
}

void WarpEditor::runTransientReanalysis()
{
    const float sens = static_cast<float>(sensitivitySlider.getValue());
    mutateTargetClip([sens](Clip& c, Track&, Project&) {
        c.warpParams.transientSensitivity = sens;
        if (c.audio.isValid())
        {
            TransientAnalyzerConfig cfg;
            cfg.sensitivity = sens;
            c.analysisSummary = TransientAnalyzer::analyze(*c.audio.buffer, c.audio.sampleRate, cfg);
            c.warpParams.resolvedAutoMode = c.analysisSummary.suggestedMode;
        }
    }, false, "Re-analyzed transients (Sensitivity " + juce::String(static_cast<int>(sens)) + "%)");
}

void WarpEditor::actionAutoWarp(double bpmMultiplier)
{
    const float sens = static_cast<float>(sensitivitySlider.getValue());
    juce::String summaryMsg;
    mutateTargetClip([sens, bpmMultiplier, &summaryMsg](Clip& c, Track& tr, Project& p) {
        if (!c.audio.isValid())
            return;
        TransientAnalyzerConfig cfg;
        cfg.sensitivity = sens;

        // If track belongs to a Drum Group (> 0), run phase-locked multi-track drum analysis!
        if (tr.warpGroupId > 0)
        {
            std::vector<const juce::AudioBuffer<float>*> buffers;
            std::vector<Clip*> groupClips;
            for (auto& otherTr : p.tracks)
            {
                if (otherTr.warpGroupId == tr.warpGroupId && !otherTr.arrangementClips.empty())
                {
                    auto& gc = otherTr.arrangementClips.front();
                    if (gc.type == ClipType::Audio && gc.audio.isValid())
                    {
                        buffers.push_back(gc.audio.buffer.get());
                        groupClips.push_back(&gc);
                    }
                }
            }
            if (buffers.size() > 1)
            {
                std::vector<WarpMap> maps;
                auto groupSummary = AudioQuantizer::analyzeAndQuantizeDrumGroup(
                    buffers, c.audio.sampleRate, cfg, nullptr, maps,
                    (std::abs(bpmMultiplier - 1.0) > 1e-6 && c.analysisSummary.estimatedBpm > 0.0)
                        ? (c.analysisSummary.estimatedBpm * bpmMultiplier)
                        : 0.0,
                    c.warpMap.areBoundsLocked());
                for (size_t i = 0; i < groupClips.size() && i < maps.size(); ++i)
                {
                    groupClips[i]->analysisSummary = groupSummary;
                    groupClips[i]->warpParams.resolvedAutoMode = groupSummary.suggestedMode;
                    groupClips[i]->sourceBpm = groupSummary.estimatedBpm * bpmMultiplier;
                    groupClips[i]->warpMap = maps[i];
                }
                summaryMsg = "Auto-Warped Drum Group " + juce::String(tr.warpGroupId)
                           + " (" + juce::String(groupClips.size()) + " tracks phase-locked @ "
                           + juce::String(groupSummary.estimatedBpm * bpmMultiplier, 1) + " BPM)";
                return;
            }
        }

        c.analysisSummary = TransientAnalyzer::analyze(*c.audio.buffer, c.audio.sampleRate, cfg);
        c.warpParams.resolvedAutoMode = c.analysisSummary.suggestedMode;
        const double chosenBpm = std::clamp(c.analysisSummary.estimatedBpm * bpmMultiplier, kMinProjectBpm, kMaxProjectBpm);
        c.sourceBpm = chosenBpm;
        c.warpMap = TransientAnalyzer::buildAutoWarpMap(
            c.analysisSummary, c.audio.buffer->getNumSamples(), c.audio.sampleRate,
            chosenBpm, c.warpMap.areBoundsLocked());
        summaryMsg = "Auto-Warp: " + juce::String(chosenBpm, 1) + " BPM (conf "
                   + juce::String(static_cast<int>(c.analysisSummary.bpmConfidence * 100.0)) + "%, "
                   + warpModeShortName(c.analysisSummary.suggestedMode) + ")";
    }, true, {});

    if (summaryMsg.isNotEmpty() && onInfoStatus)
        onInfoStatus(summaryMsg);
}

double WarpEditor::getSelectedGridBeats() const noexcept
{
    switch (quantGridBox.getSelectedId())
    {
        case 1: return AudioQuantizer::kGridQuarter;
        case 2: return AudioQuantizer::kGridQuarterTriplet;
        case 3: return AudioQuantizer::kGridEighth;
        case 4: return AudioQuantizer::kGridEighthTriplet;
        case 5: return AudioQuantizer::kGridSixteenth;
        case 6: return AudioQuantizer::kGridSixteenthTriplet;
        case 7: return AudioQuantizer::kGridThirtySecond;
        case 8: return AudioQuantizer::kGridThirtySecondTriplet;
        default: return AudioQuantizer::kGridSixteenth;
    }
}

void WarpEditor::actionQuantize()
{
    QuantizeOptions opts;
    opts.gridBeats = getSelectedGridBeats();
    opts.strengthPercent = static_cast<float>(quantStrengthSlider.getValue());
    opts.swingPercent = static_cast<float>(quantSwingSlider.getValue());
    opts.respectLockedBounds = true;

    juce::String msg;
    mutateTargetClip([opts, &msg](Clip& c, Track& tr, Project& p) {
        if (!c.audio.isValid())
            return;

        if (tr.warpGroupId > 0)
        {
            std::vector<const juce::AudioBuffer<float>*> buffers;
            std::vector<Clip*> groupClips;
            for (auto& otherTr : p.tracks)
            {
                if (otherTr.warpGroupId == tr.warpGroupId && !otherTr.arrangementClips.empty())
                {
                    auto& gc = otherTr.arrangementClips.front();
                    if (gc.type == ClipType::Audio && gc.audio.isValid())
                    {
                        buffers.push_back(gc.audio.buffer.get());
                        groupClips.push_back(&gc);
                    }
                }
            }
            if (buffers.size() > 1)
            {
                TransientAnalyzerConfig cfg;
                cfg.sensitivity = c.warpParams.transientSensitivity;
                std::vector<WarpMap> maps;
                auto summary = AudioQuantizer::analyzeAndQuantizeDrumGroup(
                    buffers, c.audio.sampleRate, cfg, &opts, maps, c.sourceBpm, c.warpMap.areBoundsLocked());
                for (size_t i = 0; i < groupClips.size() && i < maps.size(); ++i)
                {
                    groupClips[i]->analysisSummary = summary;
                    groupClips[i]->warpMap = maps[i];
                }
                msg = "Phase-locked Audio Quantize applied to Drum Group " + juce::String(tr.warpGroupId)
                    + " (" + juce::String(groupClips.size()) + " tracks)";
                return;
            }
        }

        const auto res = AudioQuantizer::quantizeWarpMap(c.warpMap, c.analysisSummary.transients, opts, true);
        msg = "Audio Quantize: " + juce::String(res.markersQuantized) + " markers aligned ("
            + juce::String(res.markersAdded) + " transients promoted)";
    }, true, {});

    if (msg.isNotEmpty() && onInfoStatus)
        onInfoStatus(msg);
}

void WarpEditor::actionWarpFromHere()
{
    const int idx = std::max(0, selectedMarkerIndex);
    mutateTargetClip([idx](Clip& c, Track&, Project& p) {
        if (c.warpMap.empty()) return;
        const size_t safeIdx = std::min(static_cast<size_t>(idx), c.warpMap.size() - 1);
        c.warpMap.warpFromHere(safeIdx, p.bpm, true);
    }, true, "Warp From Here applied at project BPM");
}

void WarpEditor::actionSet111Here()
{
    const int idx = std::max(0, selectedMarkerIndex);
    mutateTargetClip([idx](Clip& c, Track&, Project&) {
        if (c.warpMap.empty()) return;
        const size_t safeIdx = std::min(static_cast<size_t>(idx), c.warpMap.size() - 1);
        c.warpMap.set111Here(safeIdx, true);
    }, true, "Set 1.1.1 Here shifted clip timeline to selected marker");
}

void WarpEditor::actionHalveBpm()
{
    mutateTargetClip([](Clip& c, Track&, Project&) {
        c.warpMap.halveBpm(true);
        c.sourceBpm = std::clamp(c.sourceBpm * 0.5, kMinProjectBpm, kMaxProjectBpm);
    }, true, "Halved clip BPM (2x speed)");
}

void WarpEditor::actionDoubleBpm()
{
    mutateTargetClip([](Clip& c, Track&, Project&) {
        c.warpMap.doubleBpm(true);
        c.sourceBpm = std::clamp(c.sourceBpm * 2.0, kMinProjectBpm, kMaxProjectBpm);
    }, true, "Doubled clip BPM (0.5x speed)");
}

void WarpEditor::actionResetWarp()
{
    mutateTargetClip([](Clip& c, Track&, Project& p) {
        if (!c.audio.isValid()) return;
        c.sourceBpm = p.bpm;
        c.warpMap.resetWarp(c.audio.buffer->getNumSamples(), c.audio.sampleRate, p.bpm, true);
    }, true, "Warp markers reset to linear");
}

void WarpEditor::actionUndoWarp()
{
    mutateTargetClip([](Clip& c, Track&, Project&) { c.warpMap.undo(); }, false, "Warp Undo");
}

void WarpEditor::actionRedoWarp()
{
    mutateTargetClip([](Clip& c, Track&, Project&) { c.warpMap.redo(); }, false, "Warp Redo");
}

double WarpEditor::xToBeat(int x) const noexcept
{
    return scrollBeats + static_cast<double>(x - (waveformRect.getX() + kCanvasLeftPad)) / pixelsPerBeat;
}

int WarpEditor::beatToX(double beat) const noexcept
{
    return waveformRect.getX() + kCanvasLeftPad + static_cast<int>(std::llround((beat - scrollBeats) * pixelsPerBeat));
}

std::optional<size_t> WarpEditor::hitTestRealMarker(int x, int y) const noexcept
{
    const Clip* clip = findTargetClip(cachedProject);
    if (clip == nullptr || !rulerRect.expanded(0, 8).contains(x, y))
        return std::nullopt;

    int bestDist = 11;
    std::optional<size_t> best;
    const auto& markers = clip->warpMap.getMarkers();
    for (size_t i = 0; i < markers.size(); ++i)
    {
        const int mx = beatToX(markers[i].beatPosition);
        const int d = std::abs(x - mx);
        if (d < bestDist)
        {
            bestDist = d;
            best = i;
        }
    }
    return best;
}

std::optional<size_t> WarpEditor::hitTestTransient(int x, int y) const noexcept
{
    const Clip* clip = findTargetClip(cachedProject);
    if (clip == nullptr || !rulerRect.expanded(0, 14).contains(x, y))
        return std::nullopt;

    int bestDist = 8;
    std::optional<size_t> best;
    const auto& transients = clip->analysisSummary.transients;
    for (size_t i = 0; i < transients.size(); ++i)
    {
        const double b = clip->warpMap.sourceToBeat(static_cast<double>(transients[i].samplePosition));
        const int tx = beatToX(b);
        const int d = std::abs(x - tx);
        if (d < bestDist)
        {
            bestDist = d;
            best = i;
        }
    }
    return best;
}

void WarpEditor::resized()
{
    auto area = getLocalBounds();
    sidebarRect = area.removeFromLeft(kSidebarWidth);
    area.removeFromLeft(1);
    toolbarRect = area.removeFromTop(kToolbarHeight);
    rulerRect = area.removeFromTop(kRulerHeight);
    waveformRect = area;

    // -------------------------------------------------------------------------
    // Left Sidebar Layout (6 compact studio rows)
    // -------------------------------------------------------------------------
    auto sb = sidebarRect.reduced(8, 6);
    const int gap = 4;

    // Row 1: WARP | Track Tempo Mode | Warp Mode
    auto r1 = sb.removeFromTop(24);
    warpToggleBtn.setBounds(r1.removeFromLeft(48)); r1.removeFromLeft(gap);
    tempoModeBox.setBounds(r1.removeFromLeft(104)); r1.removeFromLeft(gap);
    warpModeBox.setBounds(r1);
    sb.removeFromTop(5);

    // Row 2: Pitch Semitones | Cents
    auto r2 = sb.removeFromTop(22);
    r2.removeFromLeft(34); // "Pitch" label painted in paint()
    pitchSemiSlider.setBounds(r2.removeFromLeft(144)); r2.removeFromLeft(gap);
    pitchCentsSlider.setBounds(r2);
    sb.removeFromTop(5);

    // Row 3: Dynamic Mode-Specific Parameter Row
    auto r3 = sb.removeFromTop(24);
    {
        auto bRow = r3;
        beatsPreserveBox.setBounds(bRow.removeFromLeft(94)); bRow.removeFromLeft(4);
        beatsLoopBox.setBounds(bRow.removeFromLeft(96)); bRow.removeFromLeft(4);
        beatsEnvSlider.setBounds(bRow);

        auto tRow = r3;
        tRow.removeFromLeft(42);
        tonesGrainSlider.setBounds(tRow);

        auto txRow = r3;
        textureGrainSlider.setBounds(txRow.removeFromLeft(162)); txRow.removeFromLeft(4);
        textureFluxSlider.setBounds(txRow);

        auto pRow = r3;
        proFormantsSlider.setBounds(pRow.removeFromLeft(164)); pRow.removeFromLeft(4);
        proEnvelopeSlider.setBounds(pRow);

        modeInfoLabel.setBounds(r3);
    }
    sb.removeFromTop(6);

    // Row 4: Auto-Warp | x0.5 | x2 | Sensitivity
    auto r4 = sb.removeFromTop(24);
    autoWarpBtn.setBounds(r4.removeFromLeft(72)); r4.removeFromLeft(3);
    halfTempoBtn.setBounds(r4.removeFromLeft(36)); r4.removeFromLeft(3);
    doubleTempoBtn.setBounds(r4.removeFromLeft(30)); r4.removeFromLeft(6);
    r4.removeFromLeft(30); // "Sens" label painted in paint()
    sensitivitySlider.setBounds(r4);
    sb.removeFromTop(6);

    // Row 5: Quantize Grid | Strength | Swing | Quantize Button
    auto r5 = sb.removeFromTop(24);
    quantGridBox.setBounds(r5.removeFromLeft(64)); r5.removeFromLeft(4);
    quantStrengthSlider.setBounds(r5.removeFromLeft(96)); r5.removeFromLeft(4);
    quantSwingSlider.setBounds(r5.removeFromLeft(92)); r5.removeFromLeft(4);
    quantizeBtn.setBounds(r5);
    sb.removeFromTop(6);

    // Row 6: Drum Group selector (right half painted with analysis BPM/confidence badge)
    auto r6 = sb.removeFromTop(22);
    drumGroupBox.setBounds(r6.removeFromLeft(108));

    // -------------------------------------------------------------------------
    // Top Waveform Toolbar Layout
    // -------------------------------------------------------------------------
    auto tb = toolbarRect.reduced(6, 3);
    zoomInBtn.setBounds(tb.removeFromRight(24)); tb.removeFromRight(2);
    zoomOutBtn.setBounds(tb.removeFromRight(24)); tb.removeFromRight(6);
    redoWarpBtn.setBounds(tb.removeFromRight(42)); tb.removeFromRight(3);
    undoWarpBtn.setBounds(tb.removeFromRight(42)); tb.removeFromRight(6);
    snapToggleBtn.setBounds(tb.removeFromRight(42)); tb.removeFromRight(3);
    lockBoundsBtn.setBounds(tb.removeFromRight(42)); tb.removeFromRight(6);
    cmdResetWarpBtn.setBounds(tb.removeFromRight(46)); tb.removeFromRight(3);
    cmdDoubleBpmBtn.setBounds(tb.removeFromRight(52)); tb.removeFromRight(3);
    cmdHalveBpmBtn.setBounds(tb.removeFromRight(52)); tb.removeFromRight(3);
    cmdSet111Btn.setBounds(tb.removeFromRight(62)); tb.removeFromRight(3);
    cmdWarpFromHereBtn.setBounds(tb.removeFromRight(98));

    findAudioClipBtn.setBounds(waveformRect.withSizeKeepingCentre(168, 28));
}

void WarpEditor::paint(juce::Graphics& g)
{
    g.fillAll(theme::bgDarkest);

    // Left sidebar card
    g.setColour(theme::bgPanel);
    g.fillRect(sidebarRect);
    g.setColour(theme::borderStrong);
    g.fillRect(sidebarRect.getRight(), 0, 1, getHeight());

    // Sidebar field labels
    g.setColour(theme::textSecondary);
    g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
    g.drawText("Pitch", sidebarRect.getX() + 8, pitchSemiSlider.getY(), 34, pitchSemiSlider.getHeight(),
               juce::Justification::centredLeft, false);
    g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
    g.drawText("Sens", sensitivitySlider.getX() - 30, sensitivitySlider.getY(), 28, sensitivitySlider.getHeight(),
               juce::Justification::centredRight, false);

    const Track* tr = nullptr;
    const Clip* clip = findTargetClip(cachedProject, &tr);
    const bool hasClip = (clip != nullptr && tr != nullptr && clip->audio.isValid());

    if (hasClip)
    {
        const WarpMode eff = clip->warpParams.getEffectiveMode();
        if (eff == WarpMode::Tones)
        {
            g.drawText("Grain", sidebarRect.getX() + 8, tonesGrainSlider.getY(), 40, tonesGrainSlider.getHeight(),
                       juce::Justification::centredLeft, false);
        }

        // Bottom-right sidebar analysis summary badge
        auto infoBadge = juce::Rectangle<int>(drumGroupBox.getRight() + 6, drumGroupBox.getY(),
                                              sidebarRect.getRight() - drumGroupBox.getRight() - 14,
                                              drumGroupBox.getHeight());
        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(infoBadge.toFloat(), 3.0f);
        g.setColour(theme::borderSubtle);
        g.drawRoundedRectangle(infoBadge.toFloat(), 3.0f, 1.0f);

        const auto& sum = clip->analysisSummary;
        juce::String badgeText = juce::String(clip->sourceBpm, 1) + " BPM";
        if (sum.bpmConfidence > 0.01)
            badgeText += " (" + juce::String(static_cast<int>(sum.bpmConfidence * 100.0)) + "%)";
        if (sum.variableTempoDetected)
            badgeText += " VAR";
        g.setColour(theme::accentCyan);
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        g.drawText(badgeText, infoBadge.reduced(4, 0), juce::Justification::centred, true);

        // Latency, HQ StretchCache status & interaction hint footer in sidebar
        auto hintRect = juce::Rectangle<int>(sidebarRect.getX() + 8, drumGroupBox.getBottom() + 6,
                                             sidebarRect.getWidth() - 16,
                                             std::max(16, sidebarRect.getBottom() - drumGroupBox.getBottom() - 10));
        const bool clipCached = audioEngine.isClipUsingHqCache(target.trackIndex, target.isSession, target.clipIndex);
        const juce::String cacheBadge = clipCached
            ? "HQ Cached"
            : (lastTelemetry.hqCachePendingJobs > 0 ? "HQ Caching..." : "RT Engine");
        g.setColour(clipCached ? theme::accentGreen : theme::textMuted);
        g.setFont(juce::Font(juce::FontOptions(9.5f)));
        const juce::String latText = (lastTelemetry.warpLatencySamples > 0)
            ? (cacheBadge + "  |  PDC: " + juce::String(lastTelemetry.warpLatencySamples) + " smp  |  Shift+Drag: slide")
            : (cacheBadge + "  |  Dbl-Click trans: add  |  Shift+Drag: slide");
        g.drawFittedText(latText, hintRect, juce::Justification::topLeft, 2);
    }

    // Top command toolbar background + clip title
    g.setColour(theme::bgPanel);
    g.fillRect(toolbarRect);
    g.setColour(theme::borderSubtle);
    g.fillRect(toolbarRect.getX(), toolbarRect.getBottom() - 1, toolbarRect.getWidth(), 1);

    auto titleRect = juce::Rectangle<int>(toolbarRect.getX() + 10, toolbarRect.getY(),
                                          std::max(40, cmdWarpFromHereBtn.getX() - toolbarRect.getX() - 16),
                                          toolbarRect.getHeight());
    if (hasClip)
    {
        g.setColour(clip->colour);
        g.fillRoundedRectangle(static_cast<float>(titleRect.getX()), static_cast<float>(titleRect.getY() + 6), 4.0f, 16.0f, 2.0f);
        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
        const juce::String hdr = clip->name + "   [" + tr->name + "  •  "
                               + juce::String(static_cast<int>(clip->audio.sampleRate)) + " Hz  •  "
                               + juce::String(clip->warpMap.size()) + " markers]";
        g.drawText(hdr, titleRect.withTrimmedLeft(10), juce::Justification::centredLeft, true);
    }
    else
    {
        g.setColour(theme::textMuted);
        g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
        g.drawText("WARP EDITOR — No Audio Clip Selected", titleRect, juce::Justification::centredLeft, true);
    }

    // Ruler & Waveform Background
    g.setColour(theme::bgSurface);
    g.fillRect(rulerRect);
    g.setColour(theme::borderStrong);
    g.fillRect(rulerRect.getX(), rulerRect.getBottom() - 1, rulerRect.getWidth(), 1);

    g.setColour(theme::bgDarkest);
    g.fillRect(waveformRect);

    if (!hasClip)
    {
        g.setColour(theme::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(12.0f)));
        g.drawText("Double-click an Audio clip in Arrangement/Session or import WAV/FLAC/MP3 to warp & quantize.",
                   waveformRect.translated(0, -28), juce::Justification::centred, true);
        return;
    }

    // -------------------------------------------------------------------------
    // Grid Lines (supports straight, triplet, and swung divisions!)
    // -------------------------------------------------------------------------
    g.saveState();
    g.reduceClipRegion(rulerRect.getUnion(waveformRect));

    const double visStartBeat = std::max(0.0, scrollBeats);
    const double visEndBeat = scrollBeats + static_cast<double>(waveformRect.getWidth()) / pixelsPerBeat;
    const double gridDiv = getSelectedGridBeats();
    const int numDenom = std::max(1, cachedProject.timeSigNumerator);

    // Draw subdivision grid
    if (gridDiv > 0.05 && gridDiv * pixelsPerBeat >= 6.0)
    {
        const int firstSub = static_cast<int>(std::floor(visStartBeat / gridDiv));
        const int lastSub = static_cast<int>(std::ceil(visEndBeat / gridDiv));
        for (int s = firstSub; s <= lastSub; ++s)
        {
            const double b = static_cast<double>(s) * gridDiv;
            const int x = beatToX(b);
            if (x < waveformRect.getX() || x > waveformRect.getRight())
                continue;
            const bool isBeat = std::abs(b - std::round(b)) < 1e-4;
            const bool isBar = isBeat && (static_cast<int>(std::llround(b)) % numDenom == 0);

            g.setColour(isBar ? theme::borderStrong
                              : (isBeat ? theme::borderSubtle.brighter(0.15f)
                                        : theme::borderSubtle.withAlpha(0.35f)));
            g.fillRect(x, isBar ? rulerRect.getY() : waveformRect.getY(), 1,
                       isBar ? (rulerRect.getHeight() + waveformRect.getHeight()) : waveformRect.getHeight());

            if (isBeat)
            {
                const int bInt = static_cast<int>(std::llround(b));
                const int barNum = (bInt / numDenom) + 1;
                const int beatInBar = (bInt % numDenom) + 1;
                g.setColour(isBar ? theme::textPrimary : theme::textMuted);
                g.setFont(juce::Font(juce::FontOptions(isBar ? 10.5f : 9.5f, isBar ? juce::Font::bold : juce::Font::plain)));
                g.drawText(juce::String(barNum) + "." + juce::String(beatInBar),
                           x + 3, rulerRect.getY() + 2, 34, 14, juce::Justification::centredLeft, false);
            }
        }
    }

    // -------------------------------------------------------------------------
    // Segment Stretch Ratio Shading (subtle cool/warm feedback between markers)
    // -------------------------------------------------------------------------
    const auto& markers = clip->warpMap.getMarkers();
    for (size_t i = 0; i + 1 < markers.size(); ++i)
    {
        const int x0 = std::clamp(beatToX(markers[i].beatPosition), waveformRect.getX(), waveformRect.getRight());
        const int x1 = std::clamp(beatToX(markers[i + 1].beatPosition), waveformRect.getX(), waveformRect.getRight());
        if (x1 <= x0) continue;

        const double midSrc = 0.5 * static_cast<double>(markers[i].sourceSample + markers[i + 1].sourceSample);
        const double ratio = clip->warpMap.localTimeRatioAtSource(midSrc, cachedProject.bpm);
        if (std::abs(ratio - 1.0) > 0.04)
        {
            const float intensity = static_cast<float>(std::clamp(std::abs(ratio - 1.0) * 0.14, 0.03, 0.14));
            g.setColour(ratio > 1.0 ? theme::accentCyan.withAlpha(intensity)
                                    : theme::accentAmber.withAlpha(intensity));
            g.fillRect(x0, waveformRect.getY(), x1 - x0, waveformRect.getHeight());
        }
    }

    // -------------------------------------------------------------------------
    // Warped High-Resolution Stereo Waveform (mapped through WarpMap::beatToSource)
    // -------------------------------------------------------------------------
    {
        const auto& buf = *clip->audio.buffer;
        const int srcLen = buf.getNumSamples();
        const int srcCh = buf.getNumChannels();
        const float centerY = static_cast<float>(waveformRect.getCentreY());
        const float halfH = static_cast<float>(waveformRect.getHeight()) * 0.44f;

        // Center zero-axis
        g.setColour(theme::borderSubtle.withAlpha(0.7f));
        g.fillRect(waveformRect.getX(), waveformRect.getCentreY(), waveformRect.getWidth(), 1);

        const juce::Colour waveFill = clip->colour.withAlpha(0.68f);
        const juce::Colour waveCore = clip->colour.brighter(0.35f).withAlpha(0.92f);

        const int wStart = waveformRect.getX();
        const int wEnd = waveformRect.getRight();
        const float* ch0 = buf.getReadPointer(0);
        const float* ch1 = (srcCh > 1) ? buf.getReadPointer(1) : ch0;

        for (int px = wStart; px < wEnd; ++px)
        {
            const double b0 = xToBeat(px);
            const double b1 = xToBeat(px + 1);
            if (b1 < 0.0) continue;

            const double s0d = clip->warpMap.beatToSource(b0);
            const double s1d = clip->warpMap.beatToSource(b1);
            if (s1d < 0.0 || s0d >= static_cast<double>(srcLen))
                continue;

            const int i0 = std::clamp(static_cast<int>(std::floor(s0d)), 0, srcLen - 1);
            const int i1 = std::clamp(static_cast<int>(std::ceil(s1d)), i0 + 1, srcLen);
            const int stride = std::max(1, (i1 - i0) / 32);

            float minV = 0.0f;
            float maxV = 0.0f;
            for (int i = i0; i < i1; i += stride)
            {
                const float v = 0.5f * (ch0[i] + ch1[i]);
                minV = std::min(minV, v);
                maxV = std::max(maxV, v);
            }

            const float yTop = centerY - maxV * halfH;
            const float yBot = centerY - minV * halfH;
            const float barH = std::max(1.2f, yBot - yTop);
            g.setColour(waveFill);
            g.fillRect(static_cast<float>(px), yTop, 1.0f, barH);
            if (barH > 4.0f)
            {
                g.setColour(waveCore);
                g.fillRect(static_cast<float>(px), centerY - maxV * halfH * 0.62f, 1.0f,
                           std::max(1.0f, (maxV - minV) * halfH * 0.62f));
            }
        }
    }

    // -------------------------------------------------------------------------
    // Temporary Transient Markers (double-click to promote to real Warp Marker)
    // -------------------------------------------------------------------------
    const auto& transients = clip->analysisSummary.transients;
    for (size_t i = 0; i < transients.size(); ++i)
    {
        const double b = clip->warpMap.sourceToBeat(static_cast<double>(transients[i].samplePosition));
        const int tx = beatToX(b);
        if (tx < waveformRect.getX() - 4 || tx > waveformRect.getRight() + 4)
            continue;

        const bool isHov = (static_cast<int>(i) == hoveredTransientIndex);
        g.setColour(isHov ? theme::accentCyan.withAlpha(0.65f) : theme::textMuted.withAlpha(0.26f));
        g.drawVerticalLine(tx, static_cast<float>(waveformRect.getY()), static_cast<float>(waveformRect.getBottom()));

        // Subtle diamond / pseudo-marker tick on ruler bottom
        juce::Path tick;
        const float fx = static_cast<float>(tx);
        const float fy = static_cast<float>(rulerRect.getBottom() - 2);
        tick.addTriangle(fx - 4.0f, fy - 7.0f, fx + 4.0f, fy - 7.0f, fx, fy);
        g.setColour(isHov ? theme::accentCyan : theme::textSecondary.withAlpha(0.55f));
        g.fillPath(tick);
    }

    // -------------------------------------------------------------------------
    // Real Warp Markers (amber flags, locked indicator, selected highlight)
    // -------------------------------------------------------------------------
    for (size_t i = 0; i < markers.size(); ++i)
    {
        const auto& m = markers[i];
        const int mx = beatToX(m.beatPosition);
        if (mx < waveformRect.getX() - 10 || mx > waveformRect.getRight() + 10)
            continue;

        const bool isSel = (static_cast<int>(i) == selectedMarkerIndex);
        const bool isHov = (static_cast<int>(i) == hoveredMarkerIndex);
        const juce::Colour col = isSel ? theme::textPrimary
                                       : (m.locked ? theme::accentCyan : theme::accentAmber);

        // Vertical marker stem across waveform
        g.setColour(col.withAlpha(isSel ? 0.95f : 0.78f));
        g.fillRect(mx, rulerRect.getBottom(), isSel ? 2 : 1, waveformRect.getHeight());

        // Top marker flag inside ruler
        juce::Path flag;
        const float fx = static_cast<float>(mx);
        const float fy = static_cast<float>(rulerRect.getBottom());
        flag.startNewSubPath(fx, fy);
        flag.lineTo(fx - 6.0f, fy - 8.0f);
        flag.lineTo(fx - 6.0f, fy - 17.0f);
        flag.lineTo(fx + 6.0f, fy - 17.0f);
        flag.lineTo(fx + 6.0f, fy - 8.0f);
        flag.closeSubPath();

        g.setColour(isHov ? col.brighter(0.25f) : col);
        g.fillPath(flag);
        g.setColour(theme::bgDarkest);
        g.strokePath(flag, juce::PathStrokeType(1.0f));

        if (m.locked)
        {
            g.setColour(theme::bgDarkest);
            g.fillEllipse(fx - 2.0f, fy - 14.0f, 4.0f, 4.0f);
        }
    }

    // -------------------------------------------------------------------------
    // Live Playhead Needle (clip-local position)
    // -------------------------------------------------------------------------
    const double localPlayBeat = lastTelemetry.playheadBeat - clip->startBeat;
    if (localPlayBeat >= 0.0 && localPlayBeat <= clip->lengthBeats)
    {
        const double effPlayBeat = (clip->looping && clip->loopLengthBeats > 0.05)
            ? std::fmod(localPlayBeat, clip->loopLengthBeats)
            : localPlayBeat;
        const int phX = beatToX(effPlayBeat);
        if (phX >= waveformRect.getX() && phX <= waveformRect.getRight())
        {
            g.setColour(theme::accentGreen);
            g.fillRect(phX, rulerRect.getY(), 2, rulerRect.getHeight() + waveformRect.getHeight());
        }
    }

    g.restoreState();
}

void WarpEditor::mouseMove(const juce::MouseEvent& e)
{
    const auto realHit = hitTestRealMarker(e.x, e.y);
    const auto transHit = realHit.has_value() ? std::nullopt : hitTestTransient(e.x, e.y);
    const int newHovM = realHit ? static_cast<int>(*realHit) : -1;
    const int newHovT = transHit ? static_cast<int>(*transHit) : -1;

    if (newHovM != hoveredMarkerIndex || newHovT != hoveredTransientIndex)
    {
        hoveredMarkerIndex = newHovM;
        hoveredTransientIndex = newHovT;
        setMouseCursor(newHovM >= 0 ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::NormalCursor);
        repaint();
    }
}

void WarpEditor::mouseDown(const juce::MouseEvent& e)
{
    grabKeyboardFocus();
    dragKind = DragKind::None;
    dragMarkerIndex = -1;

    const Clip* clip = findTargetClip(cachedProject);
    if (clip == nullptr || !clip->audio.isValid())
        return;

    // 1. Real warp marker hit?
    if (auto mIdx = hitTestRealMarker(e.x, e.y))
    {
        selectedMarkerIndex = static_cast<int>(*mIdx);
        if (e.mods.isPopupMenu())
        {
            // Right-click menu on warp marker
            const size_t idx = *mIdx;
            juce::PopupMenu menu;
            menu.addItem(1, "Warp From Here");
            menu.addItem(2, "Set 1.1.1 Here");
            menu.addSeparator();
            menu.addItem(3, "Delete Warp Marker", !clip->warpMap[idx].locked);
            menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ e.getScreenX(), e.getScreenY(), 1, 1 }),
                               [this, idx](int choice) {
                                   selectedMarkerIndex = static_cast<int>(idx);
                                   if (choice == 1) actionWarpFromHere();
                                   else if (choice == 2) actionSet111Here();
                                   else if (choice == 3)
                                   {
                                       mutateTargetClip([idx](Clip& c, Track&, Project&) {
                                           c.warpMap.removeMarker(idx, true);
                                       }, true, "Removed warp marker");
                                       selectedMarkerIndex = -1;
                                   }
                               });
            return;
        }

        // Capture one Undo snapshot for the entire continuous drag gesture
        mutateTargetClip([](Clip& c, Track&, Project&) { c.warpMap.beginDragEdit(); }, false);

        dragMarkerIndex = static_cast<int>(*mIdx);
        dragStartBeat = clip->warpMap[*mIdx].beatPosition;
        dragStartSourceSample = clip->warpMap[*mIdx].sourceSample;
        dragStartMouseX = e.x;
        // Shift or Alt modifier slides underlying waveform under the fixed beat marker
        dragKind = (e.mods.isShiftDown() || e.mods.isAltDown())
            ? DragKind::SlideMarkerSource
            : DragKind::MoveMarkerBeat;
        repaint();
        return;
    }

    // 2. Click on ruler or waveform -> seek & scrub audio live
    if (rulerRect.contains(e.getPosition()) || waveformRect.contains(e.getPosition()))
    {
        dragKind = DragKind::ScrubRuler;
        const double localBeat = std::max(0.0, xToBeat(e.x));
        audioEngine.scrubToBeat(clip->startBeat + localBeat);
        repaint();
    }
}

void WarpEditor::mouseDrag(const juce::MouseEvent& e)
{
    const Clip* clip = findTargetClip(cachedProject);
    if (clip == nullptr || !clip->audio.isValid())
        return;

    if (dragKind == DragKind::ScrubRuler)
    {
        const double localBeat = std::max(0.0, xToBeat(e.x));
        audioEngine.scrubToBeat(clip->startBeat + localBeat);
        repaint();
        return;
    }

    if (dragKind == DragKind::MoveMarkerBeat && dragMarkerIndex >= 0)
    {
        const double rawBeat = xToBeat(e.x);
        const double snapDiv = (snapToggleBtn.getToggleState() && !e.mods.isCommandDown())
            ? getSelectedGridBeats()
            : 0.0;
        const size_t idx = static_cast<size_t>(dragMarkerIndex);
        mutateTargetClip([idx, rawBeat, snapDiv](Clip& c, Track&, Project&) {
            c.warpMap.moveMarkerBeat(idx, rawBeat, snapDiv, false);
        }, false);
        return;
    }

    if (dragKind == DragKind::SlideMarkerSource && dragMarkerIndex >= 0)
    {
        // Modifier-drag slides waveform sample position under fixed beat marker
        const double deltaBeats = static_cast<double>(dragStartMouseX - e.x) / pixelsPerBeat;
        const double samplesPerBeat = (60.0 / std::clamp(clip->sourceBpm, kMinProjectBpm, kMaxProjectBpm))
                                    * clip->audio.sampleRate;
        const int64_t newSrc = dragStartSourceSample + static_cast<int64_t>(std::llround(deltaBeats * samplesPerBeat));
        const size_t idx = static_cast<size_t>(dragMarkerIndex);
        mutateTargetClip([idx, newSrc](Clip& c, Track&, Project&) {
            c.warpMap.moveMarkerSource(idx, newSrc, false);
        }, false);
    }
}

void WarpEditor::mouseUp(const juce::MouseEvent& /*e*/)
{
    if (dragKind == DragKind::MoveMarkerBeat && onInfoStatus)
        onInfoStatus("Moved warp marker (only adjacent segments adjusted)");
    else if (dragKind == DragKind::SlideMarkerSource && onInfoStatus)
        onInfoStatus("Slid waveform underneath fixed warp marker");

    dragKind = DragKind::None;
    dragMarkerIndex = -1;
    refreshControlsFromClip();
}

void WarpEditor::mouseDoubleClick(const juce::MouseEvent& e)
{
    const Clip* clip = findTargetClip(cachedProject);
    if (clip == nullptr || !clip->audio.isValid())
        return;

    // 1. Double-click existing real marker -> delete (if unlocked)
    if (auto mIdx = hitTestRealMarker(e.x, e.y))
    {
        const size_t idx = *mIdx;
        if (!clip->warpMap[idx].locked)
        {
            mutateTargetClip([idx](Clip& c, Track&, Project&) {
                c.warpMap.removeMarker(idx, true);
            }, true, "Removed warp marker");
            selectedMarkerIndex = -1;
        }
        return;
    }

    // 2. Double-click temporary transient marker -> promote to real Warp Marker!
    if (auto tIdx = hitTestTransient(e.x, e.y))
    {
        const int64_t srcSample = clip->analysisSummary.transients[*tIdx].samplePosition;
        int addedIdx = -1;
        mutateTargetClip([srcSample, &addedIdx](Clip& c, Track&, Project&) {
            if (auto res = c.warpMap.addMarkerAtSource(srcSample, true))
                addedIdx = static_cast<int>(*res);
        }, true, "Promoted transient to real Warp Marker");
        selectedMarkerIndex = addedIdx;
        return;
    }

    // 3. Double-click empty ruler/waveform -> create new Warp Marker at cursor
    if (rulerRect.contains(e.getPosition()) || waveformRect.contains(e.getPosition()))
    {
        const double beat = std::max(0.0, xToBeat(e.x));
        const int64_t srcSample = clip->warpMap.beatToSourceRounded(beat);
        int addedIdx = -1;
        mutateTargetClip([srcSample, &addedIdx](Clip& c, Track&, Project&) {
            if (auto res = c.warpMap.addMarkerAtSource(srcSample, true))
                addedIdx = static_cast<int>(*res);
        }, true, "Added Warp Marker");
        selectedMarkerIndex = addedIdx;
    }
}

void WarpEditor::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    if (!waveformRect.getUnion(rulerRect).contains(e.getPosition()))
        return;

    if (e.mods.isShiftDown() || std::abs(wheel.deltaX) > std::abs(wheel.deltaY))
    {
        const double delta = (std::abs(wheel.deltaX) > 0.001f) ? wheel.deltaX : wheel.deltaY;
        scrollBeats = std::max(0.0, scrollBeats - static_cast<double>(delta) * 2.5);
    }
    else
    {
        const double anchorBeat = xToBeat(e.x);
        const double factor = (wheel.deltaY > 0.0f) ? 1.18 : 0.85;
        pixelsPerBeat = std::clamp(pixelsPerBeat * factor, 24.0, 420.0);
        scrollBeats = std::max(0.0, anchorBeat - static_cast<double>(e.x - waveformRect.getX()) / pixelsPerBeat);
    }
    repaint();
}

bool WarpEditor::keyPressed(const juce::KeyPress& key)
{
    if (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey)
    {
        if (selectedMarkerIndex >= 0)
        {
            const size_t idx = static_cast<size_t>(selectedMarkerIndex);
            mutateTargetClip([idx](Clip& c, Track&, Project&) {
                c.warpMap.removeMarker(idx, true);
            }, true, "Deleted selected Warp Marker");
            selectedMarkerIndex = -1;
            return true;
        }
    }
    return false;
}

} // namespace sluga
