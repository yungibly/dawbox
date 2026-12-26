#pragma once

#include "Scenario.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_processors_headless/juce_audio_processors_headless.h>

#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace dawbox
{

/** What became of one plugin when a scenario was loaded. */
struct PluginReport
{
    juce::String track;
    juce::String name;
    juce::String version;
    juce::String path;
    int latencySamples = 0;

    bool bypass = false;
    bool hasSidechainInput = false;  // whether a track could feed it at all
    juce::String sidechain;          // the track that does; empty for none
    bool takesMidi = false;          // whether notes could go to it at all
    bool playsMidi = false;          // whether the track's notes and controllers go to it

    /** Values displayed at the first sample, after applying the state, static
        settings and automation. Each control appears once, using its key from
        params if present, otherwise its key from automation. */
    std::vector<std::pair<juce::String, juce::String>> params;
    juce::StringArray automated;  // which of the reported keys follow a lane
};

/** Audio files already read and converted, so a file used by several clips, or
    by the session that replaces this one, is only read once. A file that has
    changed on disk since is read again. */
class AudioCache
{
public:
    using Audio = std::shared_ptr<const juce::AudioBuffer<float>>;

    Audio get (const juce::File& file, double sampleRate, juce::StringArray& warnings);
    void releaseUnused();

private:
    struct Entry
    {
        Audio audio;
        juce::Time modified;
        juce::StringArray warnings;
    };

    std::map<juce::String, Entry> entries;
};

struct SessionOptions
{
    double sampleRate = 48000.0;
    int blockSize = 512;     // the most samples process() is asked for at once
    bool realtime = false;   // live playback; otherwise plugins are told this is an offline render
    double startBeat = 0.0;  // where the transport sits before anything plays

    /** Load each plugin from a private copy of its bundle (see loadPlugin), so
        that a plugin rebuilt while this program runs can be loaded again as
        the new build. For the window; a render starts afresh every time. */
    bool loadFromCopies = false;
};

/** A scenario loaded and ready to play: its audio read, its plugins running,
    its transport at the start. The offline render and the live window both
    play through this, so what is heard is what is rendered.

    A session's tracks, clips and plugins are fixed. Changing any of them means
    building a new session from the changed scenario. What can change while it
    plays is the transport, the loop, each track's gain and pan, and the notes
    in its clips.

    Threads: process() belongs to one thread at a time (the audio thread, or a
    render loop). The methods marked "any thread" may be called while it runs.
    Everything else must not overlap with process(). */
class Session
{
public:
    /** A place on the timeline, in samples. */
    using Position = juce::int64;

    /** Throws Failure for anything wrong with the scenario's files or plugins. */
    Session (const Scenario& scenario, const SessionOptions& options, AudioCache& cache, juce::StringArray& warnings);
    ~Session();

    //==========================================================================
    /** Plays the next stretch into `output` (stereo), starting at startSample,
        and returns how many samples it played: at most numSamples, at most the
        block size, and never past the end of the loop, where it stops so the
        next call starts back at the loop's beginning. Call again for the rest. */
    int process (juce::AudioBuffer<float>& output, int startSample, int numSamples);

    //==========================================================================
    // Any thread. These take effect at the start of the next process().
    void setPlaying (bool shouldPlay);
    bool isPlaying() const;
    void moveTo (Position position);
    Position getPosition() const;

    /** Sidechains take their signal before mute, solo, pan and gain. */
    void setMix (const Scenario& scenario);
    void setBypass (int track, int slot, bool bypass);

    /** Plugin editor changes since loading or last saving the live session. */
    bool hasPluginEdits() const;
    void clearPluginEdits();

    /** The actual audio in the session, even if its source file has since
        moved or changed. Index counts only audio clips on this track. */
    AudioCache::Audio getAudio (int track, size_t index) const;

    /** Holds down a key on the plugin that plays the track's notes, playing or
        stopped, until this is called again: with another key, or with velocity
        0 for none. It is for hearing a note while it is being written. */
    void holdKey (int track, int number, int velocity);

    /** The loudest sample a track (or the master, -1) has put out since this
        was last asked. */
    float takePeak (int track);

    /** Changes the notes in a track's clips. `clips` are all the track's clips,
        the same as before in everything but their notes. While it plays, a
        key that still has a note under way stays down, one that has none now
        is let go, and one that has got one goes down. This waits for nothing and holds nothing up, but only one thread
        may call it. The end of the last clip (getLastClipEnd) stays as it was. */
    void setNotes (int track, const std::vector<Clip>& clips);

    //==========================================================================
    // Not while process() is running.
    void setLoop (std::optional<std::pair<double, double>> beats);

    /** Track -1 is the master. Null if there is no such plugin. */
    juce::AudioPluginInstance* getPlugin (int track, int slot);

    //==========================================================================
    Position toSamples (double beats) const;
    double toBeats (Position samples) const;

    /** How late the plugins make the sound, in all. Tracks are lined up with
        each other inside the session; this much delay is left on the output. */
    int getLatency() const;

    /** Where the last clip ends, of audio or of notes, or nullopt if a looped
        clip never does. */
    std::optional<Position> getLastClipEnd() const;

    std::vector<PluginReport> getPluginReports() const;

    /** Lines for any plugin whose latency has changed since it was loaded. */
    juce::StringArray getLatencyChanges() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace dawbox
