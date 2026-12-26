#pragma once

#include <juce_core/juce_core.h>

#include <vector>

namespace dawbox
{

/** The only place dawbox looks for plugins on its own. DAWBOX_PLUGINS
    overrides the default. A label keeps a second build beside the first:

        Plugins/REM.vst3
        Plugins/softer-reverb/REM.vst3 */
juce::File pluginFolder();

/** Use this before scanning or changing the library. Invalid overrides must
    never turn a system plugin folder into dawbox's private folder. */
juce::File checkedPluginFolder();

struct InstalledPlugin
{
    juce::String name;
    juce::String label;
    juce::File path;
    bool mayBeInstrument = true;  // include unknown builds in the instrument menu
    juce::String kind = "unknown";
    juce::String version;
    juce::String build;
    bool managed = false;  // dawbox installed this copy and may remove it
};

/** Reads a bundle's metadata without running its code. */
InstalledPlugin inspectInstalledPlugin (const juce::File& bundle, const juce::String& label);
juce::var describeInstalledPlugin (const InstalledPlugin&);

/** Builds in the private folder, by name and then label. */
std::vector<InstalledPlugin> listInstalledPlugins();

/** Checks a copy of a .vst3, then swaps it into place. The CLI supplies its
    out-of-process check so even a plugin crash leaves no staged files. */
using CheckBuild = void (*) (const juce::File&);
juce::File installPlugin (const juce::File& bundle, const juce::String& label, CheckBuild check = nullptr);

/** Removes exactly one installed copy by name and label. Never takes a path. */
juce::File removePlugin (const juce::String& name, const juce::String& label);

} // namespace dawbox
