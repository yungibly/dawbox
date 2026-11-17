#include "PluginLoader.h"

// The window is built with JUCE's full plugin hosting, which can open a
// plugin's editor. The command line tool and the tests are built without it.
#if JUCE_MODULE_AVAILABLE_juce_audio_processors
 #include <juce_audio_processors/juce_audio_processors.h>
#endif

namespace dawbox
{

namespace
{

#if JUCE_MODULE_AVAILABLE_juce_audio_processors
using Vst3Format = juce::VST3PluginFormat;
#else
using Vst3Format = juce::VST3PluginFormatHeadless;
#endif

// JUCE's VST3 host keeps a plugin's own saved data inside a wrapper of its own.
const char* const wrapperTag = "VST3PluginState";
const char* const pluginDataTag = "IComponent";

/** Where a build is copied to be loaded from: a folder of its own, named after
    where the plugin lives and which build it is. */
juce::File privateCopyOf (const juce::File& bundle)
{
    const auto stamp = buildStampOf (bundle);

    if (stamp.isEmpty())
        return bundle;  // nothing to copy: loading it will say what is wrong

    const auto copy = juce::File::getSpecialLocation (juce::File::tempDirectory)
                          .getChildFile ("dawbox-loaded")
                          .getChildFile (juce::String::toHexString (bundle.getFullPathName().hashCode64()) + "-" + stamp)
                          .getChildFile (bundle.getFileName());

    if (! copy.isDirectory())
        copyBundle (bundle, copy);

    return copy;
}

} // namespace

juce::String buildStampOf (const juce::File& bundle)
{
    juce::int64 newest = 0;
    juce::int64 size = 0;

    for (const auto& binary : bundle.getChildFile ("Contents/MacOS").findChildFiles (juce::File::findFiles, false))
    {
        newest = juce::jmax (newest, binary.getLastModificationTime().toMilliseconds());
        size += binary.getSize();
    }

    return size == 0 ? juce::String() : juce::String::toHexString (newest) + "-" + juce::String::toHexString (size);
}

void copyBundle (const juce::File& source, const juce::File& destination)
{
    if (! destination.getParentDirectory().createDirectory())
        throw Failure ("Can't create the folder: " + destination.getParentDirectory().getFullPathName());

    // Copied under another name and then renamed, so a half-made copy is never
    // mistaken for the plugin.
    const auto unfinished = destination.getSiblingFile (destination.getFileName() + ".copying");
    unfinished.deleteRecursively();

    // ditto keeps everything about a bundle, its code signature included.
    juce::ChildProcess copy;

    if (! copy.start (juce::StringArray { "/usr/bin/ditto", source.getFullPathName(), unfinished.getFullPathName() }))
        throw Failure ("Couldn't run ditto to copy the plugin");

    const auto output = copy.readAllProcessOutput();

    if (copy.getExitCode() != 0 || ! unfinished.moveFileTo (destination))
    {
        unfinished.deleteRecursively();
        throw Failure ("Couldn't copy the plugin to " + destination.getFullPathName() + (output.isEmpty() ? juce::String() : ": " + output.trim()));
    }
}

std::unique_ptr<juce::AudioPluginInstance> loadPlugin (const juce::File& bundle, double sampleRate, int blockSize, bool fromPrivateCopy)
{
    const auto path = bundle.getFullPathName();

    if (bundle.hasFileExtension ("component"))
        throw Failure ("dawbox hosts VST3 only, and this is an Audio Unit: " + path
                       + "\nAn Audio Unit can't be loaded from a chosen file: macOS supplies whichever copy is installed"
                         " system-wide. Point at the plugin's .vst3 build instead.");

    if (! bundle.hasFileExtension ("vst3"))
        throw Failure ("dawbox hosts VST3 plugins (.vst3), which this is not: " + path);

    if (! bundle.exists())
        throw Failure ("No plugin at: " + path);

    juce::AudioPluginFormatManager formats;
    formats.addFormat (std::make_unique<Vst3Format>());

    const auto loadedFrom = (fromPrivateCopy ? privateCopyOf (bundle) : bundle).getFullPathName();
    juce::OwnedArray<juce::PluginDescription> found;

    for (auto* format : formats.getFormats())
        if (format->fileMightContainThisPluginType (loadedFrom))
            format->findAllTypesForFile (found, loadedFrom);

    if (found.isEmpty())
        throw Failure ("No plugin found inside: " + path);

    juce::String error;
    auto instance = formats.createPluginInstance (*found.getFirst(), sampleRate, blockSize, error);

    if (instance == nullptr)
        throw Failure ("Couldn't load " + path + ": " + error);

    return instance;
}

juce::String parameterId (const juce::AudioProcessorParameter& parameter)
{
    if (const auto* hosted = dynamic_cast<const juce::HostedAudioProcessorParameter*> (&parameter))
        return hosted->getParameterID();

    return {};
}

juce::AudioProcessorParameter& findParameter (juce::AudioPluginInstance& plugin, const juce::String& idOrName)
{
    // A plugin built with JUCE gives each parameter a text ID in its source
    // ("mix"), but its VST3 only carries a number worked out from that text.
    // Work out the same number, so a scenario can use the ID the plugin's own
    // code uses: the one name for a parameter that never changes.
    const auto fromSourceId = juce::String (juce::VST3ClientExtensions::convertJuceParameterId (idOrName));

    // IDs first, across the whole plugin: a parameter must not be shadowed by
    // another one that happens to be named like its ID.
    for (auto* parameter : plugin.getParameters())
        if (const auto id = parameterId (*parameter); id == fromSourceId || id == idOrName)
            return *parameter;

    for (auto* parameter : plugin.getParameters())
        if (parameter->getName (256).equalsIgnoreCase (idOrName))
            return *parameter;

    juce::StringArray available;

    for (auto* parameter : plugin.getParameters())
        available.add (parameter->getName (256));

    throw Failure (plugin.getName() + " has no parameter called \"" + idOrName + "\". It has: "
                   + (available.isEmpty() ? juce::String ("none") : available.joinIntoString (", ")));
}

float toNormalised (const juce::AudioProcessorParameter& parameter, const ParamValue& value)
{
    if (value.normalised.has_value())
        return *value.normalised;

    return juce::jlimit (0.0f, 1.0f, parameter.getValueForText (value.text));
}

juce::MemoryBlock readStateFile (const juce::File& stateFile)
{
    juce::MemoryBlock saved;

    if (! stateFile.existsAsFile() || ! stateFile.loadFileAsData (saved))
        throw Failure ("Can't read the plugin state at: " + stateFile.getFullPathName());

    return saved;
}

void restoreState (juce::AudioPluginInstance& plugin, const juce::MemoryBlock& saved)
{
    // JUCE's VST3 host passes a plugin its data only when it arrives inside
    // the wrapper the host writes itself, so build that wrapper around it.
    juce::XmlElement wrapper (wrapperTag);
    wrapper.createNewChildElement (pluginDataTag)->addTextElement (saved.toBase64Encoding());

    juce::MemoryBlock wrapped;
    juce::AudioProcessor::copyXmlToBinary (wrapper, wrapped);
    plugin.setStateInformation (wrapped.getData(), static_cast<int> (wrapped.getSize()));
}

juce::MemoryBlock saveState (juce::AudioPluginInstance& plugin)
{
    juce::MemoryBlock wrapped;
    plugin.getStateInformation (wrapped);

    // The reverse of restoreState: take the plugin's own data out of the wrapper.
    juce::MemoryBlock saved;

    if (const auto wrapper = juce::AudioProcessor::getXmlFromBinary (wrapped.getData(), static_cast<int> (wrapped.getSize())))
        if (const auto* pluginData = wrapper->getChildByName (pluginDataTag))
            if (saved.fromBase64Encoding (pluginData->getAllSubText()))
                return saved;

    throw Failure (plugin.getName() + " gave no state to save");
}

} // namespace dawbox
