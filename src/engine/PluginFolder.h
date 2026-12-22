#pragma once

#include <juce_core/juce_core.h>

#include <vector>

namespace dawbox
{

/** dawbox's own plugin folder: the only place it ever looks for plugins by
    itself, and nowhere a DAW looks. It can hold several builds of one plugin
    side by side, each in a subfolder whose name is that build's label:

        Plugins/REM.vst3                 the unlabelled, everyday build
        Plugins/softer-reverb/REM.vst3   another build, labelled "softer-reverb"

    It is ~/Library/Application Support/dawbox/Plugins (on Linux,
    ~/.config/dawbox/Plugins), unless the environment variable DAWBOX_PLUGINS
    names another folder. */
juce::File pluginFolder();

struct InstalledPlugin
{
    juce::String name;
    juce::String label;  // empty for the unlabelled build
    juce::File path;

    /** Whether it is an instrument, as the VST3 says of itself in its
        moduleinfo.json: nothing is loaded to find out. True for one that
        doesn't say. */
    bool mayBeInstrument = true;
};

/** Everything in the plugin folder, by name and then label. */
std::vector<InstalledPlugin> listInstalledPlugins();

/** Copies a .vst3 into the plugin folder, replacing the build already there
    under the same label, and returns where it went. Throws Failure. */
juce::File installPlugin (const juce::File& bundle, const juce::String& label);

} // namespace dawbox
