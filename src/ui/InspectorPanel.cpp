#include "ui/InspectorPanel.h"
#include "ui/SlugaLookAndFeel.h"

namespace sluga
{

InspectorPanel::InspectorPanel(AudioEngine& engine) : audioEngine(engine)
{
    trackNameEditor.setFont(juce::Font(juce::FontOptions(13.5f, juce::Font::bold)));
    trackNameEditor.onTextChange = [this] {
        if (updatingUi) return;
        const auto name = trackNameEditor.getText();
        audioEngine.mutateProject([this, name](Project& p) {
            if (selectedTrack >= 0 && selectedTrack < static_cast<int>(p.tracks.size()))
                p.tracks[static_cast<size_t>(selectedTrack)].name = name;
        }, false);
        if (onProjectChanged) onProjectChanged();
    };
    addAndMakeVisible(trackNameEditor);

    auto initToggle = [this](juce::TextButton& b, const juce::Colour& col) {
        b.setClickingTogglesState(true);
        b.setColour(juce::TextButton::buttonOnColourId, col);
        addAndMakeVisible(b);
    };
    initToggle(muteBtn, theme::accentMute);
    initToggle(soloBtn, theme::accentSolo);
    initToggle(armBtn, theme::accentRed);
    initToggle(monBtn, theme::accentCyan);

    muteBtn.onClick = [this] {
        audioEngine.mutateProject([this](Project& p) {
            if (selectedTrack >= 0 && selectedTrack < static_cast<int>(p.tracks.size()))
                p.tracks[static_cast<size_t>(selectedTrack)].muted = muteBtn.getToggleState();
        }, false);
        if (onProjectChanged) onProjectChanged();
    };
    soloBtn.onClick = [this] {
        audioEngine.mutateProject([this](Project& p) {
            if (selectedTrack >= 0 && selectedTrack < static_cast<int>(p.tracks.size()))
                p.tracks[static_cast<size_t>(selectedTrack)].soloed = soloBtn.getToggleState();
        }, false);
        if (onProjectChanged) onProjectChanged();
    };
    armBtn.onClick = [this] {
        audioEngine.mutateProject([this](Project& p) {
            if (selectedTrack >= 0 && selectedTrack < static_cast<int>(p.tracks.size()))
                p.tracks[static_cast<size_t>(selectedTrack)].armed = armBtn.getToggleState();
        }, false);
        if (onProjectChanged) onProjectChanged();
    };
    monBtn.onClick = [this] {
        audioEngine.mutateProject([this](Project& p) {
            if (selectedTrack >= 0 && selectedTrack < static_cast<int>(p.tracks.size()))
                p.tracks[static_cast<size_t>(selectedTrack)].monitorInput = monBtn.getToggleState();
        }, false);
        if (onProjectChanged) onProjectChanged();
    };

    auto initSlider = [this](juce::Slider& s, double minV, double maxV, double step, const juce::String& suffix, const juce::Colour& col) {
        s.setSliderStyle(juce::Slider::LinearHorizontal);
        s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 52, 20);
        s.setRange(minV, maxV, step);
        s.setTextValueSuffix(suffix);
        s.setColour(juce::Slider::trackColourId, col);
        addAndMakeVisible(s);
    };

    initSlider(volSlider, -60.0, 6.0, 0.2, " dB", theme::accentCyan);
    initSlider(trimSlider, -18.0, 18.0, 0.2, " dB", theme::accentAmber);
    initSlider(panSlider, -1.0, 1.0, 0.02, "", theme::accentViolet);
    initSlider(sendASlider, -60.0, 0.0, 0.5, " dB", theme::accentGreen);
    initSlider(sendBSlider, -60.0, 0.0, 0.5, " dB", theme::accentCyan);

    volSlider.onValueChange = [this] {
        if (updatingUi) return;
        const float v = static_cast<float>(volSlider.getValue());
        audioEngine.mutateProject([this, v](Project& p) {
            if (selectedTrack >= 0 && selectedTrack < static_cast<int>(p.tracks.size()))
                p.tracks[static_cast<size_t>(selectedTrack)].volumeDb = v;
        }, false);
        if (onProjectChanged) onProjectChanged();
    };
    trimSlider.onValueChange = [this] {
        if (updatingUi) return;
        const float v = static_cast<float>(trimSlider.getValue());
        audioEngine.mutateProject([this, v](Project& p) {
            if (selectedTrack >= 0 && selectedTrack < static_cast<int>(p.tracks.size()))
                p.tracks[static_cast<size_t>(selectedTrack)].trimDb = v;
        }, false);
        if (onProjectChanged) onProjectChanged();
    };
    panSlider.onValueChange = [this] {
        if (updatingUi) return;
        const float v = static_cast<float>(panSlider.getValue());
        audioEngine.mutateProject([this, v](Project& p) {
            if (selectedTrack >= 0 && selectedTrack < static_cast<int>(p.tracks.size()))
                p.tracks[static_cast<size_t>(selectedTrack)].pan = v;
        }, false);
        if (onProjectChanged) onProjectChanged();
    };
    sendASlider.onValueChange = [this] {
        if (updatingUi) return;
        const float v = static_cast<float>(sendASlider.getValue());
        audioEngine.mutateProject([this, v](Project& p) {
            if (selectedTrack >= 0 && selectedTrack < static_cast<int>(p.tracks.size()))
                p.tracks[static_cast<size_t>(selectedTrack)].sendADb = v;
        }, false);
        if (onProjectChanged) onProjectChanged();
    };
    sendBSlider.onValueChange = [this] {
        if (updatingUi) return;
        const float v = static_cast<float>(sendBSlider.getValue());
        audioEngine.mutateProject([this, v](Project& p) {
            if (selectedTrack >= 0 && selectedTrack < static_cast<int>(p.tracks.size()))
                p.tracks[static_cast<size_t>(selectedTrack)].sendBDb = v;
        }, false);
        if (onProjectChanged) onProjectChanged();
    };

    tempoModeBox.addItem("Don't Follow", 1);
    tempoModeBox.addItem("Follow", 2);
    tempoModeBox.addItem("Timestretch", 3);
    tempoModeBox.onChange = [this] {
        if (updatingUi) return;
        const int id = tempoModeBox.getSelectedId();
        if (id < 1 || id > 3) return;
        const auto tm = static_cast<TrackTempoMode>(id - 1);
        audioEngine.mutateProject([this, tm](Project& p) {
            if (selectedTrack >= 0 && selectedTrack < static_cast<int>(p.tracks.size()))
                p.tracks[static_cast<size_t>(selectedTrack)].tempoMode = tm;
        }, true);
        if (onInfoStatus) onInfoStatus("Updated Track Tempo Mode: " + tempoModeBox.getText());
        if (onProjectChanged) onProjectChanged();
    };
    addAndMakeVisible(tempoModeBox);

    addDeviceBtn.setColour(juce::TextButton::buttonColourId, theme::bgElevated);
    addDeviceBtn.onClick = [this] { showAddDeviceMenu(); };
    addAndMakeVisible(addDeviceBtn);

    for (size_t i = 0; i < chordButtons.size(); ++i)
    {
        auto& btn = chordButtons[i];
        btn.setColour(juce::TextButton::buttonColourId, theme::bgSurface);
        btn.onClick = [this, i] {
            if (i < currentChords.size())
            {
                audioEngine.auditionChord(selectedTrack, currentChords[i].midiNotes, 0.80f);
                if (onInfoStatus)
                    onInfoStatus("Auditioned chord " + currentChords[i].name + " (" + currentChords[i].roman + ") on selected track");
            }
        };
        addAndMakeVisible(btn);
    }

    dropProgBtn.setColour(juce::TextButton::buttonColourId, theme::accentAmber.withAlpha(0.24f));
    dropProgBtn.onClick = [this] { showDropProgressionMenu(); };
    addAndMakeVisible(dropProgBtn);
}

void InspectorPanel::syncFromProject(const Project& project, int selectedTrackIdx)
{
    updatingUi = true;
    cachedProject = project;
    selectedTrack = std::clamp(selectedTrackIdx, 0, std::max(0, static_cast<int>(project.tracks.size()) - 1));

    if (!project.tracks.empty())
    {
        const auto& t = project.tracks[static_cast<size_t>(selectedTrack)];
        if (!trackNameEditor.hasKeyboardFocus(true))
            trackNameEditor.setText(t.name, false);
        muteBtn.setToggleState(t.muted, juce::dontSendNotification);
        soloBtn.setToggleState(t.soloed, juce::dontSendNotification);
        armBtn.setToggleState(t.armed, juce::dontSendNotification);
        monBtn.setToggleState(t.monitorInput, juce::dontSendNotification);

        if (!volSlider.isMouseButtonDown()) volSlider.setValue(t.volumeDb, juce::dontSendNotification);
        if (!trimSlider.isMouseButtonDown()) trimSlider.setValue(t.trimDb, juce::dontSendNotification);
        if (!panSlider.isMouseButtonDown()) panSlider.setValue(t.pan, juce::dontSendNotification);
        if (!sendASlider.isMouseButtonDown()) sendASlider.setValue(t.sendADb, juce::dontSendNotification);
        if (!sendBSlider.isMouseButtonDown()) sendBSlider.setValue(t.sendBDb, juce::dontSendNotification);
        tempoModeBox.setSelectedId(static_cast<int>(t.tempoMode) + 1, juce::dontSendNotification);
    }

    currentChords = MusicTheory::getDiatonicChords(project.keyRoot, project.keyScale, 3, false);
    for (size_t i = 0; i < chordButtons.size(); ++i)
    {
        if (i < currentChords.size())
        {
            chordButtons[i].setVisible(true);
            chordButtons[i].setButtonText(currentChords[i].roman + "  " + currentChords[i].name);
        }
        else
        {
            chordButtons[i].setVisible(false);
        }
    }

    updatingUi = false;
    repaint();
}

void InspectorPanel::showAddDeviceMenu()
{
    juce::PopupMenu menu;
    menu.addSectionHeader("Sluga Native Devices");
    menu.addItem(1, "Sluga PolySynth (Instrument)");
    menu.addItem(2, "Impact Drum Rack (Instrument)");
    menu.addItem(3, "Twin & Tweed Amp (Fender-style)");
    menu.addItem(4, "Pro EQ 4-Band");
    menu.addItem(5, "Studio Comp");
    menu.addItem(6, "Studio Verb");
    menu.addItem(7, "Sync Stereo Delay");

    const auto vst3s = audioEngine.getPluginHost().getAvailablePlugins();
    if (!vst3s.empty())
    {
        menu.addSeparator();
        menu.addSectionHeader("VST3 Plugins");
        for (size_t i = 0; i < std::min<size_t>(vst3s.size(), 30); ++i)
            menu.addItem(100 + static_cast<int>(i), vst3s[i].name + " (" + vst3s[i].manufacturerName + ")");
    }

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&addDeviceBtn), [this, vst3s](int choice) {
        if (choice <= 0) return;
        audioEngine.mutateProject([this, choice, vst3s](Project& p) {
            if (selectedTrack < 0 || selectedTrack >= static_cast<int>(p.tracks.size()))
                return;
            auto& devs = p.tracks[static_cast<size_t>(selectedTrack)].devices;
            switch (choice)
            {
                case 1: devs.push_back(DeviceState::makeDefault(DeviceType::PolySynth)); break;
                case 2: devs.push_back(DeviceState::makeDefault(DeviceType::DrumRack)); break;
                case 3: devs.push_back(DeviceState::makeDefault(DeviceType::FenderAmp)); break;
                case 4: devs.push_back(DeviceState::makeDefault(DeviceType::ParametricEQ)); break;
                case 5: devs.push_back(DeviceState::makeDefault(DeviceType::StudioCompressor)); break;
                case 6: devs.push_back(DeviceState::makeDefault(DeviceType::StudioVerb)); break;
                case 7: devs.push_back(DeviceState::makeDefault(DeviceType::StereoDelay)); break;
                default:
                    if (choice >= 100 && (choice - 100) < static_cast<int>(vst3s.size()))
                    {
                        DeviceState ds = DeviceState::makeDefault(DeviceType::Vst3Plugin);
                        ds.name = vst3s[static_cast<size_t>(choice - 100)].name;
                        ds.pluginIdentifier = vst3s[static_cast<size_t>(choice - 100)].createIdentifierString();
                        devs.push_back(std::move(ds));
                    }
                    break;
            }
        });
        if (onProjectChanged) onProjectChanged();
    });
}

void InspectorPanel::showDropProgressionMenu()
{
    const auto presets = MusicTheory::getProgressionPresets();
    juce::PopupMenu menu;
    menu.addSectionHeader("Drop Progression in " + MusicTheory::getNoteName(cachedProject.keyRoot) + " "
                          + MusicTheory::getScaleName(cachedProject.keyScale));
    for (size_t i = 0; i < presets.size(); ++i)
        menu.addItem(static_cast<int>(i) + 1, presets[i].name);

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&dropProgBtn), [this, presets](int choice) {
        if (choice <= 0 || choice > static_cast<int>(presets.size()))
            return;
        const auto& preset = presets[static_cast<size_t>(choice - 1)];
        audioEngine.mutateProject([this, preset](Project& p) {
            if (selectedTrack < 0 || selectedTrack >= static_cast<int>(p.tracks.size()))
                return;
            const auto diatonic = MusicTheory::getDiatonicChords(p.keyRoot, p.keyScale, 3, false);
            if (diatonic.empty())
                return;

            p.chordTrack.clear();
            Clip c;
            c.id = makeUniqueId("chd");
            c.name = preset.name.upToFirstOccurrenceOf(" (", false, false);
            c.type = ClipType::Midi;
            c.startBeat = 0.0;
            c.lengthBeats = static_cast<double>(preset.degrees.size()) * 4.0;
            c.loopLengthBeats = c.lengthBeats;
            c.colour = p.tracks[static_cast<size_t>(selectedTrack)].colour;

            for (size_t i = 0; i < preset.degrees.size(); ++i)
            {
                const auto& ch = diatonic[static_cast<size_t>(preset.degrees[i]) % diatonic.size()];
                const double b = static_cast<double>(i) * 4.0;
                p.chordTrack.push_back({ b, 4.0, ch.name, ch.midiNotes });
                for (int n : ch.midiNotes)
                    c.notes.push_back({ b, 3.85, n + 12, 0.78f });
            }

            p.tracks[static_cast<size_t>(selectedTrack)].arrangementClips.push_back(std::move(c));
        });
        if (onInfoStatus) onInfoStatus("Inserted progression into selected track & updated Chord Track");
        if (onProjectChanged) onProjectChanged();
    });
}

void InspectorPanel::resized()
{
    auto area = getLocalBounds().reduced(8);
    headerArea = area.removeFromTop(24);
    area.removeFromTop(4);

    trackNameEditor.setBounds(area.removeFromTop(24));
    area.removeFromTop(6);

    auto btnRow = area.removeFromTop(24);
    const int bw = (btnRow.getWidth() - 9) / 4;
    muteBtn.setBounds(btnRow.removeFromLeft(bw)); btnRow.removeFromLeft(3);
    soloBtn.setBounds(btnRow.removeFromLeft(bw)); btnRow.removeFromLeft(3);
    armBtn.setBounds(btnRow.removeFromLeft(bw));  btnRow.removeFromLeft(3);
    monBtn.setBounds(btnRow);
    area.removeFromTop(10);

    auto placeRow = [&](juce::Slider& s) {
        auto row = area.removeFromTop(22);
        row.removeFromLeft(46); // label space painted in paint()
        s.setBounds(row);
        area.removeFromTop(4);
    };
    placeRow(volSlider);
    placeRow(trimSlider);
    placeRow(panSlider);
    placeRow(sendASlider);
    placeRow(sendBSlider);

    {
        auto tRow = area.removeFromTop(22);
        tRow.removeFromLeft(46);
        tempoModeBox.setBounds(tRow);
        area.removeFromTop(5);
    }

    addDeviceBtn.setBounds(area.removeFromTop(24));
    area.removeFromTop(6);

    // Reserve bottom section for Chord Assistant
    auto chordArea = area.removeFromBottom(162);
    insertsArea = area;

    chordHeaderArea = chordArea.removeFromTop(22);
    chordArea.removeFromTop(4);
    dropProgBtn.setBounds(chordArea.removeFromBottom(26));
    chordArea.removeFromBottom(6);

    // 2 columns x 4 rows grid of chord pads
    const int cols = 2;
    const int rows = 4;
    const int cellW = (chordArea.getWidth() - 4) / cols;
    const int cellH = (chordArea.getHeight() - (rows - 1) * 4) / rows;
    for (int i = 0; i < 7; ++i)
    {
        const int r = i / cols;
        const int c = i % cols;
        chordButtons[static_cast<size_t>(i)].setBounds(
            chordArea.getX() + c * (cellW + 4),
            chordArea.getY() + r * (cellH + 4),
            cellW, cellH);
    }
}

void InspectorPanel::paint(juce::Graphics& g)
{
    g.fillAll(theme::bgPanel);
    g.setColour(theme::borderSubtle);
    g.fillRect(getWidth() - 1, 0, 1, getHeight());

    juce::Colour trkCol = theme::accentCyan;
    juce::String typeLabel = "MIDI";
    if (selectedTrack >= 0 && selectedTrack < static_cast<int>(cachedProject.tracks.size()))
    {
        const auto& t = cachedProject.tracks[static_cast<size_t>(selectedTrack)];
        trkCol = t.colour;
        switch (t.type)
        {
            case TrackType::Drum:   typeLabel = "DRUM"; break;
            case TrackType::Guitar: typeLabel = "AMP / GTR"; break;
            case TrackType::Audio:  typeLabel = "AUDIO"; break;
            case TrackType::Midi:   typeLabel = "SYNTH"; break;
            case TrackType::Bus:    typeLabel = "BUS"; break;
            case TrackType::Fx:     typeLabel = "FX"; break;
            case TrackType::Vca:    typeLabel = "VCA"; break;
            case TrackType::Aux:    typeLabel = "AUX"; break;
        }
    }

    // Top color accent strip + title (use local copy so headerArea is never mutated on repaint!)
    auto hdr = headerArea;
    g.setColour(trkCol);
    g.fillRoundedRectangle(static_cast<float>(hdr.getX()), static_cast<float>(hdr.getY() + 3), 4.0f, static_cast<float>(hdr.getHeight() - 6), 2.0f);
    auto badge = hdr.removeFromRight(66).reduced(0, 3);
    g.setColour(theme::textPrimary);
    g.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
    g.drawText("CHANNEL OVERVIEW", hdr.withTrimmedLeft(10), juce::Justification::centredLeft, true);

    g.setColour(trkCol.withAlpha(0.22f));
    g.fillRoundedRectangle(badge.toFloat(), 3.0f);
    g.setColour(trkCol);
    g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
    g.drawText(typeLabel, badge, juce::Justification::centred, false);

    // Parameter labels aligned with sliders
    auto drawParamLabel = [&](const juce::Component& comp, const juce::String& lbl, const juce::Colour& col) {
        g.setColour(col);
        g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
        g.drawText(lbl, 8, comp.getY(), 44, comp.getHeight(), juce::Justification::centredLeft, false);
    };
    drawParamLabel(volSlider, "Vol", theme::textSecondary);
    drawParamLabel(trimSlider, "Trim", theme::accentAmber);
    drawParamLabel(panSlider, "Pan", theme::textSecondary);
    drawParamLabel(sendASlider, "Verb A", theme::textSecondary);
    drawParamLabel(sendBSlider, "Dly B", theme::textSecondary);
    drawParamLabel(tempoModeBox, "Tempo", theme::accentCyan);

    // Inserts Chain Summary box
    if (insertsArea.getHeight() > 28)
    {
        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(insertsArea.toFloat(), 4.0f);
        g.setColour(theme::borderSubtle);
        g.drawRoundedRectangle(insertsArea.toFloat(), 4.0f, 1.0f);

        auto r = insertsArea.reduced(6, 4);
        g.setColour(theme::textMuted);
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        g.drawText("INSERT RACK", r.removeFromTop(14), juce::Justification::centredLeft, false);

        if (selectedTrack >= 0 && selectedTrack < static_cast<int>(cachedProject.tracks.size()))
        {
            const auto& devs = cachedProject.tracks[static_cast<size_t>(selectedTrack)].devices;
            for (size_t i = 0; i < devs.size() && r.getHeight() >= 18; ++i)
            {
                auto row = r.removeFromTop(18);
                g.setColour(devs[i].bypassed ? theme::textMuted : theme::accentCyan);
                g.fillEllipse(static_cast<float>(row.getX()), static_cast<float>(row.getCentreY() - 3), 6.0f, 6.0f);
                g.setColour(devs[i].bypassed ? theme::textMuted : theme::textPrimary);
                g.setFont(juce::Font(juce::FontOptions(11.0f)));
                g.drawText(devs[i].name, row.withTrimmedLeft(12), juce::Justification::centredLeft, true);
            }
        }
    }

    // Chord Assistant Header
    g.setColour(theme::accentAmber);
    g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
    const auto keyStr = MusicTheory::getNoteName(cachedProject.keyRoot) + " " + MusicTheory::getScaleName(cachedProject.keyScale);
    g.drawText("CHORD ASSISTANT  |  " + keyStr, chordHeaderArea, juce::Justification::centredLeft, true);
}

} // namespace sluga
