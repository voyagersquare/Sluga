#include "engine/PluginHost.h"

namespace sluga
{

PluginHost::PluginEditorWindow::PluginEditorWindow(const juce::String& title,
                                                   juce::AudioProcessorEditor* editor,
                                                   std::function<void()> onCloseCb)
    : juce::DocumentWindow(title, juce::Colour(0xff14171d), juce::DocumentWindow::closeButton),
      onClose(std::move(onCloseCb))
{
    setUsingNativeTitleBar(true);
    setContentOwned(editor, true);
    setResizable(editor->isResizable(), false);
    centreWithSize(getWidth(), getHeight());
    setVisible(true);
}

void PluginHost::PluginEditorWindow::closeButtonPressed()
{
    if (onClose)
        onClose();
}

PluginHost::PluginHost()
{
    juce::addDefaultFormatsToManager(formatManager);
    loadCachedList();
}

PluginHost::~PluginHost()
{
    closeAllEditors();
    instances.clear();
}

juce::File PluginHost::getPluginCacheFile() const
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("SlugaDAW")
        .getChildFile("vst3_plugins.xml");
}

void PluginHost::loadCachedList()
{
    const auto file = getPluginCacheFile();
    if (file.existsAsFile())
    {
        if (auto xml = juce::XmlDocument::parse(file))
            knownPlugins.recreateFromXml(*xml);
    }
}

void PluginHost::saveCachedList() const
{
    const auto file = getPluginCacheFile();
    file.getParentDirectory().createDirectory();
    if (auto xml = knownPlugins.createXml())
        xml->writeTo(file);
}

void PluginHost::scanDefaultVst3Directories()
{
    const juce::ScopedLock sl(lock);
    for (int i = 0; i < formatManager.getNumFormats(); ++i)
    {
        auto* fmt = formatManager.getFormat(i);
        if (!fmt || !fmt->canScanForPlugins())
            continue;

        auto paths = fmt->getDefaultLocationsToSearch();
        juce::FileSearchPath existingPaths;
        for (int p = 0; p < paths.getNumPaths(); ++p)
        {
            if (paths[p].exists())
                existingPaths.add(paths[p]);
        }

        if (existingPaths.getNumPaths() == 0)
            continue;

        juce::PluginDirectoryScanner scanner(knownPlugins, *fmt, existingPaths, true, juce::File(), false);
        juce::String pluginName;
        int safetyLimit = 0;
        while (scanner.scanNextFile(true, pluginName) && safetyLimit++ < 500)
        {
        }
    }
    saveCachedList();
}

std::vector<juce::PluginDescription> PluginHost::getAvailablePlugins() const
{
    const juce::ScopedLock sl(lock);
    std::vector<juce::PluginDescription> out;
    for (const auto& desc : knownPlugins.getTypes())
        out.push_back(desc);
    return out;
}

bool PluginHost::hasPluginIdentifier(const juce::String& pluginIdentifier) const
{
    if (pluginIdentifier.isEmpty())
        return true;
    const juce::ScopedLock sl(lock);
    for (const auto& d : knownPlugins.getTypes())
    {
        if (d.createIdentifierString() == pluginIdentifier
            || d.fileOrIdentifier == pluginIdentifier
            || d.name == pluginIdentifier)
            return true;
    }
    return false;
}

juce::String PluginHost::getPluginStateBase64(const juce::String& deviceId) const
{
    const juce::ScopedLock sl(lock);
    auto it = instances.find(deviceId);
    if (it == instances.end() || !it->second)
        return {};
    juce::MemoryBlock block;
    it->second->getStateInformation(block);
    return block.toBase64Encoding();
}

bool PluginHost::setPluginStateBase64(const juce::String& deviceId, const juce::String& base64State)
{
    if (base64State.isEmpty())
        return false;
    const juce::ScopedLock sl(lock);
    auto it = instances.find(deviceId);
    if (it == instances.end() || !it->second)
        return false;
    juce::MemoryBlock block;
    if (!block.fromBase64Encoding(base64State))
        return false;
    it->second->setStateInformation(block.getData(), static_cast<int>(block.getSize()));
    return true;
}

std::shared_ptr<juce::AudioPluginInstance> PluginHost::getOrCreateInstance(const juce::String& deviceId,
                                                                           const juce::String& pluginIdentifier,
                                                                           double sampleRate,
                                                                           int blockSize,
                                                                           juce::String* errorOut)
{
    const juce::ScopedLock sl(lock);
    if (auto it = instances.find(deviceId); it != instances.end())
        return it->second;

    if (pluginIdentifier.isEmpty())
        return nullptr;

    std::unique_ptr<juce::PluginDescription> foundDesc;
    for (const auto& d : knownPlugins.getTypes())
    {
        if (d.createIdentifierString() == pluginIdentifier || d.fileOrIdentifier == pluginIdentifier || d.name == pluginIdentifier)
        {
            foundDesc = std::make_unique<juce::PluginDescription>(d);
            break;
        }
    }

    if (!foundDesc)
    {
        if (errorOut)
            *errorOut = "VST3 plugin not found in scanned list: " + pluginIdentifier;
        return nullptr;
    }

    juce::String err;
    auto inst = formatManager.createPluginInstance(*foundDesc, sampleRate, blockSize, err);
    if (!inst)
    {
        if (errorOut)
            *errorOut = err;
        return nullptr;
    }

    inst->prepareToPlay(sampleRate, blockSize);
    std::shared_ptr<juce::AudioPluginInstance> shared(std::move(inst));
    instances[deviceId] = shared;
    return shared;
}

std::shared_ptr<juce::AudioPluginInstance> PluginHost::findExistingInstance(const juce::String& deviceId) const
{
    const juce::ScopedLock sl(lock);
    if (auto it = instances.find(deviceId); it != instances.end())
        return it->second;
    return nullptr;
}

int PluginHost::getInstanceLatencySamples(const juce::String& deviceId) const
{
    const juce::ScopedLock sl(lock);
    if (auto it = instances.find(deviceId); it != instances.end() && it->second)
        return std::max(0, it->second->getLatencySamples());
    return 0;
}

void PluginHost::removeInstance(const juce::String& deviceId)
{
    const juce::ScopedLock sl(lock);
    editorWindows.erase(deviceId);
    instances.erase(deviceId);
}

void PluginHost::prepareAllInstances(double sampleRate, int blockSize)
{
    const juce::ScopedLock sl(lock);
    for (auto& [id, inst] : instances)
        if (inst)
            inst->prepareToPlay(sampleRate, blockSize);
}

void PluginHost::openPluginEditor(const juce::String& deviceId, const juce::String& title)
{
    const juce::ScopedLock sl(lock);
    if (auto wIt = editorWindows.find(deviceId); wIt != editorWindows.end() && wIt->second)
    {
        wIt->second->toFront(true);
        return;
    }

    auto it = instances.find(deviceId);
    if (it == instances.end() || !it->second)
        return;

    auto* editor = it->second->hasEditor()
        ? it->second->createEditorAndMakeActive()
        : new juce::GenericAudioProcessorEditor(*it->second);

    if (!editor)
        return;

    editorWindows[deviceId] = std::make_unique<PluginEditorWindow>(
        title, editor, [this, deviceId]() {
            juce::MessageManager::callAsync([this, deviceId]() {
                const juce::ScopedLock inner(lock);
                editorWindows.erase(deviceId);
            });
        });
}

void PluginHost::closeAllEditors()
{
    const juce::ScopedLock sl(lock);
    editorWindows.clear();
}

} // namespace sluga
