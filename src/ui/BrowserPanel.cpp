#include "ui/BrowserPanel.h"
#include "dsp/Effects.h"
#include "dsp/Instruments.h"
#include "ui/SlugaLookAndFeel.h"

namespace sluga
{

BrowserPanel::BrowserPanel(AudioEngine& engine) : audioEngine(engine)
{
    searchBox.setTextToShowWhenEmpty("Search instruments, amps, FX, VST3...", theme::textMuted);
    searchBox.onTextChange = [this] { rebuildFilteredList(); };
    addAndMakeVisible(searchBox);

    static const char* kCats[5] = { "All", "Inst", "Amp", "FX", "VST3" };
    for (int i = 0; i < 5; ++i)
    {
        catBtns[static_cast<size_t>(i)].setButtonText(kCats[i]);
        catBtns[static_cast<size_t>(i)].setColour(juce::TextButton::buttonOnColourId, theme::accentCyan);
        catBtns[static_cast<size_t>(i)].onClick = [this, i] {
            activeCategory = i;
            for (int j = 0; j < 5; ++j)
                catBtns[static_cast<size_t>(j)].setToggleState(j == activeCategory, juce::dontSendNotification);
            rebuildFilteredList();
        };
        addAndMakeVisible(catBtns[static_cast<size_t>(i)]);
    }
    catBtns[0].setToggleState(true, juce::dontSendNotification);

    listBox.setModel(this);
    listBox.setRowHeight(36);
    listBox.setColour(juce::ListBox::backgroundColourId, theme::bgDarkest);
    listBox.setColour(juce::ListBox::outlineColourId, theme::borderSubtle);
    addAndMakeVisible(listBox);

    loadSelectedBtn.setColour(juce::TextButton::buttonColourId, theme::accentAmber.withAlpha(0.26f));
    loadSelectedBtn.onClick = [this] {
        const int row = listBox.getSelectedRow();
        if (row >= 0)
            activateEntry(row);
    };
    addAndMakeVisible(loadSelectedBtn);

    scanVstBtn.setColour(juce::TextButton::buttonColourId, theme::bgElevated);
    scanVstBtn.onClick = [this] {
        if (onInfoStatus) onInfoStatus("Scanning system VST3 plugin folders...");
        audioEngine.getPluginHost().scanDefaultVst3Directories();
        refreshItems();
        const auto count = audioEngine.getPluginHost().getAvailablePlugins().size();
        if (onInfoStatus) onInfoStatus("VST3 scan complete: " + juce::String(count) + " plugin(s) available.");
    };
    addAndMakeVisible(scanVstBtn);

    refreshItems();
}

void BrowserPanel::refreshItems()
{
    allEntries.clear();

    // Instruments + Presets
    const auto& synthPresets = SlugaPolySynth::getFactoryPresets();
    for (size_t i = 0; i < synthPresets.size(); ++i)
    {
        allEntries.push_back({
            synthPresets[i].name, "Inst", "Sluga PolySynth Preset",
            DeviceType::PolySynth, static_cast<int>(i), {}, theme::accentViolet
        });
    }

    const auto kits = ImpactDrumRack::getKitNames();
    for (int i = 0; i < kits.size(); ++i)
    {
        allEntries.push_back({
            kits[i] + " Kit", "Inst", "Impact Drum Rack",
            DeviceType::DrumRack, i, {}, theme::accentAmber
        });
    }

    // Fender Studio Pro inspired Guitar & Bass Amps
    const auto amps = FenderAmpSim::getAmpModelNames();
    for (int i = 0; i < amps.size(); ++i)
    {
        allEntries.push_back({
            amps[i], "Amp", "Twin & Tweed Amp + Cab Sim",
            DeviceType::FenderAmp, i, {}, theme::accentGreen
        });
    }

    // Native Studio Audio FX
    allEntries.push_back({ "Pro EQ 4-Band", "FX", "Parametric EQ + Live FFT", DeviceType::ParametricEQ, -1, {}, theme::accentCyan });
    allEntries.push_back({ "Studio Comp", "FX", "VCA Dynamics Compressor", DeviceType::StudioCompressor, -1, {}, theme::accentCyan });
    allEntries.push_back({ "Studio Verb", "FX", "Algorithmic Studio Reverb", DeviceType::StudioVerb, -1, {}, theme::accentCyan });
    allEntries.push_back({ "Sync Stereo Delay", "FX", "Ping-Pong Tempo Delay", DeviceType::StereoDelay, -1, {}, theme::accentCyan });

    // Scanned VST3 Plugins
    for (const auto& desc : audioEngine.getPluginHost().getAvailablePlugins())
    {
        allEntries.push_back({
            desc.name, "VST3", desc.manufacturerName + (desc.isInstrument ? " | Instrument" : " | Effect"),
            DeviceType::Vst3Plugin, -1, desc.createIdentifierString(), juce::Colour(0xfff472b6)
        });
    }

    rebuildFilteredList();
}

void BrowserPanel::rebuildFilteredList()
{
    filteredEntries.clear();
    const auto query = searchBox.getText().trim().toLowerCase();
    static const char* kCatNames[5] = { "", "Inst", "Amp", "FX", "VST3" };
    const juce::String targetCat = kCatNames[std::clamp(activeCategory, 0, 4)];

    for (const auto& e : allEntries)
    {
        if (targetCat.isNotEmpty() && e.category != targetCat)
            continue;
        if (query.isNotEmpty() && !e.name.toLowerCase().contains(query) && !e.subtitle.toLowerCase().contains(query))
            continue;
        filteredEntries.push_back(e);
    }

    listBox.updateContent();
    if (!filteredEntries.empty() && listBox.getSelectedRow() < 0)
        listBox.selectRow(0);
    repaint();
}

int BrowserPanel::getNumRows()
{
    return static_cast<int>(filteredEntries.size());
}

void BrowserPanel::paintListBoxItem(int rowNumber, juce::Graphics& g, int width, int height, bool rowIsSelected)
{
    if (rowNumber < 0 || rowNumber >= static_cast<int>(filteredEntries.size()))
        return;

    const auto& item = filteredEntries[static_cast<size_t>(rowNumber)];
    if (rowIsSelected)
        g.fillAll(theme::bgElevated);
    else if (rowNumber % 2 == 1)
        g.fillAll(theme::bgPanel.withAlpha(0.45f));

    // Category color indicator bar
    g.setColour(item.tagColour);
    g.fillRoundedRectangle(4.0f, 6.0f, 3.0f, static_cast<float>(height - 12), 1.5f);

    g.setColour(theme::textPrimary);
    g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
    g.drawText(item.name, 14, 3, width - 58, 16, juce::Justification::centredLeft, true);

    g.setColour(theme::textSecondary);
    g.setFont(juce::Font(juce::FontOptions(10.0f)));
    g.drawText(item.subtitle, 14, 18, width - 58, 14, juce::Justification::centredLeft, true);

    // Tag pill
    auto tagRect = juce::Rectangle<float>(static_cast<float>(width - 42), 10.0f, 36.0f, 16.0f);
    g.setColour(item.tagColour.withAlpha(0.18f));
    g.fillRoundedRectangle(tagRect, 3.0f);
    g.setColour(item.tagColour);
    g.setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
    g.drawText(item.category, tagRect, juce::Justification::centred, false);
}

void BrowserPanel::listBoxItemDoubleClicked(int row, const juce::MouseEvent&)
{
    activateEntry(row);
}

void BrowserPanel::activateEntry(int row)
{
    if (row < 0 || row >= static_cast<int>(filteredEntries.size()))
        return;

    const auto entry = filteredEntries[static_cast<size_t>(row)];
    const int trkIdx = audioEngine.getSelectedTrackIndex();

    audioEngine.mutateProject([&](Project& p) {
        if (trkIdx < 0 || trkIdx >= static_cast<int>(p.tracks.size()))
            return;
        auto& devs = p.tracks[static_cast<size_t>(trkIdx)].devices;

        DeviceState dev = DeviceState::makeDefault(entry.deviceType);
        if (entry.deviceType == DeviceType::PolySynth && entry.presetIdx >= 0)
        {
            SlugaPolySynth::applyPreset(dev, entry.presetIdx);
            // Replace existing PolySynth if present, otherwise insert at front
            for (auto& existing : devs)
            {
                if (existing.type == DeviceType::PolySynth)
                {
                    existing.presetIndex = dev.presetIndex;
                    existing.params = dev.params;
                    return;
                }
            }
            devs.insert(devs.begin(), std::move(dev));
            return;
        }

        if (entry.deviceType == DeviceType::DrumRack && entry.presetIdx >= 0)
        {
            dev.setParam("kit", static_cast<float>(entry.presetIdx));
            for (auto& existing : devs)
            {
                if (existing.type == DeviceType::DrumRack)
                {
                    existing.setParam("kit", static_cast<float>(entry.presetIdx));
                    return;
                }
            }
            devs.insert(devs.begin(), std::move(dev));
            return;
        }

        if (entry.deviceType == DeviceType::FenderAmp && entry.presetIdx >= 0)
        {
            dev.setParam("model", static_cast<float>(entry.presetIdx));
            dev.setParam("cabModel", entry.presetIdx == 4 ? 3.0f : (entry.presetIdx >= 2 ? 2.0f : 1.0f));
        }
        else if (entry.deviceType == DeviceType::Vst3Plugin)
        {
            dev.name = entry.name;
            dev.pluginIdentifier = entry.pluginId;
        }

        devs.push_back(std::move(dev));
    });

    if (onInfoStatus)
        onInfoStatus("Loaded '" + entry.name + "' onto selected track");
    if (onProjectChanged)
        onProjectChanged();
}

void BrowserPanel::resized()
{
    auto area = getLocalBounds().reduced(8);
    area.removeFromTop(22); // header
    searchBox.setBounds(area.removeFromTop(24));
    area.removeFromTop(6);

    auto catRow = area.removeFromTop(22);
    const int cw = (catRow.getWidth() - 12) / 5;
    for (int i = 0; i < 5; ++i)
    {
        catBtns[static_cast<size_t>(i)].setBounds(catRow.removeFromLeft(cw));
        if (i < 4) catRow.removeFromLeft(3);
    }
    area.removeFromTop(6);

    auto foot = area.removeFromBottom(26);
    loadSelectedBtn.setBounds(foot.removeFromLeft(foot.getWidth() - 84));
    foot.removeFromLeft(4);
    scanVstBtn.setBounds(foot);
    area.removeFromBottom(6);

    listBox.setBounds(area);
}

void BrowserPanel::paint(juce::Graphics& g)
{
    g.fillAll(theme::bgPanel);
    g.setColour(theme::borderSubtle);
    g.fillRect(0, 0, 1, getHeight());

    g.setColour(theme::textPrimary);
    g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
    g.drawText("SMART BROWSER", 10, 8, getWidth() - 20, 18, juce::Justification::centredLeft, false);
}

} // namespace sluga
