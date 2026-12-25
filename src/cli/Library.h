#pragma once

#include <engine/PluginFolder.h>
#include <engine/Scenario.h>

#include <future>

namespace dawbox
{

// Load each build in its own process. One crashing or hung build must not
// hide the results for the rest of the folder.
inline juce::var checkInstalledPlugin (const juce::File& path)
{
    using juce::File;
    const auto executable = File::getSpecialLocation (File::currentExecutableFile);
    juce::ChildProcess child;

    if (! child.start (juce::StringArray { executable.getFullPathName(), "--json", "params", path.getFullPathName() },
                       juce::ChildProcess::wantStdOut))
        throw Failure ("Couldn't start dawbox to check " + path.getFullPathName());

    // Drain the pipe as we go. Parameter lists can be much bigger than it is.
    auto output = std::async (std::launch::async, [&child] { return child.readAllProcessOutput(); });

    if (! child.waitForProcessToFinish (15000))
    {
        child.kill();
        child.waitForProcessToFinish (1000);
        throw Failure ("Timed out after 15 seconds loading " + path.getFullPathName());
    }

    const auto report = juce::JSON::parse (output.get());
    if (report.hasProperty ("error"))
        throw Failure (report["error"].toString());

    if (child.getExitCode() != 0 || ! report["params"].isArray())
        throw Failure ("The plugin check stopped without a report: " + path.getFullPathName());

    return report;
}

inline juce::var libraryCommand (const juce::String& command, const juce::StringArray& args)
{
    if (command == "plugins")
    {
        const auto check = args.size() == 1 && args[0] == "--check";
        if (! args.isEmpty() && ! check)
            throw Failure ("Usage: dawbox plugins [--check]");

        juce::Array<juce::var> installed;
        int failed = 0;
        for (const auto& plugin : listInstalledPlugins())
        {
            const auto entry = describeInstalledPlugin (plugin);
            if (check)
            {
                auto* object = entry.getDynamicObject();
                try
                {
                    const auto details = checkInstalledPlugin (plugin.path);
                    for (auto key : { "version", "inputs", "outputs", "sidechainInput", "takesMidi", "instrument" })
                        object->setProperty (key, details[key]);

                    object->setProperty ("kind", static_cast<bool> (details["instrument"]) ? "instrument" : "effect");
                    object->setProperty ("mayBeInstrument", details["instrument"]);
                    object->setProperty ("parameterCount", details["params"].size());
                    object->setProperty ("status", "ready");
                }
                catch (const Failure& failure)
                {
                    ++failed;
                    object->setProperty ("status", "failed");
                    object->setProperty ("error", juce::String::fromUTF8 (failure.what()));
                }
            }

            installed.add (entry);
        }

        auto* report = new juce::DynamicObject();
        report->setProperty ("folder", pluginFolder().getFullPathName());
        report->setProperty ("plugins", installed);
        if (check)
            report->setProperty ("failed", failed);

        return report;
    }

    if (args[0].isEmpty() || (args.size() != 1 && ! (args.size() == 3 && args[1] == "--as" && args[2].isNotEmpty())))
        throw Failure (command == "install" ? "Usage: dawbox install <plugin.vst3> [--as <label>]"
                                           : "Usage: dawbox remove <name> [--as <label>]");

    const auto label = args.size() == 3 ? args[2] : juce::String();
    if (command == "install")
    {
        const auto source = juce::File::getCurrentWorkingDirectory().getChildFile (args[0]);
        const auto copy = installPlugin (source, label, [] (const juce::File& file) { checkInstalledPlugin (file); });
        return describeInstalledPlugin (inspectInstalledPlugin (copy, label));
    }

    const auto removed = removePlugin (args[0], label);
    auto* report = new juce::DynamicObject();
    report->setProperty ("name", args[0]);
    report->setProperty ("label", label);
    report->setProperty ("removed", removed.getFullPathName());
    return report;
}

} // namespace dawbox
