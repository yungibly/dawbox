// dawbox: a small host for testing plugins, driven from the command line.
//
//   dawbox render <scenario.json> <out.wav>
//       Plays a scenario (tempo, loop, tracks of audio and notes with plugins
//       on them) and writes what comes out of the master.
//   dawbox params <plugin.vst3>
//       Lists a plugin's parameters, with the IDs scenarios refer to them by.
//
//   dawbox plugins
//       Lists what is in dawbox's own plugin folder, and where that folder is.
//   dawbox install <plugin.vst3> [--as <label>]
//       Copies a build into that folder, for the window to offer. A label
//       keeps it beside other builds of the same plugin instead of replacing
//       the unlabelled one.
//
// Each prints a JSON report on standard output. Anything wrong is explained on
// standard error and the exit code is 1.

#include <engine/AudioFile.h>
#include <engine/Engine.h>
#include <engine/PluginFolder.h>
#include <engine/PluginLoader.h>

#include <juce_events/juce_events.h>

#include <cmath>
#include <iostream>

namespace
{

using dawbox::Failure;

juce::File resolve (const juce::String& path)
{
    return juce::File::getCurrentWorkingDirectory().getChildFile (path);
}

/** Decibels to two decimal places, with silence at -200 so the report never
    has to hold an infinity (JSON can't). */
double toDb (double amplitude)
{
    const auto db = amplitude > 1.0e-10 ? 20.0 * std::log10 (amplitude) : -200.0;
    return std::round (db * 100.0) / 100.0;
}

void print (const juce::var& report)
{
    std::cout << juce::JSON::toString (report, juce::JSON::FormatOptions{}.withMaxDecimalPlaces (6)) << "\n";
}

juce::var settingsToVar (const std::vector<std::pair<juce::String, juce::String>>& settings)
{
    auto* object = new juce::DynamicObject();

    for (const auto& [name, value] : settings)
        object->setProperty (name, value);

    return object;
}

//==============================================================================
int render (const juce::StringArray& args)
{
    if (args.size() != 2)
        throw Failure ("Usage: dawbox render <scenario.json> <out.wav>");

    const auto scenario = dawbox::Scenario::load (resolve (args[0]));
    const auto output = resolve (args[1]);
    const auto result = dawbox::render (scenario);

    dawbox::writeWav (output, result.audio, result.sampleRate);

    const auto numSamples = result.audio.getNumSamples();
    juce::Array<juce::var> channels;

    for (int channel = 0; channel < result.audio.getNumChannels(); ++channel)
    {
        const auto* samples = result.audio.getReadPointer (channel);
        double peak = 0.0, sumOfSquares = 0.0;
        int overFullScale = 0, nanOrInf = 0;

        for (int n = 0; n < numSamples; ++n)
        {
            const auto sample = static_cast<double> (samples[n]);

            if (! std::isfinite (sample))
            {
                ++nanOrInf;
                continue;
            }

            peak = std::max (peak, std::abs (sample));
            sumOfSquares += sample * sample;

            if (std::abs (sample) > 1.0)
                ++overFullScale;
        }

        auto* stats = new juce::DynamicObject();
        stats->setProperty ("peakDb", toDb (peak));
        stats->setProperty ("rmsDb", toDb (std::sqrt (sumOfSquares / std::max (1, numSamples))));
        stats->setProperty ("overFullScale", overFullScale);
        stats->setProperty ("nanOrInf", nanOrInf);
        channels.add (stats);
    }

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

        entry->setProperty ("params", settingsToVar (plugin.params));
        plugins.add (entry);
    }

    juce::Array<juce::var> warnings;

    for (const auto& warning : result.warnings)
        warnings.add (warning);

    auto* report = new juce::DynamicObject();
    report->setProperty ("output", output.getFullPathName());
    report->setProperty ("sampleRate", result.sampleRate);
    report->setProperty ("seconds", numSamples / result.sampleRate);
    report->setProperty ("samples", numSamples);
    report->setProperty ("playedSamples", result.playedSamples);
    report->setProperty ("tailSamples", result.tailSamples);
    report->setProperty ("blockSize", result.blockSize);
    report->setProperty ("latencySamples", result.latencySamples);
    report->setProperty ("channels", channels);
    report->setProperty ("plugins", plugins);
    report->setProperty ("warnings", warnings);

    print (report);
    return 0;
}

//==============================================================================
int params (const juce::StringArray& args)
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

    print (report);
    return 0;
}

//==============================================================================
juce::var describe (const dawbox::InstalledPlugin& plugin)
{
    auto* entry = new juce::DynamicObject();
    entry->setProperty ("name", plugin.name);
    entry->setProperty ("label", plugin.label);
    entry->setProperty ("path", plugin.path.getFullPathName());
    return entry;
}

int plugins (const juce::StringArray& args)
{
    if (! args.isEmpty())
        throw Failure ("Usage: dawbox plugins");

    juce::Array<juce::var> installed;

    for (const auto& plugin : dawbox::listInstalledPlugins())
        installed.add (describe (plugin));

    auto* report = new juce::DynamicObject();
    report->setProperty ("folder", dawbox::pluginFolder().getFullPathName());
    report->setProperty ("plugins", installed);

    print (report);
    return 0;
}

int install (const juce::StringArray& args)
{
    const auto usage = "Usage: dawbox install <plugin.vst3> [--as <label>]";

    if (args.size() != 1 && ! (args.size() == 3 && args[1] == "--as"))
        throw Failure (usage);

    const auto source = resolve (args[0]);
    const auto label = args.size() == 3 ? args[2] : juce::String();

    // Load it once from where it is, so a build that can't be loaded is
    // refused here and not discovered later in the window.
    dawbox::loadPlugin (source, 48000.0, 512);

    const auto destination = dawbox::installPlugin (source, label);
    print (describe ({ destination.getFileNameWithoutExtension(), label, destination }));
    return 0;
}

//==============================================================================
void printUsage()
{
    std::cout << "dawbox: a small host for testing plugins\n\n"
                 "  dawbox render <scenario.json> <out.wav>\n"
                 "      Plays a scenario and writes what comes out of the master.\n"
                 "  dawbox params <plugin.vst3>\n"
                 "      Lists a plugin's parameters, with the IDs scenarios refer to them by.\n"
                 "  dawbox plugins\n"
                 "      Lists what is in dawbox's own plugin folder, and where that folder is.\n"
                 "  dawbox install <plugin.vst3> [--as <label>]\n"
                 "      Copies a build into that folder, for the window to offer.\n\n"
                 "Each prints a JSON report. See README.md for how to write a scenario.\n";
}

} // namespace

//==============================================================================
int main (int argc, char* argv[])
{
    // Hosted plugins expect JUCE's message thread to exist.
    const juce::ScopedJuceInitialiser_GUI juceInitialiser;

    juce::StringArray args;

    for (int i = 1; i < argc; ++i)
        args.add (juce::String::fromUTF8 (argv[i]));

    if (args.isEmpty() || args[0] == "--help" || args[0] == "help")
    {
        printUsage();
        return args.isEmpty() ? 1 : 0;
    }

    const auto command = args[0];
    args.remove (0);

    try
    {
        if (command == "render")  return render (args);
        if (command == "params")  return params (args);
        if (command == "plugins") return plugins (args);
        if (command == "install") return install (args);

        std::cerr << "dawbox: there is no command called '" << command << "'\n\n";
        printUsage();
        return 1;
    }
    catch (const std::exception& error)
    {
        std::cerr << "dawbox: " << error.what() << "\n";
        return 1;
    }
}
