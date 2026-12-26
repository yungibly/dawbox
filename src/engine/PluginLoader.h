#pragma once

#include "Scenario.h"

#include <juce_audio_processors_headless/juce_audio_processors_headless.h>

#include <memory>
#include <optional>

namespace dawbox
{

/** Loads the plugin in exactly this .vst3 bundle. Nothing is scanned and no
    system plugin folder is looked at, so two builds of one plugin (same name,
    same ID) can be loaded from two folders at the same time.

    With fromPrivateCopy the bundle is first copied somewhere of dawbox's own,
    under a name that changes with every rebuild, and loaded from there. A
    program can only hold one version of the code at a given path, so this is
    what lets a long-running dawbox load a plugin again after it was rebuilt
    and get the new build, with no restart.

    The copies go in dawbox's temporary folder (on Linux, in
    ~/.cache/dawbox/loaded, or under $XDG_CACHE_HOME if that is set), unless
    the environment variable DAWBOX_LOADED names another folder. */
std::unique_ptr<juce::AudioPluginInstance> loadPlugin (const juce::File& bundle, double sampleRate, int blockSize,
                                                       bool fromPrivateCopy = false);

/** The binary files whose dates identify a build on this platform. */
juce::Array<juce::File> binariesOf (const juce::File& bundle);

/** A short text that is different for every build of the plugin at this path,
    or empty if there is no plugin there (or it is in the middle of being
    replaced). */
juce::String buildStampOf (const juce::File& bundle);

/** Copies a plugin bundle faithfully, code signature included (on Linux,
    dates, permissions and links). The copy appears at `destination` all at
    once or not at all. Throws Failure. */
void copyBundle (const juce::File& source, const juce::File& destination);

/** The place among the plugin's inputs of its sidechain input, or nullopt if it
    has none. It is the first input after the main one. An instrument often has
    no main input: its first input is then one that is off until a host asks
    for it, and that is the sidechain. */
std::optional<int> sidechainInputOf (const juce::AudioPluginInstance& plugin);

/** Whether this is one of the parameters JUCE gives every plugin that takes
    MIDI, 130 for each of the 16 channels, as its way of receiving controllers
    over VST3. They are not the plugin's own, and not something to set. */
bool isMidiController (const juce::AudioProcessorParameter& parameter);

/** Finds a parameter by the ID it has in the plugin's source code ("mix"), by
    its VST3 number, or failing those by its name (any capitals). */
juce::AudioProcessorParameter& findParameter (juce::AudioPluginInstance& plugin, const juce::String& idOrName);

/** The number a VST3 identifies a parameter by, as text. */
juce::String parameterId (const juce::AudioProcessorParameter& parameter);

/** Turns a scenario's value into the 0..1 the plugin is given. */
float toNormalised (const juce::AudioProcessorParameter& parameter, const ParamValue& value);

//==============================================================================
// A plugin's state, as scenarios keep it: the data the plugin itself writes
// when a host asks it to save.

juce::MemoryBlock readStateFile (const juce::File& stateFile);

/** Hands the plugin its saved data, the way a DAW does when a session is
    reopened. Message thread only. */
void restoreState (juce::AudioPluginInstance& plugin, const juce::MemoryBlock& saved);

/** Asks the plugin to save, and returns what it wrote. Message thread only. */
juce::MemoryBlock saveState (juce::AudioPluginInstance& plugin);

} // namespace dawbox
