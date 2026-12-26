#include "PluginLoader.h"
#include "PrivateFolder.h"

// The window is built with JUCE's full plugin hosting, which can open a
// plugin's editor. The command line tool and the tests are built without it.
#if JUCE_MODULE_AVAILABLE_juce_audio_processors
 #include <juce_audio_processors/juce_audio_processors.h>
#endif

#include <sys/stat.h>
#if JUCE_LINUX
 #include <sys/utsname.h>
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

/** The folder that holds the builds copied to be loaded from. */
juce::File loadedCopiesFolder()
{
    if (const auto chosen = juce::SystemStats::getEnvironmentVariable ("DAWBOX_LOADED", {}); chosen.isNotEmpty())
        return juce::File::getCurrentWorkingDirectory().getChildFile (chosen);

    if (const auto brew = brewFolder(); brew != juce::File())
    {
        // One private directory per host process. Quitting removes every
        // loaded copy. After a crash the keg still owns the leftovers.
        static const juce::TemporaryFile live (brew.getChildFile (".loaded"));
        return live.getFile();
    }

   #if JUCE_LINUX
    // On disk, in the user's cache folder. The temporary folder on Linux is
    // often kept in memory, and is small.
    const auto cache = juce::SystemStats::getEnvironmentVariable ("XDG_CACHE_HOME", {});

    return (juce::File::isAbsolutePath (cache) ? juce::File (cache) : juce::File ("~/.cache")).getChildFile ("dawbox/loaded");
   #else
    return juce::File::getSpecialLocation (juce::File::tempDirectory)
                          .getChildFile ("dawbox-loaded");
   #endif
}

/** Where a build is copied to be loaded from: a folder of its own, named after
    where the plugin lives and which build it is. */
juce::File privateCopyOf (const juce::File& bundle)
{
    const auto stamp = buildStampOf (bundle);

    if (stamp.isEmpty())
        return bundle;  // nothing to copy: loading it will say what is wrong

    const auto copy = loadedCopiesFolder()
                          .getChildFile (juce::String::toHexString (bundle.getFullPathName().hashCode64()) + "-" + stamp)
                          .getChildFile (bundle.getFileName());

    if (! copy.isDirectory())
        copyBundle (bundle, copy);

    return copy;
}

} // namespace

juce::Array<juce::File> binariesOf (const juce::File& bundle)
{
   #if JUCE_LINUX
    // Match Steinberg's Linux loader, including the current machine name.
    // A README or an ARM library cannot make an x86 build usable.
    struct utsname machine {};
    if (::uname (&machine) != 0)
        return {};

    const auto binary = bundle.getChildFile ("Contents").getChildFile (juce::String (machine.machine) + "-linux")
                              .getChildFile (bundle.getFileNameWithoutExtension() + ".so");
    if (binary.existsAsFile())
        return { binary };

    return {};
   #else
    return bundle.getChildFile ("Contents/MacOS").findChildFiles (juce::File::findFiles, false);
   #endif
}

juce::String buildStampOf (const juce::File& bundle)
{
    juce::int64 newest = 0;
    juce::int64 size = 0;

    // A swap can preserve both size and modification time. Include the
    // identity of the bundle and each binary without reading their contents
    // on every poll. Order must be stable for bundles with several binaries.
    auto identity = juce::String::toHexString (bundle.getFileIdentifier());
    auto binaries = binariesOf (bundle);
    binaries.sort();

    for (const auto& binary : binaries)
    {
        struct stat info {};
        if (::stat (binary.getFullPathName().toRawUTF8(), &info) != 0)
            return {};

       #if JUCE_LINUX
        const auto modified = info.st_mtim;
        const auto changed = info.st_ctim;
       #else
        const auto modified = info.st_mtimespec;
        const auto changed = info.st_ctimespec;
       #endif
        newest = juce::jmax (newest, static_cast<juce::int64> (modified.tv_sec) * 1000 + modified.tv_nsec / 1000000);
        size += info.st_size;
        identity << "-" << juce::String::toHexString (info.st_ino)
                 << "-" << juce::String::toHexString (changed.tv_sec) << "-" << juce::String::toHexString (changed.tv_nsec);
    }

    return size == 0 ? juce::String() : juce::String::toHexString (newest) + "-" + juce::String::toHexString (size)
                                        + "-" + juce::String::toHexString (identity.hashCode64());
}

void copyBundle (const juce::File& source, const juce::File& destination)
{
    if (! destination.getParentDirectory().createDirectory())
        throw Failure ("Can't create the folder: " + destination.getParentDirectory().getFullPathName());

    // Copied under another name and then renamed, so a half-made copy is never
    // mistaken for the plugin.
    const auto unfinished = destination.getSiblingFile (destination.getFileName() + ".copying");
    unfinished.deleteRecursively();

   #if JUCE_LINUX
    // cp -a keeps everything about the folder: dates, permissions, links.
    // Copying "source/." copies what is in it, even if it is itself a link.
    juce::ChildProcess copy;

    if (! copy.start (juce::StringArray { "cp", "-a", source.getFullPathName() + "/.", unfinished.getFullPathName() }))
        throw Failure ("Couldn't run cp to copy the plugin");
   #else
    // ditto keeps everything about a bundle, its code signature included.
    juce::ChildProcess copy;

    if (! copy.start (juce::StringArray { "/usr/bin/ditto", source.getFullPathName(), unfinished.getFullPathName() }))
        throw Failure ("Couldn't run ditto to copy the plugin");
   #endif

    const auto output = copy.readAllProcessOutput();

    // The copy can close its output pipe before it exits. JUCE reports
    // a zero status for a process that is still running.
    if (! copy.waitForProcessToFinish (-1) || copy.getExitCode() != 0 || ! unfinished.moveFileTo (destination))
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

std::optional<int> sidechainInputOf (const juce::AudioPluginInstance& plugin)
{
    const auto* first = plugin.getBus (true, 0);

    if (first == nullptr)
        return std::nullopt;

    if (plugin.getPluginDescription().isInstrument && ! first->isEnabledByDefault())
        return 0;

    return plugin.getBusCount (true) > 1 ? std::optional<int> (1) : std::nullopt;
}

bool isMidiController (const juce::AudioProcessorParameter& parameter)
{
    return ! parameter.isAutomatable() && parameter.getName (256).startsWith ("MIDI CC ");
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
        if (! isMidiController (*parameter))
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
