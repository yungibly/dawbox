#include "PluginFolder.h"

#include "PluginLoader.h"
#include "Scenario.h"

#include <algorithm>

namespace dawbox
{

namespace
{

bool mayBeInstrument (const juce::File& bundle)
{
    const auto info = bundle.getChildFile ("Contents/Resources/moduleinfo.json");

    // It is JSON but for commas JUCE's reader won't have. "Instrument" is one
    // of the kinds of plugin the format has a word for, and is written so.
    return ! info.existsAsFile() || info.loadFileAsString().contains ("\"Instrument\"");
}

} // namespace

juce::File pluginFolder()
{
    if (const auto chosen = juce::SystemStats::getEnvironmentVariable ("DAWBOX_PLUGINS", {}); chosen.isNotEmpty())
        return juce::File::getCurrentWorkingDirectory().getChildFile (chosen);

   #if JUCE_LINUX
    // ~/.config/dawbox/Plugins
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("dawbox/Plugins");
   #else
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Application Support/dawbox/Plugins");
   #endif
}

std::vector<InstalledPlugin> listInstalledPlugins()
{
    const auto folder = pluginFolder();
    std::vector<InstalledPlugin> plugins;

    for (const auto& bundle : folder.findChildFiles (juce::File::findDirectories, true, "*.vst3"))
    {
        const auto label = bundle.getParentDirectory().getRelativePathFrom (folder);

        // A bundle found inside another bundle is part of that plugin, not one of ours.
        if (label.containsIgnoreCase (".vst3"))
            continue;

        plugins.push_back ({ bundle.getFileNameWithoutExtension(), label == "." ? juce::String() : label, bundle, mayBeInstrument (bundle) });
    }

    std::sort (plugins.begin(), plugins.end(), [] (const InstalledPlugin& a, const InstalledPlugin& b)
    {
        const auto byName = a.name.compareIgnoreCase (b.name);
        return byName != 0 ? byName < 0 : a.label.compareIgnoreCase (b.label) < 0;
    });

    return plugins;
}

juce::File installPlugin (const juce::File& bundle, const juce::String& label)
{
    if (! bundle.hasFileExtension ("vst3"))
        throw Failure ("dawbox hosts VST3 plugins (.vst3), which this is not: " + bundle.getFullPathName());

    if (! bundle.isDirectory())
        throw Failure ("No plugin at: " + bundle.getFullPathName());

    if (label.containsAnyOf ("/\\:") || label.startsWithChar ('.'))
        throw Failure ("A label is one folder name, so it can't contain / \\ or : or start with a dot: \"" + label + "\"");

    const auto folder = label.isEmpty() ? pluginFolder() : pluginFolder().getChildFile (label);
    const auto destination = folder.getChildFile (bundle.getFileName());

    // The old build is removed first, never written over: a dawbox that still
    // has it loaded keeps running the code it has until it lets go of it.
    if (destination.exists() && ! destination.deleteRecursively())
        throw Failure ("Can't replace the build already at: " + destination.getFullPathName());

    copyBundle (bundle, destination);
    return destination;
}

} // namespace dawbox
