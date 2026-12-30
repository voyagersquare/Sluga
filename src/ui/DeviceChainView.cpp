#include "ui/DeviceChainView.h"
#include "dsp/Effects.h"
#include "dsp/Instruments.h"
#include "ui/SlugaLookAndFeel.h"

#include <cmath>

namespace sluga
{

// =============================================================================
// DeviceCard: self-contained visual & control module inside horizontal chain
// =============================================================================
class DeviceChainView::DeviceCard : public juce::Component
{
public:
    DeviceCard(AudioEngine& eng, int trackIdx, int devIdx, const DeviceState& state,
               std::function<void()> onChangedCb, std::function<void(const juce::String&)> onStatusCb)
        : engine(eng), trackIndex(trackIdx), deviceIndex(devIdx), deviceState(state),
          onChanged(std::move(onChangedCb)), onStatus(std::move(onStatusCb))
    {
        bypassBtn.setClickingTogglesState(true);
        bypassBtn.setToggleState(!state.bypassed, juce::dontSendNotification);
        bypassBtn.setColour(juce::TextButton::buttonOnColourId, getAccentColour());
        bypassBtn.onClick = [this] {
            const bool active = bypassBtn.getToggleState();
            deviceState.bypassed = !active;
            engine.mutateProject([this, active](Project& p) {
                if (trackIndex < static_cast<int>(p.tracks.size()))
                {
                    auto& devs = p.tracks[static_cast<size_t>(trackIndex)].devices;
                    if (deviceIndex < static_cast<int>(devs.size()))
                        devs[static_cast<size_t>(deviceIndex)].bypassed = !active;
                }
            }, false);
            if (onChanged) onChanged();
        };
        addAndMakeVisible(bypassBtn);

        removeBtn.setColour(juce::TextButton::buttonColourId, theme::bgDarkest);
        removeBtn.onClick = [this] {
            const auto devId = deviceState.id;
            engine.getPluginHost().removeInstance(devId);
            engine.mutateProject([this](Project& p) {
                if (trackIndex < static_cast<int>(p.tracks.size()))
                {
                    auto& devs = p.tracks[static_cast<size_t>(trackIndex)].devices;
                    if (deviceIndex < static_cast<int>(devs.size()))
                        devs.erase(devs.begin() + deviceIndex);
                }
            });
            if (onChanged) onChanged();
        };
        addAndMakeVisible(removeBtn);

        buildControlsForType();
    }

    int getPreferredWidth() const
    {
        switch (deviceState.type)
        {
            case DeviceType::PolySynth:        return 356;
            case DeviceType::DrumRack:         return 336;
            case DeviceType::FenderAmp:        return 332;
            case DeviceType::ParametricEQ:     return 348;
            case DeviceType::StudioCompressor: return 244;
            case DeviceType::StudioVerb:       return 204;
            case DeviceType::StereoDelay:      return 236;
            case DeviceType::LatencyDelay:     return 184;
            case DeviceType::Vst3Plugin:       return 206;
        }
        return 220;
    }

    void updateTelemetry(const EngineTelemetry& tel, const std::array<float, AudioEngine::kFftSize / 2>& spec)
    {
        if (trackIndex >= 0 && trackIndex < static_cast<int>(tel.trackMeters.size()))
            compGrDb = tel.trackMeters[static_cast<size_t>(trackIndex)].compGrDb;
        spectrum = spec;
        if (deviceState.type == DeviceType::ParametricEQ || deviceState.type == DeviceType::StudioCompressor)
            repaint();
    }

    void paint(juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat().reduced(2.0f);
        const auto accent = getAccentColour();

        // Card shell (warm tweed tint for FenderAmp!)
        const auto bg = (deviceState.type == DeviceType::FenderAmp)
            ? juce::Colour(0xff1e1b17)
            : theme::bgCard;
        g.setColour(bg);
        g.fillRoundedRectangle(b, 6.0f);

        // Header bar
        auto hdr = b.removeFromTop(26.0f);
        g.setColour(deviceState.bypassed ? theme::bgSurface : accent.withAlpha(0.18f));
        g.fillRoundedRectangle(hdr, 5.0f);
        g.setColour(deviceState.bypassed ? theme::textMuted : accent);
        g.fillRect(hdr.getX(), hdr.getY() + 2.0f, 3.0f, hdr.getHeight() - 4.0f);

        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
        g.drawText(deviceState.name, hdr.toNearestInt().withTrimmedLeft(30).withTrimmedRight(26),
                   juce::Justification::centredLeft, true);

        g.setColour(theme::borderStrong);
        g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(2.0f), 6.0f, 1.0f);

        // Custom visualizers per device type
        if (deviceState.type == DeviceType::ParametricEQ && vizArea.getWidth() > 20)
            paintEqVisualizer(g);
        else if (deviceState.type == DeviceType::StudioCompressor && vizArea.getWidth() > 10)
            paintCompGrMeter(g);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced(6);
        auto hdr = area.removeFromTop(22);
        bypassBtn.setBounds(hdr.removeFromLeft(20).reduced(1));
        removeBtn.setBounds(hdr.removeFromRight(20).reduced(1));
        area.removeFromTop(6);

        if (primaryCombo)
        {
            auto topRow = area.removeFromTop(22);
            if (secondaryCombo)
            {
                primaryCombo->setBounds(topRow.removeFromLeft(topRow.getWidth() / 2 - 2));
                topRow.removeFromLeft(4);
                secondaryCombo->setBounds(topRow);
            }
            else
            {
                primaryCombo->setBounds(topRow);
            }
            area.removeFromTop(6);
        }

        if (deviceState.type == DeviceType::ParametricEQ)
        {
            vizArea = area.removeFromTop(74);
            area.removeFromTop(4);
        }
        else if (deviceState.type == DeviceType::StudioCompressor)
        {
            vizArea = area.removeFromRight(28);
            area.removeFromRight(4);
        }
        else if (deviceState.type == DeviceType::DrumRack)
        {
            auto padArea = area.removeFromLeft(168);
            area.removeFromLeft(6);
            const int pw = (padArea.getWidth() - 4) / 2;
            const int ph = (padArea.getHeight() - 9) / 4;
            for (size_t i = 0; i < padButtons.size(); ++i)
            {
                const int r = static_cast<int>(i) / 2;
                const int c = static_cast<int>(i) % 2;
                padButtons[i]->setBounds(padArea.getX() + c * (pw + 4), padArea.getY() + r * (ph + 3), pw, ph);
            }
        }
        else if (deviceState.type == DeviceType::Vst3Plugin && openVstBtn)
        {
            openVstBtn->setBounds(area.withSizeKeepingCentre(148, 34));
            return;
        }

        // Lay out rotary knobs cleanly in rows of 4 (or 3)
        const int count = static_cast<int>(knobs.size());
        if (count > 0)
        {
            const int cols = (count <= 3) ? count : ((count <= 4) ? 4 : ((count <= 6) ? 3 : 4));
            const int rows = (count + cols - 1) / cols;
            const int cellW = area.getWidth() / std::max(1, cols);
            const int cellH = area.getHeight() / std::max(1, rows);

            for (int i = 0; i < count; ++i)
            {
                const int r = i / cols;
                const int c = i % cols;
                auto cell = juce::Rectangle<int>(area.getX() + c * cellW, area.getY() + r * cellH, cellW, cellH);
                knobLabels[static_cast<size_t>(i)]->setBounds(cell.removeFromBottom(14));
                knobs[static_cast<size_t>(i)]->setBounds(cell.reduced(2));
            }
        }
    }

private:
    juce::Colour getAccentColour() const
    {
        switch (deviceState.type)
        {
            case DeviceType::PolySynth:        return theme::accentViolet;
            case DeviceType::DrumRack:         return theme::accentAmber;
            case DeviceType::FenderAmp:        return juce::Colour(0xffe09f3e); // Vintage Fender Tweed Gold
            case DeviceType::ParametricEQ:     return theme::accentCyan;
            case DeviceType::StudioCompressor: return theme::accentGreen;
            case DeviceType::StudioVerb:       return juce::Colour(0xff60a5fa);
            case DeviceType::StereoDelay:      return juce::Colour(0xff2dd4bf);
            case DeviceType::LatencyDelay:     return theme::accentCyan;
            case DeviceType::Vst3Plugin:       return juce::Colour(0xfff472b6);
        }
        return theme::accentCyan;
    }

    void addKnob(const juce::String& paramKey, const juce::String& label, double minV, double maxV, double step, double skew = 1.0)
    {
        auto s = std::make_unique<juce::Slider>();
        s->setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        s->setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        s->setRange(minV, maxV, step);
        if (std::abs(skew - 1.0) > 1e-4) s->setSkewFactor(skew);
        s->setValue(deviceState.getParam(paramKey, static_cast<float>((minV + maxV) * 0.5)), juce::dontSendNotification);
        s->setColour(juce::Slider::rotarySliderFillColourId, getAccentColour());
        s->onValueChange = [this, paramKey, ptr = s.get()] {
            const float val = static_cast<float>(ptr->getValue());
            deviceState.setParam(paramKey, val);
            engine.mutateProject([this, paramKey, val](Project& p) {
                if (trackIndex < static_cast<int>(p.tracks.size()))
                {
                    auto& devs = p.tracks[static_cast<size_t>(trackIndex)].devices;
                    if (deviceIndex < static_cast<int>(devs.size()))
                        devs[static_cast<size_t>(deviceIndex)].setParam(paramKey, val);
                }
            }, false);
            if (deviceState.type == DeviceType::ParametricEQ)
                repaint();
        };
        addAndMakeVisible(*s);
        knobs.push_back(std::move(s));

        auto l = std::make_unique<juce::Label>("", label);
        l->setJustificationType(juce::Justification::centred);
        l->setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
        l->setColour(juce::Label::textColourId, theme::textSecondary);
        addAndMakeVisible(*l);
        knobLabels.push_back(std::move(l));
    }

    void buildControlsForType()
    {
        switch (deviceState.type)
        {
            case DeviceType::PolySynth:
            {
                primaryCombo = std::make_unique<juce::ComboBox>();
                const auto& presets = SlugaPolySynth::getFactoryPresets();
                for (size_t i = 0; i < presets.size(); ++i)
                    primaryCombo->addItem(presets[i].name, static_cast<int>(i) + 1);
                primaryCombo->setSelectedId(deviceState.presetIndex + 1, juce::dontSendNotification);
                primaryCombo->onChange = [this] {
                    const int idx = primaryCombo->getSelectedId() - 1;
                    engine.mutateProject([this, idx](Project& p) {
                        if (trackIndex < static_cast<int>(p.tracks.size()))
                        {
                            auto& devs = p.tracks[static_cast<size_t>(trackIndex)].devices;
                            if (deviceIndex < static_cast<int>(devs.size()))
                                SlugaPolySynth::applyPreset(devs[static_cast<size_t>(deviceIndex)], idx);
                        }
                    });
                    if (onChanged) onChanged();
                };
                addAndMakeVisible(*primaryCombo);

                secondaryCombo = std::make_unique<juce::ComboBox>();
                secondaryCombo->addItemList({ "Sine", "Saw", "Square", "Triangle", "SuperSaw" }, 1);
                secondaryCombo->setSelectedId(static_cast<int>(deviceState.getParam("osc1Wave", 1.0f)) + 1, juce::dontSendNotification);
                secondaryCombo->onChange = [this] {
                    const float w = static_cast<float>(secondaryCombo->getSelectedId() - 1);
                    deviceState.setParam("osc1Wave", w);
                    engine.mutateProject([this, w](Project& p) {
                        if (trackIndex < static_cast<int>(p.tracks.size()) && deviceIndex < static_cast<int>(p.tracks[static_cast<size_t>(trackIndex)].devices.size()))
                            p.tracks[static_cast<size_t>(trackIndex)].devices[static_cast<size_t>(deviceIndex)].setParam("osc1Wave", w);
                    }, false);
                };
                addAndMakeVisible(*secondaryCombo);

                addKnob("cutoff", "Cutoff", 80.0, 16000.0, 1.0, 0.35);
                addKnob("resonance", "Reso", 0.0, 0.90, 0.01);
                addKnob("detune", "Detune", 0.0, 1.0, 0.01);
                addKnob("subLevel", "Sub", 0.0, 1.0, 0.01);
                addKnob("attack", "Attack", 0.002, 1.5, 0.002, 0.4);
                addKnob("decay", "Decay", 0.02, 2.5, 0.01, 0.5);
                addKnob("sustain", "Sust", 0.0, 1.0, 0.01);
                addKnob("release", "Rel", 0.02, 3.0, 0.01, 0.5);
                break;
            }

            case DeviceType::DrumRack:
            {
                primaryCombo = std::make_unique<juce::ComboBox>();
                primaryCombo->addItemList(ImpactDrumRack::getKitNames(), 1);
                primaryCombo->setSelectedId(static_cast<int>(deviceState.getParam("kit", 0.0f)) + 1, juce::dontSendNotification);
                primaryCombo->onChange = [this] {
                    const float k = static_cast<float>(primaryCombo->getSelectedId() - 1);
                    deviceState.setParam("kit", k);
                    engine.mutateProject([this, k](Project& p) {
                        if (trackIndex < static_cast<int>(p.tracks.size()) && deviceIndex < static_cast<int>(p.tracks[static_cast<size_t>(trackIndex)].devices.size()))
                            p.tracks[static_cast<size_t>(trackIndex)].devices[static_cast<size_t>(deviceIndex)].setParam("kit", k);
                    }, false);
                };
                addAndMakeVisible(*primaryCombo);

                const auto& names = StepPattern::getRowNames();
                const auto& pitches = StepPattern::getRowMidiPitches();
                for (size_t i = 0; i < kNumDrumRows; ++i)
                {
                    auto pb = std::make_unique<juce::TextButton>(names[i]);
                    pb->setColour(juce::TextButton::buttonColourId, theme::bgElevated);
                    pb->onClick = [this, pitch = pitches[i]] {
                        engine.sendLiveNoteOn(trackIndex, pitch, 0.92f);
                    };
                    addAndMakeVisible(*pb);
                    padButtons.push_back(std::move(pb));
                }

                addKnob("punch", "Punch", 0.0, 1.0, 0.01);
                addKnob("tone", "Tone", 0.0, 1.0, 0.01);
                addKnob("decay", "Decay", 0.0, 1.0, 0.01);
                addKnob("drive", "Drive", 0.0, 1.0, 0.01);
                break;
            }

            case DeviceType::FenderAmp:
            {
                primaryCombo = std::make_unique<juce::ComboBox>();
                primaryCombo->addItemList(FenderAmpSim::getAmpModelNames(), 1);
                primaryCombo->setSelectedId(static_cast<int>(deviceState.getParam("model", 0.0f)) + 1, juce::dontSendNotification);
                primaryCombo->onChange = [this] {
                    const float m = static_cast<float>(primaryCombo->getSelectedId() - 1);
                    deviceState.setParam("model", m);
                    engine.mutateProject([this, m](Project& p) {
                        if (trackIndex < static_cast<int>(p.tracks.size()) && deviceIndex < static_cast<int>(p.tracks[static_cast<size_t>(trackIndex)].devices.size()))
                            p.tracks[static_cast<size_t>(trackIndex)].devices[static_cast<size_t>(deviceIndex)].setParam("model", m);
                    }, false);
                };
                addAndMakeVisible(*primaryCombo);

                secondaryCombo = std::make_unique<juce::ComboBox>();
                secondaryCombo->addItemList(FenderAmpSim::getCabModelNames(), 1);
                secondaryCombo->setSelectedId(static_cast<int>(deviceState.getParam("cabModel", 1.0f)) + 1, juce::dontSendNotification);
                secondaryCombo->onChange = [this] {
                    const float c = static_cast<float>(secondaryCombo->getSelectedId() - 1);
                    deviceState.setParam("cabModel", c);
                    engine.mutateProject([this, c](Project& p) {
                        if (trackIndex < static_cast<int>(p.tracks.size()) && deviceIndex < static_cast<int>(p.tracks[static_cast<size_t>(trackIndex)].devices.size()))
                            p.tracks[static_cast<size_t>(trackIndex)].devices[static_cast<size_t>(deviceIndex)].setParam("cabModel", c);
                    }, false);
                };
                addAndMakeVisible(*secondaryCombo);

                addKnob("gain", "Gain", 0.0, 1.0, 0.01);
                addKnob("bass", "Bass", 0.0, 1.0, 0.01);
                addKnob("mid", "Mid", 0.0, 1.0, 0.01);
                addKnob("treble", "Treble", 0.0, 1.0, 0.01);
                addKnob("presence", "Pres", 0.0, 1.0, 0.01);
                addKnob("springVerb", "Spring", 0.0, 1.0, 0.01);
                addKnob("master", "Master", 0.0, 1.2, 0.01);
                break;
            }

            case DeviceType::ParametricEQ:
                addKnob("lowGain", "Low dB", -15.0, 15.0, 0.2);
                addKnob("lmGain", "LoMid", -15.0, 15.0, 0.2);
                addKnob("hmGain", "HiMid", -15.0, 15.0, 0.2);
                addKnob("highGain", "High dB", -15.0, 15.0, 0.2);
                break;

            case DeviceType::StudioCompressor:
                addKnob("threshold", "Thresh", -48.0, 0.0, 0.5);
                addKnob("ratio", "Ratio", 1.0, 16.0, 0.2);
                addKnob("attackMs", "Attack", 1.0, 120.0, 1.0);
                addKnob("releaseMs", "Rel", 20.0, 600.0, 5.0);
                addKnob("makeupDb", "Makeup", -4.0, 14.0, 0.2);
                addKnob("mix", "Mix", 0.0, 1.0, 0.01);
                break;

            case DeviceType::StudioVerb:
                addKnob("size", "Size", 0.05, 0.98, 0.01);
                addKnob("damping", "Damp", 0.0, 1.0, 0.01);
                addKnob("width", "Width", 0.0, 1.0, 0.01);
                addKnob("mix", "Mix", 0.0, 1.0, 0.01);
                break;

            case DeviceType::StereoDelay:
            {
                primaryCombo = std::make_unique<juce::ComboBox>();
                primaryCombo->addItemList(StereoDelay::getDivisionNames(), 1);
                primaryCombo->setSelectedId(static_cast<int>(deviceState.getParam("divL", 2.0f)) + 1, juce::dontSendNotification);
                primaryCombo->onChange = [this] {
                    const float v = static_cast<float>(primaryCombo->getSelectedId() - 1);
                    engine.mutateProject([this, v](Project& p) {
                        if (trackIndex < static_cast<int>(p.tracks.size()) && deviceIndex < static_cast<int>(p.tracks[static_cast<size_t>(trackIndex)].devices.size()))
                            p.tracks[static_cast<size_t>(trackIndex)].devices[static_cast<size_t>(deviceIndex)].setParam("divL", v);
                    }, false);
                };
                addAndMakeVisible(*primaryCombo);

                secondaryCombo = std::make_unique<juce::ComboBox>();
                secondaryCombo->addItemList(StereoDelay::getDivisionNames(), 1);
                secondaryCombo->setSelectedId(static_cast<int>(deviceState.getParam("divR", 3.0f)) + 1, juce::dontSendNotification);
                secondaryCombo->onChange = [this] {
                    const float v = static_cast<float>(secondaryCombo->getSelectedId() - 1);
                    engine.mutateProject([this, v](Project& p) {
                        if (trackIndex < static_cast<int>(p.tracks.size()) && deviceIndex < static_cast<int>(p.tracks[static_cast<size_t>(trackIndex)].devices.size()))
                            p.tracks[static_cast<size_t>(trackIndex)].devices[static_cast<size_t>(deviceIndex)].setParam("divR", v);
                    }, false);
                };
                addAndMakeVisible(*secondaryCombo);

                addKnob("feedback", "Fdbk", 0.0, 0.85, 0.01);
                addKnob("tone", "Tone", 600.0, 14000.0, 20.0, 0.4);
                addKnob("mix", "Mix", 0.0, 1.0, 0.01);
                break;
            }

            case DeviceType::LatencyDelay:
                addKnob("latencySamples", "PDC Smp", 0.0, 4096.0, 1.0);
                break;

            case DeviceType::Vst3Plugin:
            {
                openVstBtn = std::make_unique<juce::TextButton>("Open VST3 Editor");
                openVstBtn->setColour(juce::TextButton::buttonColourId, juce::Colour(0xfff472b6).withAlpha(0.28f));
                openVstBtn->onClick = [this] {
                    juce::String err;
                    auto inst = engine.getPluginHost().getOrCreateInstance(deviceState.id, deviceState.pluginIdentifier, 48000.0, 512, &err);
                    if (inst)
                        engine.getPluginHost().openPluginEditor(deviceState.id, deviceState.name);
                    else if (onStatus)
                        onStatus("VST3 Load Error: " + err);
                };
                addAndMakeVisible(*openVstBtn);
                break;
            }
        }
    }

    void paintEqVisualizer(juce::Graphics& g) const
    {
        auto r = vizArea.toFloat();
        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(r, 4.0f);

        // 0 dB center line
        g.setColour(theme::borderSubtle);
        g.drawHorizontalLine(static_cast<int>(r.getCentreY()), r.getX() + 2.0f, r.getRight() - 2.0f);

        // Live Master FFT Spectrum silhouette underneath
        juce::Path specPath;
        specPath.startNewSubPath(r.getX(), r.getBottom());
        const int bins = static_cast<int>(spectrum.size());
        for (int px = 0; px < vizArea.getWidth(); px += 3)
        {
            const float normX = static_cast<float>(px) / std::max(1.0f, r.getWidth());
            const int binIdx = std::clamp(static_cast<int>(std::pow(normX, 2.2f) * (bins - 1)), 1, bins - 1);
            const float mag = spectrum[static_cast<size_t>(binIdx)];
            specPath.lineTo(r.getX() + px, r.getBottom() - mag * (r.getHeight() - 4.0f));
        }
        specPath.lineTo(r.getRight(), r.getBottom());
        specPath.closeSubPath();
        g.setColour(theme::accentCyan.withAlpha(0.16f));
        g.fillPath(specPath);

        // True mathematical 4-band Parametric EQ magnitude curve
        juce::Path eqPath;
        for (int px = 0; px < vizArea.getWidth(); px += 2)
        {
            const double normX = static_cast<double>(px) / std::max(1.0, static_cast<double>(vizArea.getWidth() - 1));
            const double freq = 25.0 * std::pow(20000.0 / 25.0, normX);
            const float db = std::clamp(ParametricEQ::computeMagnitudeDb(deviceState, freq, 48000.0), -18.0f, 18.0f);
            const float y = r.getCentreY() - (db / 18.0f) * (r.getHeight() * 0.44f);
            if (px == 0) eqPath.startNewSubPath(r.getX() + px, y);
            else eqPath.lineTo(r.getX() + px, y);
        }
        g.setColour(theme::accentCyan);
        g.strokePath(eqPath, juce::PathStrokeType(1.8f));

        g.setColour(theme::borderSubtle);
        g.drawRoundedRectangle(r, 4.0f, 0.9f);
    }

    void paintCompGrMeter(juce::Graphics& g) const
    {
        auto r = vizArea.toFloat();
        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(r, 3.0f);

        const float normGr = std::clamp(compGrDb / 18.0f, 0.0f, 1.0f);
        const float h = (r.getHeight() - 18.0f) * normGr;
        if (h > 1.0f)
        {
            g.setColour(theme::accentAmber);
            g.fillRoundedRectangle(r.getX() + 3.0f, r.getY() + 14.0f, r.getWidth() - 6.0f, h, 2.0f);
        }

        g.setColour(theme::textMuted);
        g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
        g.drawText("GR", r.toNearestInt().withHeight(13), juce::Justification::centred, false);
        g.setColour(theme::borderSubtle);
        g.drawRoundedRectangle(r, 3.0f, 0.9f);
    }

    AudioEngine& engine;
    int trackIndex = 0;
    int deviceIndex = 0;
    DeviceState deviceState;
    std::function<void()> onChanged;
    std::function<void(const juce::String&)> onStatus;

    juce::TextButton bypassBtn { "O" };
    juce::TextButton removeBtn { "x" };
    std::unique_ptr<juce::ComboBox> primaryCombo;
    std::unique_ptr<juce::ComboBox> secondaryCombo;
    std::unique_ptr<juce::TextButton> openVstBtn;
    std::vector<std::unique_ptr<juce::Slider>> knobs;
    std::vector<std::unique_ptr<juce::Label>> knobLabels;
    std::vector<std::unique_ptr<juce::TextButton>> padButtons;

    juce::Rectangle<int> vizArea;
    float compGrDb = 0.0f;
    std::array<float, AudioEngine::kFftSize / 2> spectrum {};
};

// =============================================================================
// DeviceChainView
// =============================================================================
DeviceChainView::DeviceChainView(AudioEngine& engine) : audioEngine(engine)
{
    viewport.setViewedComponent(&rackContainer, false);
    viewport.setScrollBarsShown(false, true);
    addAndMakeVisible(viewport);

    addDeviceBtn.setColour(juce::TextButton::buttonColourId, theme::bgElevated);
    addDeviceBtn.onClick = [this] {
        juce::PopupMenu m;
        m.addItem(1, "Twin & Tweed Amp (Fender-style)");
        m.addItem(2, "Pro EQ 4-Band");
        m.addItem(3, "Studio Comp");
        m.addItem(4, "Studio Verb");
        m.addItem(5, "Sync Stereo Delay");
        m.addSeparator();
        m.addItem(6, "Sluga PolySynth");
        m.addItem(7, "Impact Drum Rack");
        m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&addDeviceBtn), [this](int c) {
            if (c <= 0) return;
            DeviceType dt = DeviceType::ParametricEQ;
            switch (c)
            {
                case 1: dt = DeviceType::FenderAmp; break;
                case 2: dt = DeviceType::ParametricEQ; break;
                case 3: dt = DeviceType::StudioCompressor; break;
                case 4: dt = DeviceType::StudioVerb; break;
                case 5: dt = DeviceType::StereoDelay; break;
                case 6: dt = DeviceType::PolySynth; break;
                case 7: dt = DeviceType::DrumRack; break;
                default: break;
            }
            audioEngine.mutateProject([this, dt](Project& p) {
                if (selectedTrack >= 0 && selectedTrack < static_cast<int>(p.tracks.size()))
                    p.tracks[static_cast<size_t>(selectedTrack)].devices.push_back(DeviceState::makeDefault(dt));
            });
            if (onProjectChanged) onProjectChanged();
        });
    };
    rackContainer.addAndMakeVisible(addDeviceBtn);
}

DeviceChainView::~DeviceChainView() = default;

void DeviceChainView::syncFromEngine(const Project& project, const EngineTelemetry& tel, int selectedTrackIdx)
{
    cachedProject = project;
    lastTelemetry = tel;
    selectedTrack = std::clamp(selectedTrackIdx, 0, std::max(0, static_cast<int>(project.tracks.size()) - 1));
    rebuildCardsIfNeeded();

    std::array<float, AudioEngine::kFftSize / 2> spec {};
    audioEngine.copySpectrumMagnitudes(spec);
    for (auto& c : cards)
        c->updateTelemetry(tel, spec);
}

void DeviceChainView::rebuildCardsIfNeeded()
{
    juce::String sig = juce::String(selectedTrack) + "|";
    if (selectedTrack >= 0 && selectedTrack < static_cast<int>(cachedProject.tracks.size()))
    {
        for (const auto& d : cachedProject.tracks[static_cast<size_t>(selectedTrack)].devices)
            sig += d.id + ":" + juce::String(static_cast<int>(d.type)) + ":" + juce::String(d.presetIndex) + ";";
    }

    if (sig == lastStructureSignature)
        return;

    lastStructureSignature = sig;
    cards.clear();

    if (selectedTrack >= 0 && selectedTrack < static_cast<int>(cachedProject.tracks.size()))
    {
        const auto& devs = cachedProject.tracks[static_cast<size_t>(selectedTrack)].devices;
        for (size_t i = 0; i < devs.size(); ++i)
        {
            auto card = std::make_unique<DeviceCard>(audioEngine, selectedTrack, static_cast<int>(i), devs[i],
                                                     onProjectChanged, onInfoStatus);
            rackContainer.addAndMakeVisible(*card);
            cards.push_back(std::move(card));
        }
    }
    resized();
}

void DeviceChainView::resized()
{
    viewport.setBounds(getLocalBounds());
    const int cardH = std::max(150, getHeight() - 14);
    int x = 6;
    for (auto& c : cards)
    {
        const int cw = c->getPreferredWidth();
        c->setBounds(x, 4, cw, cardH);
        x += cw + 6;
    }
    addDeviceBtn.setBounds(x + 4, (cardH - 36) / 2 + 4, 114, 36);
    rackContainer.setSize(std::max(getWidth(), x + 130), cardH + 8);
}

void DeviceChainView::paint(juce::Graphics& g)
{
    g.fillAll(theme::bgDarkest);
}

} // namespace sluga
