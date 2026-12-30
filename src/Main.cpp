#include "ui/MainComponent.h"

#include <juce_gui_extra/juce_gui_extra.h>

#if JUCE_WINDOWS
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
  #include <dwmapi.h>
#endif

namespace
{

void applyWindows11DarkTitleBar(juce::Component* window)
{
#if JUCE_WINDOWS
    if (window == nullptr)
        return;
    if (auto* peer = window->getPeer())
    {
        HWND hwnd = static_cast<HWND>(peer->getNativeHandle());
        if (hwnd != nullptr)
        {
            BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
            COLORREF captionColor = RGB(22, 26, 34);
            DwmSetWindowAttribute(hwnd, 35, &captionColor, sizeof(captionColor));
        }
    }
#else
    juce::ignoreUnused(window);
#endif
}

bool saveComponentPng(juce::Component& comp, const juce::File& outFile)
{
    auto img = comp.createComponentSnapshot(comp.getLocalBounds(), true, 1.0f);
    juce::PNGImageFormat png;
    outFile.deleteFile();
    if (auto stream = outFile.createOutputStream())
        return png.writeImageToStream(img, *stream);
    return false;
}

juce::File extractSlugaFileFromCommandLine(const juce::String& commandLine)
{
    auto trimmed = commandLine.trim();
    if (trimmed.isEmpty() || trimmed.contains("--render-preview"))
        return {};
    if (trimmed.startsWithChar('"') && trimmed.endsWithChar('"') && trimmed.length() >= 2)
        trimmed = trimmed.substring(1, trimmed.length() - 1);

    const juce::File candidate(trimmed);
    if (candidate.existsAsFile() && candidate.hasFileExtension(".sluga"))
        return candidate;

    // Fallback: parse space-delimited tokens if extra flags were passed
    juce::StringArray tokens;
    tokens.addTokens(commandLine, true);
    for (auto t : tokens)
    {
        t = t.unquoted().trim();
        const juce::File f(t);
        if (f.existsAsFile() && f.hasFileExtension(".sluga"))
            return f;
    }
    return {};
}

} // namespace

class SlugaApplication : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override    { return "Sluga DAW"; }
    const juce::String getApplicationVersion() override { return SLUGA_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override          { return false; }

    void initialise(const juce::String& commandLine) override
    {
        const bool previewMode = commandLine.contains("--render-preview");

        if (previewMode)
        {
            juce::String outDirPath = commandLine.fromFirstOccurrenceOf("--render-preview", false, false).trim();
            if (outDirPath.isEmpty())
                outDirPath = ".";
            juce::File outDir(outDirPath);
            outDir.createDirectory();

            auto content = std::make_unique<sluga::MainComponent>(false);
            content->setBounds(0, 0, 1440, 860);

            auto& engine = content->getAudioEngine();
            engine.play();
            juce::AudioBuffer<float> scratch(2, 512);
            float* ptrs[2] = { scratch.getWritePointer(0), scratch.getWritePointer(1) };
            for (int i = 0; i < 42; ++i)
                engine.renderBlock(nullptr, 0, ptrs, 2, 512, false);

            content->selectTrack(2);
            content->setMainViewMode(sluga::MainViewMode::Arrangement);
            content->setBottomTab(sluga::BottomTab::DeviceChain);
            content->forceUiRefresh();
            saveComponentPng(*content, outDir.getChildFile("preview_arrangement_devices.png"));

            content->selectTrack(3);
            content->setMainViewMode(sluga::MainViewMode::Split);
            content->setBottomTab(sluga::BottomTab::PianoRoll);
            content->forceUiRefresh();
            saveComponentPng(*content, outDir.getChildFile("preview_split_pianoroll.png"));

            content->selectTrack(0);
            content->setMainViewMode(sluga::MainViewMode::Session);
            content->setBottomDockHeight(350);
            content->setBottomTab(sluga::BottomTab::ConsoleMixer);
            content->forceUiRefresh();
            saveComponentPng(*content, outDir.getChildFile("preview_session_mixer.png"));

            content->selectTrack(2);
            content->setMainViewMode(sluga::MainViewMode::Arrangement);
            content->setBottomDockHeight(410);
            content->setBottomTab(sluga::BottomTab::ConsoleMixer);
            content->forceUiRefresh();
            saveComponentPng(*content, outDir.getChildFile("preview_console_mixer.png"));

            content->setBottomDockHeight(225);
            content->forceUiRefresh();
            saveComponentPng(*content, outDir.getChildFile("preview_console_mixer_compact.png"));
            content->setBottomDockHeight(310);

            content->selectTrack(0);
            content->setMainViewMode(sluga::MainViewMode::Arrangement);
            content->setBottomTab(sluga::BottomTab::StepSequencer);
            content->forceUiRefresh();
            saveComponentPng(*content, outDir.getChildFile("preview_drums_sequencer.png"));

            content->selectTrack(2);
            content->setMainViewMode(sluga::MainViewMode::Arrangement);
            content->setBottomTab(sluga::BottomTab::DeviceChain);
            content->getArrangementView().setScrollBeats(7.5);
            content->forceUiRefresh();
            saveComponentPng(*content, outDir.getChildFile("preview_scrolled_arrangement.png"));

            content->selectTrack(4);
            content->setMainViewMode(sluga::MainViewMode::Arrangement);
            content->setBottomTab(sluga::BottomTab::WarpEditor);
            engine.mutateClipWarpFast(4, false, 0, [](sluga::Clip& c) {
                if (c.audio.isValid())
                {
                    const int64_t midSample = static_cast<int64_t>(c.audio.buffer->getNumSamples()) / 2;
                    const int64_t qSample = static_cast<int64_t>(c.audio.buffer->getNumSamples()) / 4;
                    const int64_t q3Sample = (static_cast<int64_t>(c.audio.buffer->getNumSamples()) * 3) / 4;
                    sluga::TransientCandidate manual;
                    manual.samplePosition = midSample;
                    manual.strength = 1.0f;
                    manual.userCreated = true;
                    c.analysisSummary.transients.push_back(manual);
                    c.warpMap.ensureMarkerAtSource(qSample, 128, false);
                    c.warpMap.ensureMarkerAtSource(q3Sample, 128, false);
                    if (auto mIdx = c.warpMap.ensureMarkerAtSource(midSample, 128, false))
                    {
                        const double curBeat = c.warpMap[*mIdx].beatPosition;
                        c.warpMap.moveMarkerBeat(*mIdx, curBeat + 0.35, 0.0, false);
                    }
                }
            }, false, false);
            content->forceUiRefresh();
            saveComponentPng(*content, outDir.getChildFile("preview_warp_editor.png"));

            engine.stop();
            content->markCleanShutdown();
            quit();
            return;
        }

        mainWindow = std::make_unique<MainWindow>();

        // Support opening a .sluga project by double-clicking it in Windows Explorer
        const juce::File startupFile = extractSlugaFileFromCommandLine(commandLine);
        if (startupFile.existsAsFile())
        {
            juce::MessageManager::callAsync([this, startupFile]() {
                if (mainWindow && mainWindow->getMainComponent())
                    mainWindow->getMainComponent()->openProjectFromExternalPath(startupFile);
            });
        }
        else
        {
            // Offer crash recovery if previous session terminated uncleanly
            juce::MessageManager::callAsync([this]() {
                if (mainWindow && mainWindow->getMainComponent())
                    mainWindow->getMainComponent()->checkCrashRecoveryOnStartup();
            });
        }
    }

    void anotherInstanceStarted(const juce::String& commandLine) override
    {
        if (mainWindow)
        {
            mainWindow->toFront(true);
            const juce::File f = extractSlugaFileFromCommandLine(commandLine);
            if (f.existsAsFile() && mainWindow->getMainComponent())
                mainWindow->getMainComponent()->openProjectFromExternalPath(f);
        }
    }

    void shutdown() override
    {
        if (mainWindow && mainWindow->getMainComponent())
            mainWindow->getMainComponent()->markCleanShutdown();
        mainWindow.reset();
    }

    void systemRequestedQuit() override
    {
        if (mainWindow && mainWindow->getMainComponent())
            mainWindow->getMainComponent()->requestApplicationClose();
        else
            quit();
    }

    class MainWindow : public juce::DocumentWindow
    {
    public:
        MainWindow()
            : DocumentWindow("Sluga DAW " + juce::String(SLUGA_VERSION_STRING),
                             sluga::theme::bgDarkest,
                             DocumentWindow::allButtons)
        {
            setUsingNativeTitleBar(true);
            mainComp = new sluga::MainComponent(true);
            mainComp->onWindowTitleChanged = [this](const juce::String& title) { setName(title); };
            mainComp->onQuitApproved = []() { JUCEApplication::getInstance()->quit(); };
            setContentOwned(mainComp, true);
            setName(mainComp->getWindowTitle());
            setResizable(true, true);
            setResizeLimits(1080, 680, 4096, 2160);
            centreWithSize(1440, 860);
            setVisible(true);
            applyWindows11DarkTitleBar(this);
        }

        sluga::MainComponent* getMainComponent() { return mainComp; }

        void closeButtonPressed() override
        {
            if (mainComp)
                mainComp->requestApplicationClose();
            else
                JUCEApplication::getInstance()->quit();
        }

    private:
        sluga::MainComponent* mainComp = nullptr;
    };

private:
    std::unique_ptr<MainWindow> mainWindow;
};

START_JUCE_APPLICATION(SlugaApplication)
