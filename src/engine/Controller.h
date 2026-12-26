#pragma once

#include "Scenario.h"
#include "Session.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace dawbox
{

/** The open scenario, playing live. This is the whole of dawbox as a running
    program, minus anything you can see: the window sits on top of it and only
    passes on what it is asked.

    Everything goes through three calls, all plain JSON:

      handle (command)   do one thing: { "do": "play" }, { "do": "setGain", ... }
      getState()         everything needed to draw the session
      getMeters()        the part that moves: position, playing, levels

    which is what lets a window, a test and (later) an agent drive it the same
    way. The commands are listed in Controller.cpp.

    Threads: process() is for the audio thread. Everything else is for the
    message thread. */
class Controller
{
public:
    Controller();
    ~Controller();

    //==========================================================================
    /** Says what the audio device runs at. Call when it starts or changes. */
    void prepare (double sampleRate, int blockSize);

    /** Fills the device's buffers. If the session is busy being replaced the
        buffers are left silent. */
    void process (float* const* output, int numChannels, int numSamples);

    //==========================================================================
    /** Does one thing. Throws Failure, with the explanation as its message, if
        it can't; nothing has changed then. */
    void handle (const juce::var& command);

    juce::var getState() const;
    juce::var getMeters();

    /** True once a plugin in the session has been rebuilt on disk and its new
        build has settled: the moment to send { "do": "reloadPlugins" }. It is
        true once for each change, so a build that won't load isn't retried
        for ever. Meant to be asked about once a second. */
    bool havePluginsChangedOnDisk (bool* statusChanged = nullptr);

    bool usesPlugin (const juce::File& bundle) const;
    bool hasUnsavedChanges() const { return dirty || (session && session->hasPluginEdits()); }
    juce::File getFile() const { return file; }

    /** Track -1 is the master. Null if there is no such plugin. The pointer is
        good until onPluginsWillChange is next called. */
    juce::AudioPluginInstance* getPlugin (int track, int slot);

    /** Called just before the plugins are replaced by new ones, which happens
        whenever the session's tracks or plugins change: the moment to close
        anything that holds on to a plugin, such as its editor window. */
    std::function<void()> onPluginsWillChange;

private:
    Scenario withLiveStates() const;
    void replaceSession (const Scenario& next, std::optional<double> startBeat);
    Track& trackFor (Scenario& scenario, const juce::var& command) const;
    int trackIndex (const juce::var& command) const;
    void save (const juce::File& destination);

    size_t notesClipIndex (const juce::var& command, int track) const;
    void setNotes (int track, size_t clip, std::vector<Note> notes);

    /** What a new clip of notes holds: middle C from the start of the loop to
        its end, so there is something to hear at once. */
    Clip clipToStartFrom() const;

    // The most samples a session is ever asked for at once. The buffer it
    // plays into is this big from the start, so it never has to change size
    // while the audio thread might be using it.
    static constexpr int maxBlockSize = 8192;

    SessionOptions options;
    AudioCache cache;
    mutable std::map<std::weak_ptr<const juce::AudioBuffer<float>>, juce::String, std::owner_less<>> waveforms;
    mutable std::optional<juce::Array<juce::var>> inventory;
    mutable juce::String inventoryError;

    Scenario document;
    juce::File file;
    bool dirty = false;
    std::optional<std::pair<double, double>> lastLoop;  // remembered while the loop is switched off
    juce::StringArray warnings;

    /** For undoing: the notes a clip had before each change to them, and those
        it had before each undo. */
    struct NoteHistory
    {
        std::vector<std::vector<Note>> done, undone;
    };

    std::map<std::pair<int, size_t>, NoteHistory> noteHistory;  // by track and clip
    int noteRevision = 0;  // most recent edit acknowledged to the page

    // Which build of each plugin the session is running, to notice a rebuild.
    static juce::StringArray stampsOnDisk (const Scenario&);
    juce::StringArray loadedStamps;   // as they were when the session was built
    juce::StringArray observedStamps; // most recent check, including missing binaries
    juce::StringArray settlingStamps; // a change seen once, waiting to be seen again unchanged
    juce::StringArray reportedStamps; // a change already reported

    juce::SpinLock sessionLock;  // held while the session plays a block, and while it is swapped
    std::unique_ptr<Session> session;
    juce::AudioBuffer<float> block;
};

} // namespace dawbox
