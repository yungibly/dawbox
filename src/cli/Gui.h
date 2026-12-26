#pragma once

#include <engine/PrivateFolder.h>
#include <engine/Scenario.h>
#include <cerrno>
#include <cstring>
#include <unistd.h>
#if JUCE_LINUX
 #include <dlfcn.h>
#endif

// Replace the CLI with the window. No launcher process, shell, background
// service, or dependency on PATH. The same command works in a build tree.
inline int gui (const juce::StringArray& args)
{
    if (args.size() > 1)
        throw dawbox::Failure ("Usage: dawbox gui [scenario.json]");

    const auto directory = dawbox::executableFile().getParentDirectory();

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

   #if JUCE_LINUX
    if (juce::SystemStats::getEnvironmentVariable ("DISPLAY", {}).isEmpty())
        throw dawbox::Failure ("The window needs an X11 or XWayland display. Run dawbox gui from a desktop session.");

    // JUCE loads the web view dynamically. Fail here, before it can open
    // a blank window with no way to tell the user what is missing.
    if (! ::dlopen ("libwebkit2gtk-4.1.so.0", RTLD_LAZY | RTLD_LOCAL)
        && ! ::dlopen ("libwebkit2gtk-4.0.so.37", RTLD_LAZY | RTLD_LOCAL))
        throw dawbox::Failure ("Install WebKitGTK 4.1 with GTK 3 to open the window (Ubuntu: libwebkit2gtk-4.1-0).");
   #endif

    const auto path = app.getFullPathName();
    const auto scenario = args.isEmpty() ? juce::String()
                                         : juce::File::getCurrentWorkingDirectory().getChildFile (args[0]).getFullPathName();
    ::execl (path.toRawUTF8(), path.toRawUTF8(), args.isEmpty() ? nullptr : scenario.toRawUTF8(), static_cast<char*> (nullptr));
    throw dawbox::Failure ("Cannot start the window: " + juce::String (std::strerror (errno)));
}
