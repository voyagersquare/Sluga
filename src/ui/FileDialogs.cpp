#include "ui/FileDialogs.h"
#include "engine/AudioEngine.h"
#include "services/FileUtils.h"
#include "ui/SlugaLookAndFeel.h"

#include <juce_audio_utils/juce_audio_utils.h>

namespace sluga
{

namespace
{

void launchStyledDialog(const juce::String& title, juce::Component* ownedContent, bool resizable = false)
{
    juce::DialogWindow::LaunchOptions opts;
    opts.content.setOwned(ownedContent);
    opts.dialogTitle = title;
    opts.dialogBackgroundColour = theme::bgPanel;
    opts.escapeKeyTriggersCloseButton = true;
    opts.useNativeTitleBar = true;
    opts.resizable = resizable;
    opts.launchAsync();
}

void closeParentDialog(juce::Component* child)
{
    if (auto* dw = child->findParentComponentOfClass<juce::DialogWindow>())
        dw->exitModalState(0);
}

void styleLabel(juce::Label& l, const juce::String& text, bool bold = false)
{
    l.setText(text, juce::dontSendNotification);
    l.setColour(juce::Label::textColourId, bold ? theme::textPrimary : theme::textSecondary);
    l.setFont(juce::Font(juce::FontOptions(bold ? 12.5f : 11.5f, bold ? juce::Font::bold : juce::Font::plain)));
}

void populateSampleRateBox(juce::ComboBox& box, double currentSr)
{
    static constexpr double kRates[5] = { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 };
    box.addItem("44.1 kHz", 1);
    box.addItem("48.0 kHz", 2);
    box.addItem("88.2 kHz", 3);
    box.addItem("96.0 kHz", 4);
    box.addItem("192.0 kHz", 5);
    int sel = 2;
    for (int i = 0; i < 5; ++i)
        if (std::abs(currentSr - kRates[i]) < 100.0) sel = i + 1;
    box.setSelectedId(sel, juce::dontSendNotification);
}

double selectedSampleRateFromBox(const juce::ComboBox& box)
{
    static constexpr double kRates[5] = { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 };
    const int idx = std::clamp(box.getSelectedId() - 1, 0, 4);
    return kRates[idx];
}

void populateBitDepthBox(juce::ComboBox& box, int currentBits)
{
    box.addItem("16-bit PCM", 1);
    box.addItem("24-bit PCM", 2);
    box.addItem("32-bit Float", 3);
    box.setSelectedId(currentBits == 16 ? 1 : (currentBits == 32 ? 3 : 2), juce::dontSendNotification);
}

int selectedBitDepthFromBox(const juce::ComboBox& box)
{
    const int id = box.getSelectedId();
    return (id == 1) ? 16 : (id == 3 ? 32 : 24);
}

// =============================================================================
// 1. Unsaved Changes / Revert / Crash Recovery / Text Prompt Components
// =============================================================================
class UnsavedPromptContent : public juce::Component
{
public:
    UnsavedPromptContent(const juce::String& headline, const juce::String& body,
                         bool threeButtons, const juce::String& primaryLbl,
                         std::function<void(UnsavedChoice)> cb)
        : isThreeBtn(threeButtons), callback(std::move(cb))
    {
        styleLabel(titleLbl, headline, true);
        styleLabel(bodyLbl, body, false);
        bodyLbl.setJustificationType(juce::Justification::topLeft);
        addAndMakeVisible(titleLbl);
        addAndMakeVisible(bodyLbl);

        primaryBtn.setButtonText(primaryLbl);
        primaryBtn.setColour(juce::TextButton::buttonColourId, theme::accentAmber.withAlpha(0.35f));
        primaryBtn.onClick = [this] {
            auto f = callback;
            closeParentDialog(this);
            if (f) f(UnsavedChoice::Save);
        };
        addAndMakeVisible(primaryBtn);

        if (isThreeBtn)
        {
            dontSaveBtn.setButtonText("Don't Save");
            dontSaveBtn.setColour(juce::TextButton::buttonColourId, theme::accentRed.withAlpha(0.28f));
            dontSaveBtn.onClick = [this] {
                auto f = callback;
                closeParentDialog(this);
                if (f) f(UnsavedChoice::DontSave);
            };
            addAndMakeVisible(dontSaveBtn);
        }

        cancelBtn.setButtonText("Cancel");
        cancelBtn.onClick = [this] {
            auto f = callback;
            closeParentDialog(this);
            if (f) f(UnsavedChoice::Cancel);
        };
        addAndMakeVisible(cancelBtn);

        setSize(440, 156);
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(16);
        titleLbl.setBounds(a.removeFromTop(24));
        a.removeFromTop(6);
        auto btns = a.removeFromBottom(30);
        bodyLbl.setBounds(a);

        cancelBtn.setBounds(btns.removeFromRight(94));
        btns.removeFromRight(8);
        if (isThreeBtn)
        {
            dontSaveBtn.setBounds(btns.removeFromRight(104));
            btns.removeFromRight(8);
        }
        primaryBtn.setBounds(btns.removeFromRight(110));
    }

private:
    bool isThreeBtn = true;
    std::function<void(UnsavedChoice)> callback;
    juce::Label titleLbl, bodyLbl;
    juce::TextButton primaryBtn, dontSaveBtn, cancelBtn;
};

class TextInputContent : public juce::Component
{
public:
    TextInputContent(const juce::String& label, const juce::String& initialVal, const juce::String& okText,
                     std::function<void(const juce::String&)> cb)
        : callback(std::move(cb))
    {
        styleLabel(lbl, label, true);
        addAndMakeVisible(lbl);
        editor.setText(initialVal);
        editor.setSelectAllWhenFocused(true);
        addAndMakeVisible(editor);

        okBtn.setButtonText(okText);
        okBtn.setColour(juce::TextButton::buttonColourId, theme::accentCyan.withAlpha(0.32f));
        okBtn.onClick = [this] {
            const auto txt = editor.getText().trim();
            if (txt.isEmpty()) return;
            auto f = callback;
            closeParentDialog(this);
            if (f) f(txt);
        };
        cancelBtn.setButtonText("Cancel");
        cancelBtn.onClick = [this] { closeParentDialog(this); };
        addAndMakeVisible(okBtn);
        addAndMakeVisible(cancelBtn);
        setSize(410, 128);
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(16);
        lbl.setBounds(a.removeFromTop(22));
        a.removeFromTop(6);
        editor.setBounds(a.removeFromTop(26));
        auto row = a.removeFromBottom(28);
        cancelBtn.setBounds(row.removeFromRight(88));
        row.removeFromRight(8);
        okBtn.setBounds(row.removeFromRight(112));
    }

private:
    std::function<void(const juce::String&)> callback;
    juce::Label lbl;
    juce::TextEditor editor;
    juce::TextButton okBtn, cancelBtn;
};

// =============================================================================
// 2. New Project Dialog
// =============================================================================
class NewProjectContent : public juce::Component
{
public:
    NewProjectContent(const PreferencesManager& prefs, std::function<void(const NewProjectOptions&)> cb)
        : onCreate(std::move(cb))
    {
        const auto p = prefs.get();
        styleLabel(nameLbl, "Project Name:");
        styleLabel(locLbl, "Location:");
        styleLabel(srLbl, "Sample Rate:");
        styleLabel(bitLbl, "Bit Depth:");
        styleLabel(bpmLbl, "Tempo (BPM):");
        styleLabel(tsLbl, "Time Signature:");
        styleLabel(keyLbl, "Key & Scale:");
        styleLabel(infoLbl, "Creates project folder with Audio, MIDI, Backups, and Exports subfolders.");
        infoLbl.setColour(juce::Label::textColourId, theme::accentCyan);

        nameEd.setText("Nova Pjesma");
        locEd.setText(prefs.getDefaultProjectsRoot().getFullPathName());
        browseBtn.setButtonText("Browse...");
        browseBtn.onClick = [this] {
            chooser = std::make_unique<juce::FileChooser>("Odaberi mapu za novi projekt", juce::File(locEd.getText()));
            chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                [this](const juce::FileChooser& fc) {
                    if (fc.getResult().isDirectory())
                        locEd.setText(fc.getResult().getFullPathName());
                });
        };

        populateSampleRateBox(srBox, p.defaultSampleRate);
        populateBitDepthBox(bitBox, p.defaultBitDepth);

        bpmSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        bpmSlider.setRange(40.0, 260.0, 0.5);
        bpmSlider.setValue(120.0, juce::dontSendNotification);
        bpmSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);

        tsBox.addItemList({ "4/4", "3/4", "6/8", "5/4", "7/8", "2/4" }, 1);
        tsBox.setSelectedId(1, juce::dontSendNotification);

        for (int i = 0; i < 12; ++i)
            keyRootBox.addItem(MusicTheory::getNoteName(i), i + 1);
        keyRootBox.setSelectedId(1, juce::dontSendNotification);

        const auto scales = MusicTheory::getAllScales();
        for (size_t i = 0; i < scales.size(); ++i)
            keyScaleBox.addItem(MusicTheory::getScaleName(scales[i]), static_cast<int>(i) + 1);
        keyScaleBox.setSelectedId(2, juce::dontSendNotification); // Natural Minor

        createBtn.setButtonText("Create Project");
        createBtn.setColour(juce::TextButton::buttonColourId, theme::accentAmber.withAlpha(0.35f));
        createBtn.onClick = [this] {
            NewProjectOptions opts;
            opts.name = nameEd.getText().trim();
            if (opts.name.isEmpty()) opts.name = "Nova Pjesma";
            opts.parentDirectory = juce::File(locEd.getText().trim());
            opts.sampleRate = selectedSampleRateFromBox(srBox);
            opts.bitDepth = selectedBitDepthFromBox(bitBox);
            opts.bpm = bpmSlider.getValue();

            const auto ts = tsBox.getText();
            opts.timeSigNumerator = ts.upToFirstOccurrenceOf("/", false, false).getIntValue();
            opts.timeSigDenominator = ts.fromFirstOccurrenceOf("/", false, false).getIntValue();
            if (opts.timeSigNumerator <= 0) opts.timeSigNumerator = 4;
            if (opts.timeSigDenominator <= 0) opts.timeSigDenominator = 4;

            opts.keyRoot = keyRootBox.getSelectedId() - 1;
            const auto allScales = MusicTheory::getAllScales();
            const int sIdx = std::clamp(keyScaleBox.getSelectedId() - 1, 0, static_cast<int>(allScales.size()) - 1);
            opts.keyScale = allScales[static_cast<size_t>(sIdx)];

            auto f = onCreate;
            closeParentDialog(this);
            if (f) f(opts);
        };

        cancelBtn.setButtonText("Cancel");
        cancelBtn.onClick = [this] { closeParentDialog(this); };

        for (auto* c : std::initializer_list<juce::Component*> {
                 &nameLbl, &nameEd, &locLbl, &locEd, &browseBtn, &srLbl, &srBox,
                 &bitLbl, &bitBox, &bpmLbl, &bpmSlider, &tsLbl, &tsBox,
                 &keyLbl, &keyRootBox, &keyScaleBox, &infoLbl, &createBtn, &cancelBtn })
            addAndMakeVisible(*c);

        setSize(520, 344);
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(16);
        auto placeRow = [&](juce::Label& l, juce::Component& c, juce::Component* extra = nullptr) {
            auto r = a.removeFromTop(26);
            l.setBounds(r.removeFromLeft(120));
            if (extra)
            {
                extra->setBounds(r.removeFromRight(84));
                r.removeFromRight(6);
            }
            c.setBounds(r);
            a.removeFromTop(8);
        };

        placeRow(nameLbl, nameEd);
        placeRow(locLbl, locEd, &browseBtn);
        placeRow(srLbl, srBox);
        placeRow(bitLbl, bitBox);
        placeRow(bpmLbl, bpmSlider);
        placeRow(tsLbl, tsBox);

        auto kr = a.removeFromTop(26);
        keyLbl.setBounds(kr.removeFromLeft(120));
        keyRootBox.setBounds(kr.removeFromLeft(86));
        kr.removeFromLeft(6);
        keyScaleBox.setBounds(kr);
        a.removeFromTop(10);

        infoLbl.setBounds(a.removeFromTop(20));

        auto foot = a.removeFromBottom(30);
        cancelBtn.setBounds(foot.removeFromRight(92));
        foot.removeFromRight(8);
        createBtn.setBounds(foot.removeFromRight(132));
    }

private:
    std::function<void(const NewProjectOptions&)> onCreate;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Label nameLbl, locLbl, srLbl, bitLbl, bpmLbl, tsLbl, keyLbl, infoLbl;
    juce::TextEditor nameEd, locEd;
    juce::TextButton browseBtn, createBtn, cancelBtn;
    juce::ComboBox srBox, bitBox, tsBox, keyRootBox, keyScaleBox;
    juce::Slider bpmSlider;
};

// =============================================================================
// 3. Missing Assets Dialog (Audio Relink + Missing VST3 Report)
// =============================================================================
class MissingAssetsContent : public juce::Component, public juce::ListBoxModel
{
public:
    MissingAssetsContent(const OpenProjectResult& res, ProjectManager& pm, std::function<void()> onChangedCb)
        : projectManager(pm), onChanged(std::move(onChangedCb))
    {
        for (const auto& a : res.missingAudio)
            rows.push_back({ true, a.trackName + " / " + a.clipName, a.storedPath, false });
        for (const auto& p : res.missingPlugins)
            rows.push_back({ false, "VST3: " + p.deviceName + " (" + p.trackName + ")", p.pluginIdentifier, false });

        styleLabel(hdrLbl, "Projekt je otvoren, ali nedostaju sljedece datoteke ili pluginovi:", true);
        addAndMakeVisible(hdrLbl);

        listBox.setModel(this);
        listBox.setRowHeight(32);
        listBox.setColour(juce::ListBox::backgroundColourId, theme::bgDarkest);
        addAndMakeVisible(listBox);
        if (!rows.empty()) listBox.selectRow(0);

        locateBtn.setButtonText("Locate Audio File...");
        locateBtn.setColour(juce::TextButton::buttonColourId, theme::accentCyan.withAlpha(0.32f));
        locateBtn.onClick = [this] {
            const int r = listBox.getSelectedRow();
            if (r < 0 || r >= static_cast<int>(rows.size()) || !rows[static_cast<size_t>(r)].isAudio)
                return;

            const auto missingPath = rows[static_cast<size_t>(r)].detail;
            chooser = std::make_unique<juce::FileChooser>(
                "Pronadji nedostajucu audio datoteku",
                projectManager.getCurrentProjectDirectory(),
                "*.wav;*.aiff;*.aif;*.flac;*.ogg;*.mp3");
            chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                [this, r, missingPath](const juce::FileChooser& fc) {
                    const auto f = fc.getResult();
                    if (!f.existsAsFile()) return;
                    juce::String err;
                    if (projectManager.relinkMissingAudio(missingPath, f, err))
                    {
                        rows[static_cast<size_t>(r)].resolved = true;
                        rows[static_cast<size_t>(r)].detail = "Povezano: " + f.getFileName();
                        listBox.repaint();
                        if (onChanged) onChanged();
                    }
                    else
                    {
                        FileDialogs::showError("Greska pri povezivanju", err);
                    }
                });
        };

        closeBtn.setButtonText("Continue");
        closeBtn.onClick = [this] { closeParentDialog(this); };

        addAndMakeVisible(locateBtn);
        addAndMakeVisible(closeBtn);
        setSize(580, 340);
    }

    int getNumRows() override { return static_cast<int>(rows.size()); }
    void paintListBoxItem(int row, juce::Graphics& g, int w, int h, bool selected) override
    {
        if (row < 0 || row >= static_cast<int>(rows.size())) return;
        const auto& item = rows[static_cast<size_t>(row)];
        g.fillAll(selected ? theme::bgElevated : (row % 2 == 0 ? theme::bgDarkest : theme::bgPanel));

        g.setColour(item.resolved ? theme::accentGreen : (item.isAudio ? theme::accentAmber : theme::accentRed));
        g.fillRect(4, 5, 4, h - 10);

        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
        g.drawText(item.title, 14, 2, w - 20, 15, juce::Justification::centredLeft, true);

        g.setColour(item.resolved ? theme::accentGreen : theme::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(10.0f)));
        g.drawText(item.detail, 14, 16, w - 20, 14, juce::Justification::centredLeft, true);
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(14);
        hdrLbl.setBounds(a.removeFromTop(24));
        a.removeFromTop(6);
        auto foot = a.removeFromBottom(30);
        a.removeFromBottom(8);
        listBox.setBounds(a);
        closeBtn.setBounds(foot.removeFromRight(100));
        foot.removeFromRight(8);
        locateBtn.setBounds(foot.removeFromLeft(166));
    }

private:
    struct RowItem { bool isAudio; juce::String title; juce::String detail; bool resolved; };
    ProjectManager& projectManager;
    std::function<void()> onChanged;
    std::vector<RowItem> rows;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Label hdrLbl;
    juce::ListBox listBox;
    juce::TextButton locateBtn, closeBtn;
};

// =============================================================================
// 4. Restore from Backup Dialog
// =============================================================================
class RestoreBackupContent : public juce::Component, public juce::ListBoxModel
{
public:
    RestoreBackupContent(std::vector<BackupEntry> list, std::function<void(const juce::File&)> onSel)
        : backups(std::move(list)), onRestore(std::move(onSel))
    {
        styleLabel(hdrLbl, "Odaberi sigurnosnu kopiju (Backups / Auto-save):", true);
        addAndMakeVisible(hdrLbl);

        listBox.setModel(this);
        listBox.setRowHeight(28);
        listBox.setColour(juce::ListBox::backgroundColourId, theme::bgDarkest);
        addAndMakeVisible(listBox);
        if (!backups.empty()) listBox.selectRow(0);

        restoreBtn.setButtonText("Restore Selected");
        restoreBtn.setColour(juce::TextButton::buttonColourId, theme::accentAmber.withAlpha(0.32f));
        restoreBtn.onClick = [this] {
            const int r = listBox.getSelectedRow();
            if (r < 0 || r >= static_cast<int>(backups.size())) return;
            const auto f = backups[static_cast<size_t>(r)].file;
            auto cb = onRestore;
            closeParentDialog(this);
            if (cb) cb(f);
        };
        cancelBtn.setButtonText("Cancel");
        cancelBtn.onClick = [this] { closeParentDialog(this); };

        addAndMakeVisible(restoreBtn);
        addAndMakeVisible(cancelBtn);
        setSize(540, 310);
    }

    int getNumRows() override { return static_cast<int>(backups.size()); }
    void paintListBoxItem(int row, juce::Graphics& g, int w, int h, bool sel) override
    {
        if (row < 0 || row >= static_cast<int>(backups.size())) return;
        g.fillAll(sel ? theme::bgElevated : (row % 2 == 0 ? theme::bgDarkest : theme::bgPanel));
        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(11.5f)));
        g.drawText(backups[static_cast<size_t>(row)].displayLabel, 10, 0, w - 16, h, juce::Justification::centredLeft, true);
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(14);
        hdrLbl.setBounds(a.removeFromTop(24));
        a.removeFromTop(6);
        auto foot = a.removeFromBottom(30);
        a.removeFromBottom(8);
        listBox.setBounds(a);
        cancelBtn.setBounds(foot.removeFromRight(90));
        foot.removeFromRight(8);
        restoreBtn.setBounds(foot.removeFromRight(140));
    }

private:
    std::vector<BackupEntry> backups;
    std::function<void(const juce::File&)> onRestore;
    juce::Label hdrLbl;
    juce::ListBox listBox;
    juce::TextButton restoreBtn, cancelBtn;
};

// =============================================================================
// 5. Import Audio & MIDI Options Dialogs
// =============================================================================
class ImportAudioOptionsContent : public juce::Component
{
public:
    ImportAudioOptionsContent(int count, double sr, std::function<void(const ImportAudioOptions&)> cb)
        : onConfirm(std::move(cb))
    {
        styleLabel(hdrLbl, "Uvoz audio datoteka (" + juce::String(count) + " odabrano):", true);
        copyToggle.setButtonText("Kopiraj datoteke u mapu projekta (Audio/)");
        copyToggle.setToggleState(true, juce::dontSendNotification);
        resampleToggle.setButtonText("Pretvori sample rate na projektni (" + juce::String(sr / 1000.0, 1) + " kHz)");
        resampleToggle.setToggleState(true, juce::dontSendNotification);
        sepTrackToggle.setButtonText("Stvori zasebnu audio traku za svaku datoteku");
        sepTrackToggle.setToggleState(true, juce::dontSendNotification);

        okBtn.setButtonText("Import");
        okBtn.setColour(juce::TextButton::buttonColourId, theme::accentCyan.withAlpha(0.32f));
        okBtn.onClick = [this] {
            ImportAudioOptions o;
            o.copyToProjectAudioFolder = copyToggle.getToggleState();
            o.convertSampleRate = resampleToggle.getToggleState();
            o.separateTrackPerFile = sepTrackToggle.getToggleState();
            auto f = onConfirm;
            closeParentDialog(this);
            if (f) f(o);
        };
        cancelBtn.setButtonText("Cancel");
        cancelBtn.onClick = [this] { closeParentDialog(this); };

        for (auto* c : std::initializer_list<juce::Component*> { &hdrLbl, &copyToggle, &resampleToggle, &sepTrackToggle, &okBtn, &cancelBtn })
            addAndMakeVisible(*c);
        setSize(430, 194);
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(16);
        hdrLbl.setBounds(a.removeFromTop(24)); a.removeFromTop(6);
        copyToggle.setBounds(a.removeFromTop(26)); a.removeFromTop(4);
        resampleToggle.setBounds(a.removeFromTop(26)); a.removeFromTop(4);
        sepTrackToggle.setBounds(a.removeFromTop(26));
        auto foot = a.removeFromBottom(28);
        cancelBtn.setBounds(foot.removeFromRight(90));
        foot.removeFromRight(8);
        okBtn.setBounds(foot.removeFromRight(104));
    }

private:
    std::function<void(const ImportAudioOptions&)> onConfirm;
    juce::Label hdrLbl;
    juce::ToggleButton copyToggle, resampleToggle, sepTrackToggle;
    juce::TextButton okBtn, cancelBtn;
};

class ImportMidiOptionsContent : public juce::Component
{
public:
    ImportMidiOptionsContent(const juce::String& name, std::function<void(const ImportMidiOptions&)> cb)
        : onConfirm(std::move(cb))
    {
        styleLabel(hdrLbl, "Uvoz MIDI datoteke: " + name, true);
        tempoToggle.setButtonText("Uvezi tempo mapu i mjeru (BPM / Time Signature)");
        tempoToggle.setToggleState(true, juce::dontSendNotification);
        splitToggle.setButtonText("Razdvoji MIDI kanale / trake na zasebne trake");
        splitToggle.setToggleState(true, juce::dontSendNotification);
        copyToggle.setButtonText("Kopiraj MIDI datoteku u mapu projekta (MIDI/)");
        copyToggle.setToggleState(true, juce::dontSendNotification);

        okBtn.setButtonText("Import MIDI");
        okBtn.setColour(juce::TextButton::buttonColourId, theme::accentViolet.withAlpha(0.35f));
        okBtn.onClick = [this] {
            ImportMidiOptions o;
            o.importTempoMap = tempoToggle.getToggleState();
            o.splitChannelsToTracks = splitToggle.getToggleState();
            o.copyToProjectMidiFolder = copyToggle.getToggleState();
            auto f = onConfirm;
            closeParentDialog(this);
            if (f) f(o);
        };
        cancelBtn.setButtonText("Cancel");
        cancelBtn.onClick = [this] { closeParentDialog(this); };

        for (auto* c : std::initializer_list<juce::Component*> { &hdrLbl, &tempoToggle, &splitToggle, &copyToggle, &okBtn, &cancelBtn })
            addAndMakeVisible(*c);
        setSize(440, 194);
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(16);
        hdrLbl.setBounds(a.removeFromTop(24)); a.removeFromTop(6);
        tempoToggle.setBounds(a.removeFromTop(26)); a.removeFromTop(4);
        splitToggle.setBounds(a.removeFromTop(26)); a.removeFromTop(4);
        copyToggle.setBounds(a.removeFromTop(26));
        auto foot = a.removeFromBottom(28);
        cancelBtn.setBounds(foot.removeFromRight(90));
        foot.removeFromRight(8);
        okBtn.setBounds(foot.removeFromRight(116));
    }

private:
    std::function<void(const ImportMidiOptions&)> onConfirm;
    juce::Label hdrLbl;
    juce::ToggleButton tempoToggle, splitToggle, copyToggle;
    juce::TextButton okBtn, cancelBtn;
};

// =============================================================================
// 6. Import Tracks from Another Project Dialog
// =============================================================================
class ImportTracksContent : public juce::Component
{
public:
    ImportTracksContent(const juce::File& srcFile,
                        const std::vector<ExternalTrackSummary>& tracks,
                        std::function<void(const std::vector<int>&, bool)> cb)
        : summaries(tracks), onConfirm(std::move(cb))
    {
        styleLabel(hdrLbl, "Odaberi trake iz projekta: " + srcFile.getFileName(), true);
        addAndMakeVisible(hdrLbl);

        viewport.setViewedComponent(&listContainer, false);
        addAndMakeVisible(viewport);

        for (const auto& t : summaries)
        {
            auto tb = std::make_unique<juce::ToggleButton>(
                juce::String(t.index + 1) + ".  " + t.name + "  (" + juce::String(t.clipCount) + " clips)");
            tb->setToggleState(true, juce::dontSendNotification);
            listContainer.addAndMakeVisible(*tb);
            toggles.push_back(std::move(tb));
        }

        copyMediaToggle.setButtonText("Kopiraj audio medije u mapu trenutnog projekta (Audio/)");
        copyMediaToggle.setToggleState(true, juce::dontSendNotification);
        addAndMakeVisible(copyMediaToggle);

        okBtn.setButtonText("Import Selected");
        okBtn.setColour(juce::TextButton::buttonColourId, theme::accentCyan.withAlpha(0.32f));
        okBtn.onClick = [this] {
            std::vector<int> chosen;
            for (size_t i = 0; i < toggles.size(); ++i)
                if (toggles[i]->getToggleState())
                    chosen.push_back(summaries[i].index);
            const bool copyMedia = copyMediaToggle.getToggleState();
            auto f = onConfirm;
            closeParentDialog(this);
            if (f) f(chosen, copyMedia);
        };
        cancelBtn.setButtonText("Cancel");
        cancelBtn.onClick = [this] { closeParentDialog(this); };

        addAndMakeVisible(okBtn);
        addAndMakeVisible(cancelBtn);
        setSize(480, 340);
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(14);
        hdrLbl.setBounds(a.removeFromTop(24)); a.removeFromTop(6);
        auto foot = a.removeFromBottom(30);
        a.removeFromBottom(6);
        copyMediaToggle.setBounds(a.removeFromBottom(24));
        a.removeFromBottom(8);
        viewport.setBounds(a);

        int y = 4;
        for (auto& tb : toggles)
        {
            tb->setBounds(6, y, a.getWidth() - 24, 24);
            y += 26;
        }
        listContainer.setSize(a.getWidth() - 16, std::max(a.getHeight(), y + 4));

        cancelBtn.setBounds(foot.removeFromRight(90));
        foot.removeFromRight(8);
        okBtn.setBounds(foot.removeFromRight(136));
    }

private:
    std::vector<ExternalTrackSummary> summaries;
    std::function<void(const std::vector<int>&, bool)> onConfirm;
    juce::Label hdrLbl;
    juce::Viewport viewport;
    juce::Component listContainer;
    std::vector<std::unique_ptr<juce::ToggleButton>> toggles;
    juce::ToggleButton copyMediaToggle;
    juce::TextButton okBtn, cancelBtn;
};

// =============================================================================
// 7. Export Audio Dialog (WAV / AIFF / FLAC / MP3 + Stems + Range + Dither + Norm + Tail + Progress + Cancel)
// =============================================================================
class ExportAudioContent : public juce::Component
{
public:
    ExportAudioContent(const Project& proj,
                       ExportScope initialScope,
                       const juce::File& defaultExportsDir,
                       ExportService& service,
                       std::function<void(const ExportResult&)> onDoneCb)
        : projectCopy(proj), exportService(service), onComplete(std::move(onDoneCb)),
          progressBar(progressValue)
    {
        styleLabel(fmtLbl, "Format:");
        styleLabel(scopeLbl, "Range / Mode:");
        styleLabel(rangeLbl, "Beats (Start - End):");
        styleLabel(srLbl, "Sample Rate:");
        styleLabel(bitLbl, "Bit Depth:");
        styleLabel(chLbl, "Channels:");
        styleLabel(tailLbl, "Reverb/Delay Tail (s):");
        styleLabel(destLbl, "Destination:");
        styleLabel(statusLbl, "Ready to render.");
        statusLbl.setColour(juce::Label::textColourId, theme::accentCyan);

        fmtBox.addItemList({ "WAV (Lossless PCM / Float)", "AIFF (Uncompressed)", "FLAC (Lossless Compressed)", "MP3 (320 kbps via FFmpeg/LAME)" }, 1);
        fmtBox.setSelectedId(1, juce::dontSendNotification);
        fmtBox.onChange = [this] { updateDefaultDestinationPath(); };

        scopeBox.addItemList({ "Full Song Mixdown", "Loop / Selected Range", "Custom Beat Range", "Stems / Individual Tracks" }, 1);
        scopeBox.setSelectedId(static_cast<int>(initialScope) + 1, juce::dontSendNotification);
        scopeBox.onChange = [this] {
            const auto sc = static_cast<ExportScope>(scopeBox.getSelectedId() - 1);
            if (sc == ExportScope::FullSong)
            {
                startBeatEd.setText("0.0");
                endBeatEd.setText(juce::String(ExportService::computeSongEndBeat(projectCopy), 1));
            }
            else if (sc == ExportScope::LoopOrRange)
            {
                startBeatEd.setText(juce::String(projectCopy.loopStartBeat, 1));
                endBeatEd.setText(juce::String(projectCopy.loopEndBeat, 1));
            }
            updateDefaultDestinationPath();
        };

        startBeatEd.setText(juce::String(initialScope == ExportScope::LoopOrRange ? projectCopy.loopStartBeat : 0.0, 1));
        endBeatEd.setText(juce::String(initialScope == ExportScope::LoopOrRange
                                           ? projectCopy.loopEndBeat
                                           : ExportService::computeSongEndBeat(projectCopy), 1));

        populateSampleRateBox(srBox, projectCopy.sampleRate);
        populateBitDepthBox(bitBox, projectCopy.bitDepth);

        chBox.addItemList({ "Stereo (2 ch)", "Mono (1 ch)" }, 1);
        chBox.setSelectedId(1, juce::dontSendNotification);

        tailSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        tailSlider.setRange(0.0, 10.0, 0.25);
        tailSlider.setValue(2.0, juce::dontSendNotification);
        tailSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 56, 22);
        tailSlider.setTextValueSuffix(" s");

        ditherToggle.setButtonText("TPDF Dither (16/24-bit)");
        normalizeToggle.setButtonText("Normalize Peak (-0.3 dBFS)");
        realTimeToggle.setButtonText("Real-Time Render (off = fast Offline)");

        baseExportsDir = defaultExportsDir;
        updateDefaultDestinationPath();

        browseBtn.setButtonText("Browse...");
        browseBtn.onClick = [this] {
            const bool stems = (scopeBox.getSelectedId() == 4);
            const auto fmt = static_cast<ExportAudioFormat>(scopeBox.getSelectedId() >= 1 ? (fmtBox.getSelectedId() - 1) : 0);
            const auto ext = ExportService::getExtensionForFormat(fmt);
            chooser = std::make_unique<juce::FileChooser>(
                stems ? "Odaberi mapu za eksport stemova" : "Odaberi odredisnu datoteku za eksport",
                juce::File(destEd.getText()),
                stems ? "" : ("*" + ext));
            const int browserFlags = stems
                ? (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories)
                : (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::warnAboutOverwriting);
            chooser->launchAsync(browserFlags, [this](const juce::FileChooser& fc) {
                if (fc.getResult() != juce::File())
                    destEd.setText(fc.getResult().getFullPathName());
            });
        };

        exportBtn.setButtonText("Start Export");
        exportBtn.setColour(juce::TextButton::buttonColourId, theme::accentGreen.withAlpha(0.35f));
        exportBtn.onClick = [this] { beginExport(); };

        cancelBtn.setButtonText("Cancel");
        cancelBtn.setColour(juce::TextButton::buttonColourId, theme::accentRed.withAlpha(0.26f));
        cancelBtn.onClick = [this] {
            if (exportRunning)
            {
                statusLbl.setText("Cancelling render...", juce::dontSendNotification);
                exportService.cancelExport();
            }
            else
            {
                closeParentDialog(this);
            }
        };

        for (auto* c : std::initializer_list<juce::Component*> {
                 &fmtLbl, &fmtBox, &scopeLbl, &scopeBox, &rangeLbl, &startBeatEd, &endBeatEd,
                 &srLbl, &srBox, &bitLbl, &bitBox, &chLbl, &chBox, &tailLbl, &tailSlider,
                 &ditherToggle, &normalizeToggle, &realTimeToggle,
                 &destLbl, &destEd, &browseBtn, &progressBar, &statusLbl, &exportBtn, &cancelBtn })
            addAndMakeVisible(*c);

        setSize(560, 444);
    }

    ~ExportAudioContent() override
    {
        if (exportRunning)
            exportService.cancelExport();
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(16);
        auto placeRow = [&](juce::Label& l, juce::Component& c, juce::Component* extra = nullptr) {
            auto r = a.removeFromTop(24);
            l.setBounds(r.removeFromLeft(144));
            if (extra)
            {
                extra->setBounds(r.removeFromRight(84));
                r.removeFromRight(6);
            }
            c.setBounds(r);
            a.removeFromTop(7);
        };

        placeRow(fmtLbl, fmtBox);
        placeRow(scopeLbl, scopeBox);

        auto rr = a.removeFromTop(24);
        rangeLbl.setBounds(rr.removeFromLeft(144));
        startBeatEd.setBounds(rr.removeFromLeft(88));
        rr.removeFromLeft(10);
        endBeatEd.setBounds(rr.removeFromLeft(88));
        a.removeFromTop(7);

        placeRow(srLbl, srBox);
        placeRow(bitLbl, bitBox);
        placeRow(chLbl, chBox);
        placeRow(tailLbl, tailSlider);

        auto toggles = a.removeFromTop(24);
        ditherToggle.setBounds(toggles.removeFromLeft(180));
        normalizeToggle.setBounds(toggles);
        a.removeFromTop(4);
        realTimeToggle.setBounds(a.removeFromTop(24));
        a.removeFromTop(8);

        placeRow(destLbl, destEd, &browseBtn);
        progressBar.setBounds(a.removeFromTop(20));
        a.removeFromTop(4);
        statusLbl.setBounds(a.removeFromTop(20));

        auto foot = a.removeFromBottom(30);
        cancelBtn.setBounds(foot.removeFromRight(96));
        foot.removeFromRight(8);
        exportBtn.setBounds(foot.removeFromRight(126));
    }

private:
    void updateDefaultDestinationPath()
    {
        const bool stems = (scopeBox.getSelectedId() == 4);
        const auto fmt = static_cast<ExportAudioFormat>(std::clamp(fmtBox.getSelectedId() - 1, 0, 3));
        const auto ext = ExportService::getExtensionForFormat(fmt);
        const auto cleanTitle = FileUtils::sanitizeFileName(projectCopy.title.isEmpty() ? "Sluga_Master" : projectCopy.title);
        if (stems)
            destEd.setText(baseExportsDir.getChildFile(cleanTitle + "_Stems").getFullPathName());
        else
            destEd.setText(baseExportsDir.getChildFile(cleanTitle + ext).getFullPathName());
    }

    void beginExport()
    {
        if (exportRunning) return;

        ExportAudioOptions opts;
        opts.format = static_cast<ExportAudioFormat>(std::clamp(fmtBox.getSelectedId() - 1, 0, 3));
        opts.scope = static_cast<ExportScope>(std::clamp(scopeBox.getSelectedId() - 1, 0, 3));
        opts.startBeat = std::max(0.0, startBeatEd.getText().getDoubleValue());
        opts.endBeat = std::max(opts.startBeat + 0.5, endBeatEd.getText().getDoubleValue());
        opts.sampleRate = selectedSampleRateFromBox(srBox);
        opts.bitDepth = selectedBitDepthFromBox(bitBox);
        opts.mono = (chBox.getSelectedId() == 2);
        opts.tailSeconds = tailSlider.getValue();
        opts.enableDither = ditherToggle.getToggleState();
        opts.normalize = normalizeToggle.getToggleState();
        opts.realTimeRender = realTimeToggle.getToggleState();
        opts.destinationFileOrFolder = juce::File(destEd.getText().trim());

        exportRunning = true;
        exportBtn.setEnabled(false);
        progressValue = 0.0;
        statusLbl.setText("Starting export...", juce::dontSendNotification);

        juce::Component::SafePointer<ExportAudioContent> safeThis(this);
        exportService.startExportAsync(
            opts,
            [safeThis](float p, const juce::String& st) {
                if (!safeThis) return;
                safeThis->progressValue = static_cast<double>(p);
                safeThis->statusLbl.setText(st, juce::dontSendNotification);
            },
            [safeThis](ExportResult result) {
                if (!safeThis) return;
                safeThis->exportRunning = false;
                safeThis->exportBtn.setEnabled(true);
                safeThis->progressValue = result.ok ? 1.0 : 0.0;
                auto cb = safeThis->onComplete;
                if (result.ok)
                {
                    closeParentDialog(safeThis);
                    if (cb) cb(result);
                }
                else if (result.cancelled)
                {
                    safeThis->statusLbl.setText("Cancelled.", juce::dontSendNotification);
                    if (cb) cb(result);
                }
                else
                {
                    safeThis->statusLbl.setText("Error: " + result.errorMessage, juce::dontSendNotification);
                    FileDialogs::showError("Export nije uspio", result.errorMessage);
                    if (cb) cb(result);
                }
            });
    }

    Project projectCopy;
    juce::File baseExportsDir;
    ExportService& exportService;
    std::function<void(const ExportResult&)> onComplete;
    std::unique_ptr<juce::FileChooser> chooser;

    bool exportRunning = false;
    double progressValue = 0.0;

    juce::Label fmtLbl, scopeLbl, rangeLbl, srLbl, bitLbl, chLbl, tailLbl, destLbl, statusLbl;
    juce::ComboBox fmtBox, scopeBox, srBox, bitBox, chBox;
    juce::TextEditor startBeatEd, endBeatEd, destEd;
    juce::Slider tailSlider;
    juce::ToggleButton ditherToggle, normalizeToggle, realTimeToggle;
    juce::ProgressBar progressBar;
    juce::TextButton browseBtn, exportBtn, cancelBtn;
};

// =============================================================================
// 8. Project Settings Dialog
// =============================================================================
class ProjectSettingsContent : public juce::Component
{
public:
    ProjectSettingsContent(const Project& proj, std::function<void(const Project&)> cb)
        : edited(proj), onApply(std::move(cb))
    {
        styleLabel(titleLbl, "Project Title:");
        styleLabel(authorLbl, "Author / Artist:");
        styleLabel(srLbl, "Sample Rate:");
        styleLabel(bitLbl, "Bit Depth:");
        styleLabel(bpmLbl, "Tempo (BPM):");
        styleLabel(tsLbl, "Time Signature:");
        styleLabel(notesLbl, "Session Notes:");
        styleLabel(dirLbl, "Folder: " + (proj.projectDirectory.isEmpty() ? "(Unsaved project)" : proj.projectDirectory));
        dirLbl.setColour(juce::Label::textColourId, theme::textMuted);

        titleEd.setText(proj.title);
        authorEd.setText(proj.author);
        populateSampleRateBox(srBox, proj.sampleRate);
        populateBitDepthBox(bitBox, proj.bitDepth);

        bpmSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        bpmSlider.setRange(40.0, 260.0, 0.5);
        bpmSlider.setValue(proj.bpm, juce::dontSendNotification);
        bpmSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);

        tsBox.addItemList({ "4/4", "3/4", "6/8", "5/4", "7/8", "2/4" }, 1);
        const auto curTs = juce::String(proj.timeSigNumerator) + "/" + juce::String(proj.timeSigDenominator);
        int tsId = 1;
        for (int i = 0; i < tsBox.getNumItems(); ++i)
            if (tsBox.getItemText(i) == curTs) tsId = i + 1;
        tsBox.setSelectedId(tsId, juce::dontSendNotification);

        notesEd.setMultiLine(true);
        notesEd.setReturnKeyStartsNewLine(true);
        notesEd.setText(proj.notes);

        applyBtn.setButtonText("Apply Settings");
        applyBtn.setColour(juce::TextButton::buttonColourId, theme::accentCyan.withAlpha(0.32f));
        applyBtn.onClick = [this] {
            edited.title = titleEd.getText().trim().isEmpty() ? edited.title : titleEd.getText().trim();
            edited.author = authorEd.getText().trim();
            edited.sampleRate = selectedSampleRateFromBox(srBox);
            edited.bitDepth = selectedBitDepthFromBox(bitBox);
            edited.bpm = bpmSlider.getValue();
            if (!edited.tempoMap.empty()) edited.tempoMap.front().bpm = edited.bpm;
            const auto ts = tsBox.getText();
            edited.timeSigNumerator = std::max(1, ts.upToFirstOccurrenceOf("/", false, false).getIntValue());
            edited.timeSigDenominator = std::max(2, ts.fromFirstOccurrenceOf("/", false, false).getIntValue());
            edited.notes = notesEd.getText();
            auto f = onApply;
            auto copy = edited;
            closeParentDialog(this);
            if (f) f(copy);
        };
        cancelBtn.setButtonText("Cancel");
        cancelBtn.onClick = [this] { closeParentDialog(this); };

        for (auto* c : std::initializer_list<juce::Component*> {
                 &titleLbl, &titleEd, &authorLbl, &authorEd, &srLbl, &srBox, &bitLbl, &bitBox,
                 &bpmLbl, &bpmSlider, &tsLbl, &tsBox, &notesLbl, &notesEd, &dirLbl, &applyBtn, &cancelBtn })
            addAndMakeVisible(*c);
        setSize(500, 380);
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(16);
        auto placeRow = [&](juce::Label& l, juce::Component& c) {
            auto r = a.removeFromTop(24);
            l.setBounds(r.removeFromLeft(118));
            c.setBounds(r);
            a.removeFromTop(7);
        };
        placeRow(titleLbl, titleEd);
        placeRow(authorLbl, authorEd);
        placeRow(srLbl, srBox);
        placeRow(bitLbl, bitBox);
        placeRow(bpmLbl, bpmSlider);
        placeRow(tsLbl, tsBox);

        auto foot = a.removeFromBottom(30);
        a.removeFromBottom(6);
        dirLbl.setBounds(a.removeFromBottom(18));
        a.removeFromBottom(6);
        notesLbl.setBounds(a.removeFromTop(20));
        notesEd.setBounds(a);

        cancelBtn.setBounds(foot.removeFromRight(90));
        foot.removeFromRight(8);
        applyBtn.setBounds(foot.removeFromRight(126));
    }

private:
    Project edited;
    std::function<void(const Project&)> onApply;
    juce::Label titleLbl, authorLbl, srLbl, bitLbl, bpmLbl, tsLbl, notesLbl, dirLbl;
    juce::TextEditor titleEd, authorEd, notesEd;
    juce::ComboBox srBox, bitBox, tsBox;
    juce::Slider bpmSlider;
    juce::TextButton applyBtn, cancelBtn;
};

// =============================================================================
// 9. Project Media & Cleanup Dialog (with explicit Recycle Bin confirmation!)
// =============================================================================
class MediaCleanupContent : public juce::Component
{
public:
    MediaCleanupContent(ProjectManager& pm, std::function<void(const juce::String&)> onStatusCb)
        : projectManager(pm), onStatus(std::move(onStatusCb))
    {
        styleLabel(summaryLbl, "", true);
        addAndMakeVisible(summaryLbl);

        viewport.setViewedComponent(&container, false);
        addAndMakeVisible(viewport);

        trashBtn.setButtonText("Move Unused to Recycle Bin...");
        trashBtn.setColour(juce::TextButton::buttonColourId, theme::accentRed.withAlpha(0.32f));
        trashBtn.onClick = [this] { confirmAndTrash(); };

        closeBtn.setButtonText("Close");
        closeBtn.onClick = [this] { closeParentDialog(this); };

        addAndMakeVisible(trashBtn);
        addAndMakeVisible(closeBtn);
        refreshAudit();
        setSize(560, 380);
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(14);
        summaryLbl.setBounds(a.removeFromTop(24)); a.removeFromTop(6);
        auto foot = a.removeFromBottom(30);
        a.removeFromBottom(8);
        viewport.setBounds(a);

        int y = 4;
        for (auto& tb : unusedToggles)
        {
            tb->setBounds(6, y, a.getWidth() - 24, 24);
            y += 26;
        }
        container.setSize(a.getWidth() - 16, std::max(a.getHeight(), y + 4));

        closeBtn.setBounds(foot.removeFromRight(90));
        trashBtn.setBounds(foot.removeFromLeft(224));
    }

private:
    void refreshAudit()
    {
        audit = projectManager.auditProjectMedia();
        unusedToggles.clear();

        summaryLbl.setText("Koristeno: " + juce::String(audit.usedFiles.size())
                           + " datoteka  |  Nekoristeno: " + juce::String(audit.unusedFiles.size())
                           + " (" + juce::File::descriptionOfSizeInBytes(audit.totalUnusedBytes) + ")",
                           juce::dontSendNotification);

        for (const auto& u : audit.unusedFiles)
        {
            auto tb = std::make_unique<juce::ToggleButton>(
                u.relativePath + "   (" + juce::File::descriptionOfSizeInBytes(u.sizeBytes) + ")");
            tb->setToggleState(true, juce::dontSendNotification);
            container.addAndMakeVisible(*tb);
            unusedToggles.push_back(std::move(tb));
        }

        trashBtn.setEnabled(!audit.unusedFiles.empty());
        resized();
    }

    void confirmAndTrash()
    {
        std::vector<juce::File> selected;
        for (size_t i = 0; i < unusedToggles.size() && i < audit.unusedFiles.size(); ++i)
            if (unusedToggles[i]->getToggleState())
                selected.push_back(audit.unusedFiles[i].file);

        if (selected.empty())
            return;

        juce::Component::SafePointer<MediaCleanupContent> safeThis(this);
        launchStyledDialog("Potvrda premjestanja u Recycle Bin",
            new UnsavedPromptContent(
                "Premjestiti " + juce::String(selected.size()) + " nekoristenih datoteka u Recycle Bin?",
                "Datoteke ce biti premjestene u Recycle Bin (kos za smece) odakle ih po potrebi mozes vratiti.",
                false, "Move to Recycle Bin",
                [safeThis, selected](UnsavedChoice ch) {
                    if (!safeThis || ch != UnsavedChoice::Save) return;
                    juce::StringArray errs;
                    const int count = safeThis->projectManager.moveUnusedMediaToRecycleBin(selected, errs);
                    safeThis->refreshAudit();
                    if (safeThis->onStatus)
                        safeThis->onStatus("Premjesteno u Recycle Bin: " + juce::String(count) + " datoteka.");
                    if (!errs.isEmpty())
                        FileDialogs::showError("Djelomicna greska pri ciscenju", errs.joinIntoString("\n"));
                }));
    }

    ProjectManager& projectManager;
    std::function<void(const juce::String&)> onStatus;
    MediaAuditResult audit;
    juce::Label summaryLbl;
    juce::Viewport viewport;
    juce::Component container;
    std::vector<std::unique_ptr<juce::ToggleButton>> unusedToggles;
    juce::TextButton trashBtn, closeBtn;
};

// =============================================================================
// 10. Preferences Dialog (Ctrl+,)
// =============================================================================
class PreferencesContent : public juce::Component
{
public:
    PreferencesContent(PreferencesManager& pm, std::function<void()> onSavedCb, StretchCache* cachePtr)
        : prefsManager(pm), onSaved(std::move(onSavedCb)), stretchCache(cachePtr)
    {
        const auto p = pm.get();
        autoSaveToggle.setButtonText("Omoguci automatsko spremanje (Auto-Save u mapu Backups/)");
        autoSaveToggle.setToggleState(p.autoSaveEnabled, juce::dontSendNotification);

        styleLabel(intLbl, "Auto-Save interval (min):");
        intervalSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        intervalSlider.setRange(1.0, 60.0, 1.0);
        intervalSlider.setValue(p.autoSaveIntervalMinutes, juce::dontSendNotification);
        intervalSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 54, 22);

        styleLabel(maxLbl, "Zadrzi zadnjih kopija:");
        maxBackupsSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        maxBackupsSlider.setRange(1.0, 30.0, 1.0);
        maxBackupsSlider.setValue(p.maxBackupCount, juce::dontSendNotification);
        maxBackupsSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 54, 22);

        styleLabel(srLbl, "Zadani Sample Rate:");
        populateSampleRateBox(srBox, p.defaultSampleRate);

        styleLabel(bitLbl, "Zadani Bit Depth:");
        populateBitDepthBox(bitBox, p.defaultBitDepth);

        styleLabel(cacheLbl, "Warp HQ Cache (MB):");
        cacheMaxSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        cacheMaxSlider.setRange(32.0, 8192.0, 32.0);
        cacheMaxSlider.setValue(p.stretchCacheMaxSizeMb, juce::dontSendNotification);
        cacheMaxSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);

        clearCacheBtn.setButtonText("Ocisti Cache");
        clearCacheBtn.onClick = [this] {
            if (stretchCache != nullptr)
            {
                stretchCache->clearAll();
                refreshCacheUsageLabel();
            }
        };
        clearCacheBtn.setEnabled(stretchCache != nullptr);
        cacheUsageLbl.setColour(juce::Label::textColourId, theme::textMuted);
        cacheUsageLbl.setFont(juce::Font(juce::FontOptions(11.0f)));
        refreshCacheUsageLabel();

        styleLabel(rootLbl, "Mapa projekata:");
        rootEd.setText(p.defaultProjectsRoot);
        browseRootBtn.setButtonText("Browse...");
        browseRootBtn.onClick = [this] {
            chooser = std::make_unique<juce::FileChooser>("Zadana mapa projekata", juce::File(rootEd.getText()));
            chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                [this](const juce::FileChooser& fc) {
                    if (fc.getResult().isDirectory())
                        rootEd.setText(fc.getResult().getFullPathName());
                });
        };

        styleLabel(ffLbl, "FFmpeg putanja (opcionalno):");
        ffEd.setText(p.ffmpegExecutablePath);
        ffEd.setTextToShowWhenEmpty("Auto-detect ffmpeg iz PATH-a", theme::textMuted);

        saveBtn.setButtonText("Save Preferences");
        saveBtn.setColour(juce::TextButton::buttonColourId, theme::accentCyan.withAlpha(0.32f));
        saveBtn.onClick = [this] {
            AppPreferences next = prefsManager.get();
            next.autoSaveEnabled = autoSaveToggle.getToggleState();
            next.autoSaveIntervalMinutes = static_cast<int>(intervalSlider.getValue());
            next.maxBackupCount = static_cast<int>(maxBackupsSlider.getValue());
            next.defaultSampleRate = selectedSampleRateFromBox(srBox);
            next.defaultBitDepth = selectedBitDepthFromBox(bitBox);
            next.stretchCacheMaxSizeMb = static_cast<int>(cacheMaxSlider.getValue());
            next.defaultProjectsRoot = rootEd.getText().trim();
            next.ffmpegExecutablePath = ffEd.getText().trim();

            juce::String err;
            if (!prefsManager.set(next, &err))
            {
                FileDialogs::showError("Greska pri spremanju postavki", err);
                return;
            }
            if (stretchCache != nullptr)
                stretchCache->setMaxDiskSizeMb(next.stretchCacheMaxSizeMb);
            auto f = onSaved;
            closeParentDialog(this);
            if (f) f();
        };
        cancelBtn.setButtonText("Cancel");
        cancelBtn.onClick = [this] { closeParentDialog(this); };

        for (auto* c : std::initializer_list<juce::Component*> {
                 &autoSaveToggle, &intLbl, &intervalSlider, &maxLbl, &maxBackupsSlider,
                 &srLbl, &srBox, &bitLbl, &bitBox,
                 &cacheLbl, &cacheMaxSlider, &clearCacheBtn, &cacheUsageLbl,
                 &rootLbl, &rootEd, &browseRootBtn,
                 &ffLbl, &ffEd, &saveBtn, &cancelBtn })
            addAndMakeVisible(*c);
        setSize(540, 386);
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(16);
        autoSaveToggle.setBounds(a.removeFromTop(26)); a.removeFromTop(6);
        auto placeRow = [&](juce::Label& l, juce::Component& c, juce::Component* extra = nullptr) {
            auto r = a.removeFromTop(24);
            l.setBounds(r.removeFromLeft(166));
            if (extra)
            {
                extra->setBounds(r.removeFromRight(94));
                r.removeFromRight(6);
            }
            c.setBounds(r);
            a.removeFromTop(8);
        };
        placeRow(intLbl, intervalSlider);
        placeRow(maxLbl, maxBackupsSlider);
        placeRow(srLbl, srBox);
        placeRow(bitLbl, bitBox);
        placeRow(cacheLbl, cacheMaxSlider, &clearCacheBtn);
        {
            auto r = a.removeFromTop(18);
            r.removeFromLeft(166);
            cacheUsageLbl.setBounds(r);
            a.removeFromTop(6);
        }
        placeRow(rootLbl, rootEd, &browseRootBtn);
        placeRow(ffLbl, ffEd);

        auto foot = a.removeFromBottom(30);
        cancelBtn.setBounds(foot.removeFromRight(90));
        foot.removeFromRight(8);
        saveBtn.setBounds(foot.removeFromRight(140));
    }

private:
    void refreshCacheUsageLabel()
    {
        if (stretchCache == nullptr)
        {
            cacheUsageLbl.setText("HQ disk cache aktivan u pozadini", juce::dontSendNotification);
            return;
        }
        const auto st = stretchCache->getStats();
        const double usedMb = static_cast<double>(st.diskBytesUsed) / (1024.0 * 1024.0);
        const double maxMb = static_cast<double>(st.maxDiskBytes) / (1024.0 * 1024.0);
        cacheUsageLbl.setText(
            "Zauzeto na disku: " + juce::String(usedMb, 1) + " MB / " + juce::String(maxMb, 0)
                + " MB (" + juce::String(st.diskFileCount) + " dat.)",
            juce::dontSendNotification);
    }

    PreferencesManager& prefsManager;
    std::function<void()> onSaved;
    StretchCache* stretchCache = nullptr;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::ToggleButton autoSaveToggle;
    juce::Label intLbl, maxLbl, srLbl, bitLbl, cacheLbl, cacheUsageLbl, rootLbl, ffLbl;
    juce::Slider intervalSlider, maxBackupsSlider, cacheMaxSlider;
    juce::ComboBox srBox, bitBox;
    juce::TextEditor rootEd, ffEd;
    juce::TextButton clearCacheBtn, browseRootBtn, saveBtn, cancelBtn;
};

// =============================================================================
// 11. Audio / ASIO Settings Dialog (File Menu -> Audio / ASIO Settings...)
// =============================================================================
class AudioAsioSettingsContent : public juce::Component,
                                 private juce::ChangeListener,
                                 private juce::Timer
{
public:
    AudioAsioSettingsContent(AudioEngine& engine,
                             PreferencesManager& pm,
                             std::function<void(const juce::String&)> onStatusCb)
        : audioEngine(engine),
          prefsManager(pm),
          onStatus(std::move(onStatusCb)),
          selector(engine.getDeviceManager(),
                   0, 32,   // min/max input channels (supports multi-channel ASIO interfaces)
                   0, 32,   // min/max output channels
                   true,    // show MIDI inputs
                   false,   // MIDI output selector
                   true,    // show stereo channel pairs
                   false)   // show all sample rates & buffer sizes
    {
        addAndMakeVisible(selector);

        asioPanelBtn.setButtonText("ASIO Control Panel...");
        asioPanelBtn.setTooltip("Otvori nativni hardverski ASIO Control Panel odabranog audio sucelja");
        asioPanelBtn.setColour(juce::TextButton::buttonColourId, theme::accentAmber.withAlpha(0.28f));
        asioPanelBtn.onClick = [this] {
            juce::String err;
            if (!audioEngine.openAsioControlPanel(&err))
                FileDialogs::showInfo("ASIO Control Panel", err);
            refreshStatus();
        };

        testToneBtn.setButtonText("Test Sound");
        testToneBtn.setTooltip("Reproduciraj kratki testni ton na aktivnom audio izlazu");
        testToneBtn.onClick = [this] {
            audioEngine.playAudioTestTone();
            if (onStatus)
                onStatus("Testni audio ton poslan na aktivni izlaz.");
        };

        rescanBtn.setButtonText("Rescan");
        rescanBtn.setTooltip("Ponovno skeniraj dostupne ASIO / WASAPI / ALSA audio uredjaje");
        rescanBtn.onClick = [this] {
            for (auto* type : audioEngine.getDeviceManager().getAvailableDeviceTypes())
            {
                if (type != nullptr)
                    type->scanForDevices();
            }
            refreshStatus();
            if (onStatus)
                onStatus("Popis ASIO i audio uredjaja osvjezen.");
        };

        saveBtn.setButtonText("Save & Apply");
        saveBtn.setColour(juce::TextButton::buttonColourId, theme::accentCyan.withAlpha(0.32f));
        saveBtn.onClick = [this] {
            const auto updated = audioEngine.captureAudioPreferences(prefsManager.get());
            juce::String err;
            if (!prefsManager.set(updated, &err))
            {
                FileDialogs::showError("Greska pri spremanju Audio/ASIO postavki", err);
                return;
            }
            const auto st = audioEngine.getAudioDeviceStatus();
            const juce::String summary = "Audio / ASIO postavke spremljene: "
                + (st.currentDeviceType.isNotEmpty() ? st.currentDeviceType : "None")
                + " / "
                + (st.currentDeviceName.isNotEmpty() ? st.currentDeviceName : "Default")
                + " @ " + juce::String(st.sampleRate / 1000.0, 1) + " kHz, "
                + juce::String(st.bufferSizeSamples) + " smp ("
                + juce::String(st.roundTripLatencyMs, 1) + " ms RT)";
            auto cb = onStatus;
            closeParentDialog(this);
            if (cb)
                cb(summary);
        };

        closeBtn.setButtonText("Close");
        closeBtn.onClick = [this] { closeParentDialog(this); };

        for (auto* b : { &asioPanelBtn, &testToneBtn, &rescanBtn, &saveBtn, &closeBtn })
            addAndMakeVisible(*b);

        audioEngine.getDeviceManager().addChangeListener(this);
        refreshStatus();
        startTimerHz(4);
        setSize(610, 560);
    }

    ~AudioAsioSettingsContent() override
    {
        stopTimer();
        audioEngine.getDeviceManager().removeChangeListener(this);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(theme::bgPanel);

        // Top live Audio / ASIO diagnostics card
        auto card = statusCardRect.toFloat();
        g.setColour(theme::bgDarkest);
        g.fillRoundedRectangle(card, 5.0f);
        g.setColour(status.isAsioActive ? theme::accentGreen.withAlpha(0.75f) : theme::borderStrong);
        g.drawRoundedRectangle(card, 5.0f, 1.0f);

        auto inner = statusCardRect.reduced(12, 8);
        auto topRow = inner.removeFromTop(22);

        // Driver mode pill badge (ASIO / WASAPI / ALSA / OFFLINE)
        const juce::String driverBadge = status.isAsioActive
            ? "ASIO ACTIVE"
            : (status.currentDeviceType.isNotEmpty() ? status.currentDeviceType.toUpperCase() : "OFFLINE");
        const juce::Colour badgeCol = status.isAsioActive
            ? theme::accentGreen
            : (status.currentDeviceName.isNotEmpty() ? theme::accentCyan : theme::textMuted);

        auto pill = topRow.removeFromLeft(112);
        g.setColour(badgeCol.withAlpha(0.22f));
        g.fillRoundedRectangle(pill.toFloat(), 4.0f);
        g.setColour(badgeCol);
        g.drawRoundedRectangle(pill.toFloat(), 4.0f, 1.0f);
        g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
        g.drawText(driverBadge, pill, juce::Justification::centred, false);

        topRow.removeFromLeft(10);
        g.setColour(theme::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
        const juce::String devTitle = status.currentDeviceName.isNotEmpty()
            ? status.currentDeviceName
            : "Nijedan audio uredjaj nije aktivan";
        g.drawText(devTitle, topRow, juce::Justification::centredLeft, true);

        inner.removeFromTop(4);
        auto midRow = inner.removeFromTop(18);
        g.setColour(theme::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(11.0f)));
        const juce::String srBufText = "Sample Rate: " + juce::String(status.sampleRate / 1000.0, 1) + " kHz"
            + "   |   Buffer: " + juce::String(status.bufferSizeSamples) + " smp"
            + "   |   In: " + juce::String(status.inputLatencyMs, 1) + " ms"
            + "   |   Out: " + juce::String(status.outputLatencyMs, 1) + " ms"
            + "   |   Round-Trip: " + juce::String(status.roundTripLatencyMs, 1) + " ms";
        g.drawText(srBufText, midRow, juce::Justification::centredLeft, true);

        inner.removeFromTop(4);
        g.setFont(juce::Font(juce::FontOptions(10.5f)));
        juce::String hint;
        if (status.isAsioActive)
        {
            g.setColour(theme::accentGreen);
            hint = "Nativni ASIO driver aktivan (niska latencija). Klikni 'ASIO Control Panel...' za hardverske postavke buffer-a.";
        }
        else if (status.asioCompiledIn && status.asioDriverAvailable)
        {
            g.setColour(theme::accentAmber);
            hint = "ASIO podrska je spremna (" + juce::String(status.availableAsioDevices.size())
                 + " drivera pronadjeno). Odaberi 'ASIO' pod Audio Device Type za najnizu latenciju.";
        }
        else if (status.asioCompiledIn)
        {
            g.setColour(theme::textMuted);
            hint = "ASIO je ukljucen u Slugi, ali na sustavu nije instaliran ASIO driver (npr. driver sucelja ili ASIO4ALL). Koristi se WASAPI.";
        }
        else
        {
            g.setColour(theme::textMuted);
            hint = "ASIO je dostupan na Windows 10/11 verziji Sluge; na ovoj platformi koristi se nativni audio sustav ("
                 + (status.currentDeviceType.isNotEmpty() ? status.currentDeviceType : "ALSA/JACK") + ").";
        }
        g.drawText(hint, inner, juce::Justification::centredLeft, true);
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(14);
        statusCardRect = a.removeFromTop(82);
        a.removeFromTop(10);

        auto foot = a.removeFromBottom(32);
        a.removeFromBottom(10);
        selector.setBounds(a);

        asioPanelBtn.setBounds(foot.removeFromLeft(154));
        foot.removeFromLeft(6);
        testToneBtn.setBounds(foot.removeFromLeft(90));
        foot.removeFromLeft(6);
        rescanBtn.setBounds(foot.removeFromLeft(74));

        closeBtn.setBounds(foot.removeFromRight(80));
        foot.removeFromRight(6);
        saveBtn.setBounds(foot.removeFromRight(116));
    }

private:
    void changeListenerCallback(juce::ChangeBroadcaster*) override
    {
        refreshStatus();
    }

    void timerCallback() override
    {
        refreshStatus();
    }

    void refreshStatus()
    {
        status = audioEngine.getAudioDeviceStatus();
        asioPanelBtn.setEnabled(status.hasHardwareControlPanel);
        testToneBtn.setEnabled(status.currentDeviceName.isNotEmpty());
        repaint();
    }

    AudioEngine& audioEngine;
    PreferencesManager& prefsManager;
    std::function<void(const juce::String&)> onStatus;
    AudioDeviceStatusInfo status;
    juce::Rectangle<int> statusCardRect;
    juce::AudioDeviceSelectorComponent selector;
    juce::TextButton asioPanelBtn, testToneBtn, rescanBtn, saveBtn, closeBtn;
};

} // namespace

// =============================================================================
// Public FileDialogs static dispatchers
// =============================================================================
void FileDialogs::showError(const juce::String& title, const juce::String& message)
{
    juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, title, message, "OK");
}

void FileDialogs::showInfo(const juce::String& title, const juce::String& message)
{
    juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon, title, message, "OK");
}

void FileDialogs::showUnsavedChangesPrompt(const juce::String& actionName,
                                           const juce::String& projectTitle,
                                           std::function<void(UnsavedChoice)> onChoice)
{
    launchStyledDialog("Nespremljene promjene",
        new UnsavedPromptContent(
            "Spremiti promjene u '" + projectTitle + "'?",
            "Projekt ima nespremljene promjene prije radnje '" + actionName + "'. Cancel prekida radnju.",
            true, "Save", std::move(onChoice)));
}

void FileDialogs::showRevertConfirmPrompt(const juce::String& projectTitle,
                                          std::function<void(bool)> onChoice)
{
    launchStyledDialog("Revert to Last Saved",
        new UnsavedPromptContent(
            "Vratiti '" + projectTitle + "' na zadnju spremljenu verziju?",
            "Sve nespremljene promjene od zadnjeg spremanja bit ce odbacene.",
            false, "Revert",
            [cb = std::move(onChoice)](UnsavedChoice ch) {
                if (cb) cb(ch == UnsavedChoice::Save);
            }));
}

void FileDialogs::showCrashRecoveryDialog(const CrashRecoveryInfo& info,
                                          std::function<void(bool)> onChoice)
{
    launchStyledDialog("Oporavak projekta (Crash Recovery)",
        new UnsavedPromptContent(
            "Pronadjena je sigurnosna kopija nakon neocekivanog zatvaranja",
            "Projekt: " + info.projectTitle + "\nBackup: " + info.backupFile.getFileName()
                + " (" + info.backupTime.formatted("%Y-%m-%d %H:%M:%S") + ")\nZelis li oporaviti ovu sesiju?",
            false, "Recover Session",
            [cb = std::move(onChoice)](UnsavedChoice ch) {
                if (cb) cb(ch == UnsavedChoice::Save);
            }));
}

void FileDialogs::showTextInputDialog(const juce::String& title,
                                      const juce::String& label,
                                      const juce::String& initialValue,
                                      const juce::String& okText,
                                      std::function<void(const juce::String&)> onConfirmed)
{
    launchStyledDialog(title, new TextInputContent(label, initialValue, okText, std::move(onConfirmed)));
}

void FileDialogs::showNewProjectDialog(const PreferencesManager& prefs,
                                       std::function<void(const NewProjectOptions&)> onCreate)
{
    launchStyledDialog("New Project", new NewProjectContent(prefs, std::move(onCreate)));
}

void FileDialogs::showMissingAssetsDialog(const OpenProjectResult& openResult,
                                          ProjectManager& projectManager,
                                          std::function<void()> onAssetsChanged)
{
    launchStyledDialog("Nedostajuce datoteke i pluginovi",
        new MissingAssetsContent(openResult, projectManager, std::move(onAssetsChanged)), true);
}

void FileDialogs::showRestoreBackupDialog(const std::vector<BackupEntry>& backups,
                                          std::function<void(const juce::File&)> onRestore)
{
    launchStyledDialog("Restore from Backup", new RestoreBackupContent(backups, std::move(onRestore)), true);
}

void FileDialogs::showImportAudioOptionsDialog(int fileCount,
                                               double projectSampleRate,
                                               std::function<void(const ImportAudioOptions&)> onConfirm)
{
    launchStyledDialog("Import Audio Options",
        new ImportAudioOptionsContent(fileCount, projectSampleRate, std::move(onConfirm)));
}

void FileDialogs::showImportMidiOptionsDialog(const juce::String& fileName,
                                              std::function<void(const ImportMidiOptions&)> onConfirm)
{
    launchStyledDialog("Import MIDI Options",
        new ImportMidiOptionsContent(fileName, std::move(onConfirm)));
}

void FileDialogs::showImportTracksDialog(const juce::File& sourceProjectFile,
                                         const std::vector<ExternalTrackSummary>& tracks,
                                         std::function<void(const std::vector<int>&, bool)> onConfirm)
{
    launchStyledDialog("Import Tracks from Project",
        new ImportTracksContent(sourceProjectFile, tracks, std::move(onConfirm)), true);
}

void FileDialogs::showExportAudioDialog(const Project& project,
                                        ExportScope initialScope,
                                        const juce::File& defaultExportsDir,
                                        ExportService& exportService,
                                        std::function<void(const ExportResult&)> onComplete)
{
    launchStyledDialog("Export Audio",
        new ExportAudioContent(project, initialScope, defaultExportsDir, exportService, std::move(onComplete)));
}

void FileDialogs::showProjectSettingsDialog(const Project& currentProject,
                                            std::function<void(const Project&)> onApply)
{
    launchStyledDialog("Project Settings", new ProjectSettingsContent(currentProject, std::move(onApply)));
}

void FileDialogs::showProjectMediaCleanupDialog(ProjectManager& projectManager,
                                                std::function<void(const juce::String&)> onStatus)
{
    launchStyledDialog("Project Media and Cleanup",
        new MediaCleanupContent(projectManager, std::move(onStatus)), true);
}

void FileDialogs::showPreferencesDialog(PreferencesManager& prefsManager,
                                        std::function<void()> onSaved,
                                        StretchCache* stretchCache)
{
    launchStyledDialog("Preferences", new PreferencesContent(prefsManager, std::move(onSaved), stretchCache));
}

void FileDialogs::showAudioAsioSettingsDialog(AudioEngine& audioEngine,
                                              PreferencesManager& prefsManager,
                                              std::function<void(const juce::String&)> onStatus)
{
    launchStyledDialog("Audio / ASIO Settings",
        new AudioAsioSettingsContent(audioEngine, prefsManager, std::move(onStatus)), true);
}

} // namespace sluga
