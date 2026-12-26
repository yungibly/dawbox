// dawbox: headless plugin tests and the launcher for the listening window.

#include "Checks.h"
#include "Gui.h"
#include "Library.h"

#include <engine/AudioFile.h>
#include <engine/PluginLoader.h>

#include <juce_events/juce_events.h>

#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <unistd.h>

namespace
{

using dawbox::Failure;

juce::File resolve (const juce::String& path)
{
    if (path.isEmpty())
        throw Failure ("Expected a file path");

    return juce::File::getCurrentWorkingDirectory().getChildFile (path);
}

dawbox::Scenario loadScenario (const juce::String& path)
{
    if (path != "-")
        return dawbox::Scenario::load (resolve (path));

    const std::string text (std::istreambuf_iterator<char> (std::cin), {});
    if (text.find ('\0') != std::string::npos)
        throw Failure ("The scenario isn't valid JSON: unexpected NUL in stdin");

    return dawbox::Scenario::parse (juce::String::fromUTF8 (text.c_str()), juce::File::getCurrentWorkingDirectory());
}

//==============================================================================
juce::var renderReport (const dawbox::RenderInfo& result)
{
    juce::Array<juce::var> plugins;

    for (const auto& plugin : result.plugins)
    {
        auto* entry = new juce::DynamicObject();
        entry->setProperty ("track", plugin.track);
        entry->setProperty ("name", plugin.name);
        entry->setProperty ("version", plugin.version);
        entry->setProperty ("path", plugin.path);
        entry->setProperty ("latencySamples", plugin.latencySamples);

        if (plugin.sidechain.isNotEmpty())
            entry->setProperty ("sidechain", plugin.sidechain);

        if (plugin.playsMidi)
            entry->setProperty ("playsMidi", true);

        if (plugin.bypass)
            entry->setProperty ("bypass", true);

        auto* settings = new juce::DynamicObject();
        for (const auto& [name, value] : plugin.params)
            settings->setProperty (name, value);

        entry->setProperty ("params", settings);
        if (! plugin.automated.isEmpty())
            entry->setProperty ("automated", plugin.automated);

        plugins.add (entry);
    }

    auto* report = new juce::DynamicObject();
    report->setProperty ("sampleRate", result.sampleRate);
    report->setProperty ("seconds", result.samples() / result.sampleRate);
    report->setProperty ("samples", result.samples());
    report->setProperty ("playedSamples", result.playedSamples);
    report->setProperty ("tailSamples", result.tailSamples);
    report->setProperty ("blockSize", result.blockSize);
    report->setProperty ("latencySamples", result.latencySamples);
    report->setProperty ("plugins", plugins);
    report->setProperty ("warnings", result.warnings);
    return report;
}

void checkOutput (const juce::File& output, const juce::String& path, const dawbox::Scenario& scenario)
{
    // Resolve the parent, even for a file that doesn't exist yet. A link to
    // the build directory mustn't let a render change a signed VST3 bundle.
    const auto physical = [] (const juce::File& file)
    {
        std::error_code error;
        const auto resolved = std::filesystem::weakly_canonical (file.getFullPathName().toStdString(), error);
        if (error)
            throw Failure ("Can't resolve " + file.getFullPathName() + ": " + error.message());

        return juce::File (resolved.string());
    };

    const auto parent = physical (output.getParentDirectory());
    const auto existing = output.exists();
    const auto protect = [&] (const juce::File& input)
    {
        if (input == juce::File())
            return;

        std::error_code error;
        const auto same = existing && std::filesystem::equivalent (output.getFullPathName().toStdString(),
                                                                   input.getFullPathName().toStdString(), error);
        const auto source = input.isDirectory() ? physical (input) : input;
        if (same || output == input || output.isAChildOf (input) || parent == source || parent.isAChildOf (source))
            throw Failure ("The output would overwrite a scenario input: " + input.getFullPathName());
    };

    const auto checkTrack = [&] (const dawbox::Track& track)
    {
        for (const auto& clip : track.clips)
            protect (clip.file);

        for (const auto& slot : track.plugins)
        {
            protect (slot.path);
            protect (slot.state);
        }
    };

    if (path != "-")
        protect (resolve (path));

    for (const auto& track : scenario.tracks)
        checkTrack (track);

    checkTrack (scenario.master);
}

juce::var processScenario (const juce::String& command, const juce::StringArray& args)
{
    if (command == "validate" && args.size() != 1)
        throw Failure ("Usage: dawbox validate <scenario.json|->");

    if (command == "render" && args.size() != 2)
        throw Failure ("Usage: dawbox render <scenario.json|-> <out.wav>");

    dawbox::cli::Checks checks;

    if (command == "test")
    {
        if (args.isEmpty())
            throw Failure ("Usage: dawbox test <scenario.json|-> [options]. See dawbox --help");

        checks.parse (args);
    }

    const auto scenario = loadScenario (args[0]);

    if (command == "validate")
        return renderReport (dawbox::renderTo (scenario, {}));

    std::optional<dawbox::WavWriter> writer;
    std::array<dawbox::cli::Channel, 2> channels;

    const auto output = command == "render" ? resolve (args[1]) : juce::File();

    if (output != juce::File())
        checkOutput (output, args[0], scenario);

    const auto info = dawbox::renderTo (scenario, [&] (const dawbox::RenderInfo& plan, int offset, const juce::AudioBuffer<float>& block)
    {
        if (offset == 0 && output != juce::File())
            writer.emplace (output, plan.sampleRate, 2);

        if (writer)
            writer->write (block);

        if (checks.reference)
            checks.reference->compare (plan, offset, block);

        for (size_t i = 0; i < channels.size(); ++i)
            channels[i].measure (block.getReadPointer (static_cast<int> (i)), offset, block.getNumSamples(), plan.playedSamples);
    });

    auto report = renderReport (info);
    auto& object = *report.getDynamicObject();
    object.setProperty ("channels", juce::Array<juce::var> { channels[0].report (info), channels[1].report (info) });

    if (writer)
    {
        writer->finish();
        object.setProperty ("output", output.getFullPathName());
    }
    else
    {
        checks.evaluate (info, channels, object);
    }

    return report;
}

//==============================================================================
juce::var params (const juce::StringArray& args)
{
    if (args.size() != 1)
        throw Failure ("Usage: dawbox params <plugin.vst3>");

    const auto path = resolve (args[0]);
    const auto plugin = dawbox::loadPlugin (path, 48000.0, 512);

    juce::Array<juce::var> parameters;

    for (const auto* parameter : plugin->getParameters())
    {
        if (dawbox::isMidiController (*parameter))
            continue;

        auto* entry = new juce::DynamicObject();
        entry->setProperty ("id", dawbox::parameterId (*parameter));
        entry->setProperty ("name", parameter->getName (256));
        entry->setProperty ("shown", (parameter->getText (parameter->getValue(), 64) + " " + parameter->getLabel()).trim());
        entry->setProperty ("value", parameter->getValue());
        entry->setProperty ("default", parameter->getDefaultValue());
        entry->setProperty ("label", parameter->getLabel());
        entry->setProperty ("automatable", parameter->isAutomatable());
        entry->setProperty ("atZero", parameter->getText (0.0f, 64));
        entry->setProperty ("atOne", parameter->getText (1.0f, 64));

        if (parameter->isDiscrete())
        {
            const auto steps = parameter->getNumSteps();
            entry->setProperty ("steps", steps);

            // Names for switches and menus, never a dump of every fine step.
            if (steps > 1 && steps <= 64)
            {
                juce::StringArray choices;
                for (int i = 0; i < steps; ++i)
                    choices.add (parameter->getText (static_cast<float> (i) / static_cast<float> (steps - 1), 64));

                entry->setProperty ("choices", choices);
            }
        }

        parameters.add (entry);
    }

    auto* report = new juce::DynamicObject();
    report->setProperty ("name", plugin->getName());
    report->setProperty ("version", plugin->getPluginDescription().version);
    report->setProperty ("path", path.getFullPathName());
    report->setProperty ("inputs", plugin->getMainBusNumInputChannels());
    report->setProperty ("outputs", plugin->getMainBusNumOutputChannels());
    report->setProperty ("sidechainInput", dawbox::sidechainInputOf (*plugin).has_value());
    report->setProperty ("instrument", plugin->getPluginDescription().isInstrument);
    report->setProperty ("takesMidi", plugin->acceptsMidi());
    report->setProperty ("params", parameters);

    return report;
}

//==============================================================================
constexpr auto usage = R"(dawbox [--json] <command>

  gui [scenario.json]                    Open the listening window.
  params <plugin.vst3>                   Show parameter IDs, choices and inputs.
  validate <scenario.json|->             Load and check the session without playing.
  render <scenario.json|-> <out.wav>     Write the stereo master as a float WAV.
  test <scenario.json|-> [options]       Check the master without writing audio.
  plugins [--check]                      List private builds, optionally loading each.
  install <plugin.vst3> [--as <label>]   Copy a build into the private folder.
  remove <name> [--as <label>]           Remove one private build.
  --version                              Show the installed version.

Test options
  --min-peak-db <dBFS>    Require a signal at least this strong.
  --max-peak-db <dBFS>    Cap the allowed sample peak. Use 0 for full scale.
  --reference <file.wav>  Compare every sample against a stereo WAV.
  --tolerance-db <dBFS>   Allow this much absolute error. Default is exact.
  --fail-on-warning       Treat render warnings as failures.

Use - to read a scenario from stdin, relative to the current directory.
Reports are JSON. Put --json first for compact reports and structured errors.
Exit 0 on success, 1 on error, 2 on failed checks.

Copyright (C) 2026 Dawbox contributors. This program comes without warranty.
You may modify and redistribute it under the GNU AGPL version 3.
https://www.gnu.org/licenses/agpl-3.0.html
https://github.com/yungibly/dawbox/releases/tag/v)" DAWBOX_VERSION R"(
)";

// Keep stdout clean for callers parsing one JSON object, even when a plugin
// prints to stdout from a worker thread or during unload.
std::unique_ptr<FILE, decltype (&std::fclose)> reserveOutput()
{
    const auto fd = ::fcntl (STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
    std::unique_ptr<FILE, decltype (&std::fclose)> stream (fd < 0 ? nullptr : ::fdopen (fd, "w"), std::fclose);

    if (! stream && fd >= 0)
        ::close (fd);

    if (! stream || ::dup2 (STDERR_FILENO, STDOUT_FILENO) < 0)
        throw Failure ("Can't reserve standard output for JSON reports");

    return stream;
}

} // namespace

int main (int argc, char* argv[])
{
    juce::StringArray args;
    for (int i = 1; i < argc; ++i)
        args.add (juce::String::fromUTF8 (argv[i]));

    const auto machine = args[0] == "--json";
    if (machine)
        args.remove (0);

    const auto command = args[0];
    if (! args.isEmpty())
        args.remove (0);

    std::unique_ptr<FILE, decltype (&std::fclose)> output (nullptr, std::fclose);
    const auto print = [&] (const juce::var& report)
    {
        const auto spacing = machine ? juce::JSON::Spacing::none : juce::JSON::Spacing::multiLine;
        const auto json = juce::JSON::toString (report, juce::JSON::FormatOptions{}.withSpacing (spacing).withMaxDecimalPlaces (9));
        std::fprintf (output ? output.get() : stdout, "%s\n", json.toRawUTF8());
    };

    try
    {
        if (machine)
        {
            output = reserveOutput();

            if (command.isEmpty())
                throw Failure ("Expected a command. See dawbox --help");
        }

        if (command == "--help" || command == "help" || command == "--version" || command.isEmpty())
        {
            if (machine)
            {
                auto* report = new juce::DynamicObject();
                report->setProperty ("version", DAWBOX_VERSION);
                if (command != "--version")
                    report->setProperty ("usage", usage);
                print (report);
            }
            else
            {
                std::cout << "dawbox " DAWBOX_VERSION "\n";
                if (command != "--version")
                    std::cout << usage;
            }

            return command.isEmpty() ? 1 : 0;
        }

        if (command == "gui")
            return gui (args);

        // Hosted plugins expect JUCE's message thread to exist.
        const juce::ScopedJuceInitialiser_GUI juceInitialiser;
        juce::var report;

        if (command == "validate" || command == "render" || command == "test")
            report = processScenario (command, args);
        else if (command == "params")
            report = params (args);
        else if (command == "plugins" || command == "install" || command == "remove")
            report = dawbox::libraryCommand (command, args);
        else
            throw Failure ("Unknown command '" + command + "'. See dawbox --help");

        print (report);

        if ((command == "test" && ! static_cast<bool> (report["passed"])) || static_cast<int> (report["failed"]) > 0)
            return 2;

        return 0;
    }
    catch (const std::exception& error)
    {
        if (machine)
        {
            auto* report = new juce::DynamicObject();
            report->setProperty ("command", command);
            report->setProperty ("error", juce::String::fromUTF8 (error.what()));
            print (report);
        }
        else
        {
            std::cerr << "dawbox: " << error.what() << "\n";
        }

        return 1;
    }
}
