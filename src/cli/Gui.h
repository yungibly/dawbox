#pragma once

#include <engine/Scenario.h>
#include <cerrno>
#include <cstring>
#include <unistd.h>

// Replace the CLI with the window. No launcher process, shell, background
// service, or dependency on PATH. The same command works in a build tree.
inline int gui (const juce::StringArray& args)
{
    if (args.size() > 1)
        throw dawbox::Failure ("Usage: dawbox gui [scenario.json]");

    const auto directory = juce::File::getSpecialLocation (juce::File::currentExecutableFile).getParentDirectory();

   #if JUCE_MAC
    const auto binary = juce::String ("dawbox.app/Contents/MacOS/dawbox");
    auto app = directory.getChildFile (binary);
   #else
    const auto binary = juce::String ("dawbox");
    auto app = directory.getChildFile ("dawbox-gui");
   #endif

    if (! app.existsAsFile())
        app = directory.getChildFile ("app.noindex").getChildFile (binary);

    if (! app.existsAsFile())
        throw dawbox::Failure ("The window is missing. Build dawbox_app or reinstall dawbox.");

    const auto path = app.getFullPathName();
    const auto scenario = args.isEmpty() ? juce::String()
                                         : juce::File::getCurrentWorkingDirectory().getChildFile (args[0]).getFullPathName();
    ::execl (path.toRawUTF8(), path.toRawUTF8(), args.isEmpty() ? nullptr : scenario.toRawUTF8(), static_cast<char*> (nullptr));
    throw dawbox::Failure ("Cannot start the window: " + juce::String (std::strerror (errno)));
}
