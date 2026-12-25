#pragma once

#include <juce_core/juce_core.h>

namespace dawbox
{

// Homebrew owns the entire keg, including its disposable plugin copies.
// The marker holds the stable opt path so scenarios survive an upgrade.
inline juce::File brewFolder()
{
    auto directory = juce::File::getSpecialLocation (juce::File::currentExecutableFile).getParentDirectory();

   #if JUCE_MAC
    if (directory.getFileName() == "MacOS")
        directory = directory.getParentDirectory().getParentDirectory().getParentDirectory();
   #endif

    const auto marker = directory.getChildFile (".dawbox-brew");
    const auto path = marker.loadFileAsString().trim();

    if (juce::File::isAbsolutePath (path))
        return juce::File (path);

    return {};
}

inline juce::File defaultPluginFolder()
{
    if (const auto brew = brewFolder(); brew != juce::File())
        return brew.getChildFile ("Plugins");

    const auto data = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_LINUX
    return data.getChildFile ("dawbox/Plugins");
   #else
    return data.getChildFile ("Application Support/dawbox/Plugins");
   #endif
}

} // namespace dawbox
