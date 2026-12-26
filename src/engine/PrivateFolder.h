#pragma once

#include <juce_core/juce_core.h>
#include <filesystem>

namespace dawbox
{

// The public command and the keg's bin entry can both be links. JUCE
// follows just one level on Linux, and macOS may keep the original argv[0].
inline juce::File executableFile()
{
   #if JUCE_LINUX
    // /proc/self/exe also resolves a bare argv[0] found through PATH.
    const auto file = juce::File::getSpecialLocation (juce::File::hostApplicationPath);
   #else
    const auto file = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
   #endif
    std::error_code error;
    const auto path = std::filesystem::canonical (file.getFullPathName().toStdString(), error);
    return error ? file : juce::File (path.string());
}

// Homebrew owns the entire keg, including its disposable plugin copies.
// The marker holds the stable opt path so scenarios survive an upgrade.
inline juce::File brewFolder()
{
    auto directory = executableFile().getParentDirectory();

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
