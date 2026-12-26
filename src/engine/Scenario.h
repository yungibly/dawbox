#pragma once

#include <juce_core/juce_core.h>

#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace dawbox
{

/** Anything the person or agent running dawbox can put right: a mistake in a
    scenario, a missing file, a plugin that won't load. The message is the whole
    explanation, so it names the setting or file at fault. */
struct Failure : std::runtime_error
{
    explicit Failure (const juce::String& message) : std::runtime_error (message.toStdString()) {}
};

/** A parameter setting as a scenario writes it: a number is the normalised
    0..1 value, a string is the value as the plugin displays it ("-3", "50"). */
struct ParamValue
{
    std::optional<float> normalised;
    juce::String text;
};

struct AutomationPoint
{
    double beat = 0.0;
    ParamValue value;
};

/** One parameter drawn over time. Points are in beat order; the value moves in
    a straight line between them and holds before the first and after the last. */
struct AutomationLane
{
    juce::String param;
    std::vector<AutomationPoint> points;
};

struct PluginSlot
{
    juce::File path;                                          // the .vst3 to load: this exact file
    juce::File state;                                         // what the plugin wrote when asked to save; empty for none
    juce::MemoryBlock stateData;                              // the same, held in memory: used instead of the file when present
    std::vector<std::pair<juce::String, ParamValue>> params;  // set once, before playback starts
    std::vector<AutomationLane> automation;
    bool bypass = false;
    juce::String sidechain;                                   // the name of the track that feeds its sidechain input; empty for none
};

/** A note in a clip. It starts `at` beats into the clip. */
struct Note
{
    int number = 60;      // 0 to 127; 60 is middle C, which scenarios call "C3"
    double at = 0.0;
    double length = 1.0;  // in beats
    int velocity = 100;   // 1 to 127

    bool operator== (const Note& other) const
    {
        return number == other.number && velocity == other.velocity && juce::exactlyEqual (at, other.at) && juce::exactlyEqual (length, other.length);
    }
};

/** Something placed on the timeline: an audio file, or notes for the track's
    plugin to play. One or the other. */
struct Clip
{
    juce::File file;               // none for a clip of notes
    std::vector<Note> notes;       // none for a clip of audio, or for one of notes that has been emptied
    double at = 0.0;               // where it starts, in beats
    std::optional<double> length;  // in beats; without it, to the end of the file or of the last note (or for ever, when looped)
    bool loop = false;             // repeat for the whole length: a file end to end, notes every loopBeats
    double loopBeats = 0.0;        // how many beats of a clip of notes go round, when it is looped

    /** Whether it is a clip of notes, though it may have none in it just now.
        One without any is not written out: a scenario has no use for it. */
    bool hasNotes() const { return file == juce::File(); }

    /** Takes its notes from a list written as a scenario writes them. `where`
        is what the list is called in messages. Throws Failure for a mistake in
        a note, and for one that would never play because it starts after the
        clip has gone round (so set `loop` first). */
    void readNotes (const juce::var& list, const juce::String& where);

    /** Where the last of its notes ends, in beats from its own start. */
    double notesEnd() const;
};

struct ControllerPoint
{
    double beat = 0.0;
    double value = 0.0;  // -1 to 1 for the pitch bend, whole numbers from 0 to 127 for everything else
};

/** One MIDI controller drawn over time, by the same rules as an AutomationLane. */
struct ControllerLane
{
    // MIDI numbers its controllers from 0 to 119. These two are not among
    // them, so they go by numbers of dawbox's own.
    static constexpr int pressure = 128;
    static constexpr int pitchBend = 129;

    int number = 1;
    std::vector<ControllerPoint> points;

    /** Pedals and the like (64 to 69) are only ever down or up. They don't
        move between points, they jump at each one. */
    bool isSwitch() const { return number >= 64 && number <= 69; }
};

struct Track
{
    juce::String name;
    double gainDb = 0.0;
    double pan = 0.0;  // -1 left .. 1 right
    bool mute = false;
    bool solo = false;
    std::vector<Clip> clips;
    std::vector<ControllerLane> controllers;
    std::vector<PluginSlot> plugins;
};

/** Everything dawbox plays: a tempo, some tracks of audio and notes with
    plugins on them, and what part of it to render.

    Every position is in beats (quarter notes) counted from 0, so in 4/4 bar 1
    is beat 0 and bar 3 is beat 8. */
struct Scenario
{
    double sampleRate = 48000.0;
    int blockSize = 512;
    double tempo = 120.0;
    int numerator = 4;
    int denominator = 4;

    /** The cycle: when playback reaches the end it jumps back to the start, as
        a DAW does with its loop switched on. */
    std::optional<std::pair<double, double>> loop;

    double renderFrom = 0.0;            // where playback starts
    std::optional<double> renderBeats;  // how long it plays; without it, to the end of the last clip
    double tailSeconds = 0.0;           // then the transport stops and this much more is rendered

    std::vector<Track> tracks;
    Track master;  // gain and plugins only

    /** The track a plugin's sidechain names, as its place in `tracks`, or
        nullopt when no track, or more than one, has that name. */
    std::optional<size_t> trackNamed (const juce::String& name) const;

    /** Checks every plugin's `sidechain` and returns the order to play the
        tracks in: each one before any track it feeds, and otherwise in the
        order they are written. Without sidechains that is simply 0, 1, 2...

        Throws Failure, naming the setting, for a sidechain that names no
        track, a name more than one track has, the plugin's own track, or
        tracks that feed each other in a circle. */
    std::vector<size_t> playOrder() const;

    /** Reads a scenario file. Paths inside it are relative to the file. */
    static Scenario load (const juce::File& file);

    /** Reads a scenario from JSON text. Relative paths are resolved against
        baseDirectory. Throws Failure, naming the setting, for anything wrong. */
    static Scenario parse (const juce::String& json, const juce::File& baseDirectory);

    /** Writes the scenario as JSON, the way parse() reads it. Files inside
        baseDirectory are written relative to it, files elsewhere in the home
        folder as ~/..., and settings left at their defaults are left out.

        Plugin state held in memory is not written: save it to a file and name
        the file in the slot's `state` first. */
    juce::String toJson (const juce::File& baseDirectory) const;
};

} // namespace dawbox
