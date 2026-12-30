#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <map>
#include <memory>
#include <vector>

namespace sluga
{

class PluginHost
{
public:
    PluginHost();
    ~PluginHost();

    void scanDefaultVst3Directories();
    std::vector<juce::PluginDescription> getAvailablePlugins() const;
    bool hasPluginIdentifier(const juce::String& pluginIdentifier) const;

    // Create/retrieve a live plugin instance bound to a DeviceState id
    std::shared_ptr<juce::AudioPluginInstance> getOrCreateInstance(const juce::String& deviceId,
                                                                   const juce::String& pluginIdentifier,
                                                                   double sampleRate,
                                                                   int blockSize,
                                                                   juce::String* errorOut = nullptr);
    std::shared_ptr<juce::AudioPluginInstance> findExistingInstance(const juce::String& deviceId) const;
    int getInstanceLatencySamples(const juce::String& deviceId) const;

    juce::String getPluginStateBase64(const juce::String& deviceId) const;
    bool setPluginStateBase64(const juce::String& deviceId, const juce::String& base64State);

    void removeInstance(const juce::String& deviceId);
    void prepareAllInstances(double sampleRate, int blockSize);
    void openPluginEditor(const juce::String& deviceId, const juce::String& title);
    void closeAllEditors();

private:
    class PluginEditorWindow : public juce::DocumentWindow
    {
    public:
        PluginEditorWindow(const juce::String& title,
                           juce::AudioProcessorEditor* editor,
                           std::function<void()> onCloseCb);
        void closeButtonPressed() override;
    private:
        std::function<void()> onClose;
    };

    juce::File getPluginCacheFile() const;
    void loadCachedList();
    void saveCachedList() const;

    juce::AudioPluginFormatManager formatManager;
    juce::KnownPluginList knownPlugins;
    mutable juce::CriticalSection lock;

    std::map<juce::String, std::shared_ptr<juce::AudioPluginInstance>> instances;
    std::map<juce::String, std::unique_ptr<PluginEditorWindow>> editorWindows;
};

} // namespace sluga
