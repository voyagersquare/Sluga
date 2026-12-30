#include "ui/MainComponent.h"

#include <juce_gui_extra/juce_gui_extra.h>

#if JUCE_WINDOWS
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
            // DWMWA_USE_IMMERSIVE_DARK_MODE = 20 (Windows 10 2004+ & Windows 11)
            DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
            // Subtle dark mica-friendly titlebar tint on Windows 11 (DWMWA_CAPTION_COLOR = 35)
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

} // namespace

class SlugaApplication : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override    { return "Sluga DAW"; }
    const juce::String getApplicationVersion() override { return SLUGA_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override          { return true; }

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

            // Simulate a few blocks of playback so meters & FFT spectrum show live studio energy!
            auto& engine = content->getAudioEngine();
            engine.play();
            juce::AudioBuffer<float> scratch(2, 512);
            float* ptrs[2] = { scratch.getWritePointer(0), scratch.getWritePointer(1) };
            for (int i = 0; i < 42; ++i)
                engine.renderBlock(nullptr, 0, ptrs, 2, 512, false);

            // 1. Arrangement + Device Chain (showing Twin & Tweed Amp + Pro EQ FFT!)
            content->selectTrack(2);
            content->setMainViewMode(sluga::MainViewMode::Arrangement);
            content->setBottomTab(sluga::BottomTab::DeviceChain);
            content->forceUiRefresh();
            saveComponentPng(*content, outDir.getChildFile("preview_arrangement_devices.png"));

            // 2. Split Hybrid View + Scale-Locked Piano Roll
            content->selectTrack(3);
            content->setMainViewMode(sluga::MainViewMode::Split);
            content->setBottomTab(sluga::BottomTab::PianoRoll);
            content->forceUiRefresh();
            saveComponentPng(*content, outDir.getChildFile("preview_split_pianoroll.png"));

            // 3. Session Clip Launcher + Fender Console Mixer
            content->selectTrack(0);
            content->setMainViewMode(sluga::MainViewMode::Session);
            content->setBottomTab(sluga::BottomTab::ConsoleMixer);
            content->forceUiRefresh();
            saveComponentPng(*content, outDir.getChildFile("preview_session_mixer.png"));

            // 4. Arrangement + Step Sequencer
            content->selectTrack(0);
            content->setMainViewMode(sluga::MainViewMode::Arrangement);
            content->setBottomTab(sluga::BottomTab::StepSequencer);
            content->forceUiRefresh();
            saveComponentPng(*content, outDir.getChildFile("preview_drums_sequencer.png"));

            // 5. Scrolled Arrangement regression check (scrollBeats = 7.5)
            content->selectTrack(2);
            content->setMainViewMode(sluga::MainViewMode::Arrangement);
            content->setBottomTab(sluga::BottomTab::DeviceChain);
            content->getArrangementView().setScrollBeats(7.5);
            content->forceUiRefresh();
            saveComponentPng(*content, outDir.getChildFile("preview_scrolled_arrangement.png"));

            engine.stop();
            quit();
            return;
        }

        mainWindow = std::make_unique<MainWindow>("Sluga DAW " + getApplicationVersion() + " - Ableton Live x Studio Pro Hybrid");
    }

    void shutdown() override
    {
        mainWindow.reset();
    }

    void systemRequestedQuit() override
    {
        quit();
    }

    class MainWindow : public juce::DocumentWindow
    {
    public:
        explicit MainWindow(const juce::String& name)
            : DocumentWindow(name, sluga::theme::bgDarkest, DocumentWindow::allButtons)
        {
            setUsingNativeTitleBar(true);
            setContentOwned(new sluga::MainComponent(true), true);
            setResizable(true, true);
            setResizeLimits(1080, 680, 4096, 2160);
            centreWithSize(1440, 860);
            setVisible(true);
            applyWindows11DarkTitleBar(this);
        }

        void closeButtonPressed() override
        {
            JUCEApplication::getInstance()->systemRequestedQuit();
        }
    };

private:
    std::unique_ptr<MainWindow> mainWindow;
};

START_JUCE_APPLICATION(SlugaApplication)
