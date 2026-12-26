// The commands handle() understands. Tracks are numbered from 0, and "master"
// names the master. Paths are absolute, or start with ~.
//
//   { "do": "new" }
//   { "do": "open", "path": "..." }
//   { "do": "reload" }                             the open file, as it is on disk now
//   { "do": "save" }
//   { "do": "saveAs", "path": "..." }
//
//   { "do": "play" }
//   { "do": "stop" }                               stops; when already stopped, goes back to the start
//   { "do": "toggle" }
//   { "do": "locate", "beat": 8 }
//   { "do": "setTempo", "tempo": 96 }
//   { "do": "setLoop", "start": 0, "end": 16 }     sets the loop and switches it on
//   { "do": "setLoop", "on": false }               switches it off (or on), keeping its range
//   { "do": "renderOneLoop" }                      follow the current loop when saving, keeping the tail
//
//   { "do": "setGain", "track": 0, "gain": -3 }    decibels
//   { "do": "setPan", "track": 0, "pan": -0.5 }    -1 left .. 1 right
//   { "do": "setMute", "track": 0, "on": true }
//   { "do": "setSolo", "track": 0, "on": true }
//   { "do": "soloOnly", "track": 0 }               unmute and solo this track, clear every other solo
//   { "do": "setBypass", "track": 0, "slot": 0, "on": true }
//   { "do": "refreshPlugins" }                     reread the private library
//   { "do": "renameTrack", "track": 0, "name": "Keys" }
//   { "do": "addTrack", "file": "..." }            a new track playing this audio file
//   { "do": "addTrack", "plugin": "..." }          a new track for this instrument, with a clip of notes as addNotes adds
//   { "do": "removeTrack", "track": 0 }
//   { "do": "addPlugin", "track": 0, "path": "..." }
//   { "do": "removePlugin", "track": 0, "slot": 0 }
//   { "do": "setSidechain", "track": 0, "slot": 0, "from": 1 }
//                                                  feeds that plugin's sidechain input from track 1;
//                                                  without "from", from nothing
//   { "do": "reloadPlugins" }                      loads every plugin again, picking up any rebuilt since
//
//   { "do": "addNotes", "track": 0 }               a new clip of notes on that track: middle C, held for the length of the loop
//   { "do": "setNotes", "track": 0, "clip": 0, "notes": [ ... ] }
//                                                  the notes that clip has from now on, all of them, written as a scenario
//                                                  writes them; none is allowed, though such a clip is not saved
//                                                  an optional revision is echoed as noteRevision in the state
//   { "do": "undo", "track": 0, "clip": 0 }        takes back the last setNotes on that clip, if there is one to take back
//   { "do": "redo", "track": 0, "clip": 0 }        and does it again
//   { "do": "holdKey", "track": 0, "note": 60, "velocity": 100 }
//                                                  holds that key down on the track's instrument, playing or stopped, until
//                                                  the next holdKey; without "note", none
//
// Adding or removing a track, a clip or a plugin, changing the tempo, and
// opening a file all replace the running session with a new one built from the
// changed scenario. Each plugin's state is carried across, so nothing is lost
// but whatever was still ringing. Changing the notes in a clip is not one of
// these: the session, its plugins and their windows stay, and it plays on.

#include "Controller.h"

#include "PluginFolder.h"
#include "PluginLoader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <tuple>

namespace dawbox
{

namespace
{

juce::String nameOf (const juce::var& command) { return command["do"].toString(); }

juce::String textOf (const juce::var& command, const char* key)
{
    const auto& value = command[key];

    if (! value.isString() || value.toString().isEmpty())
        throw Failure ("\"" + nameOf (command) + "\" needs \"" + key + "\", as text");

    return value.toString();
}

double numberOf (const juce::var& command, const char* key, double lowest, double highest)
{
    const auto& value = command[key];

    if (! (value.isInt() || value.isInt64() || value.isDouble()) || ! std::isfinite (static_cast<double> (value)))
        throw Failure ("\"" + nameOf (command) + "\" needs \"" + key + "\", as a number");

    const auto number = static_cast<double> (value);

    if (number < lowest || number > highest)
        throw Failure (juce::String ("\"") + key + "\" is " + juce::String (number) + "; it must be between "
                       + juce::String (lowest) + " and " + juce::String (highest));

    return number;
}

bool switchValue (const juce::var& command)
{
    if (! command["on"].isBool())
        throw Failure (nameOf (command) + " needs on, true or false");

    return static_cast<bool> (command["on"]);
}

// A fixed-size envelope of both channels, made once for each live source.
juce::String envelope (const juce::AudioBuffer<float>& audio)
{
    constexpr int bins = 512;
    std::array<unsigned char, bins> peaks {};
    const auto size = static_cast<juce::int64> (audio.getNumSamples());

    for (int i = 0; i < bins && size > 0; ++i)
    {
        const auto start = static_cast<int> (i * size / bins);
        const auto end = static_cast<int> ((i + 1) * size / bins);
        const auto peak = audio.getMagnitude (start, juce::jmax (1, end - start));
        peaks[static_cast<size_t> (i)] = static_cast<unsigned char> (std::round (255.0f * std::min (1.0f, peak)));
    }

    return juce::String::toHexString (peaks.data(), bins, 0);
}

juce::File fileOf (const juce::var& command, const char* key)
{
    return juce::File::getCurrentWorkingDirectory().getChildFile (textOf (command, key));
}

double beatsPerBar (const Scenario& scenario)
{
    return scenario.numerator * 4.0 / scenario.denominator;
}

// The range shown on the page must be the one the CLI gets on save.
auto renderRange (const Scenario& scenario)
{
    auto from = scenario.renderFrom;
    auto beats = scenario.renderBeats;

    if (scenario.loop && ! beats)
    {
        if (juce::exactlyEqual (from, 0.0))
            from = scenario.loop->first;

        beats = scenario.loop->second - scenario.loop->first;
    }

    return std::pair { from, beats };
}

// Prepare every file beside its destination before changing any of them.
// Keep the old states until the JSON (published last) also succeeds.
struct PendingSave
{
    explicit PendingSave (const juce::File& target) : staged (target), previous (target)
    {
        if (target.isDirectory() || target.isSymbolicLink()
            || (target.exists() && ! target.copyFileTo (previous.getFile())))
            throw Failure ("Can't safely replace " + target.getFullPathName());
    }

    juce::TemporaryFile staged, previous;
};

void publishSave (const std::vector<std::unique_ptr<PendingSave>>& pending)
{
    for (auto it = pending.begin(); it != pending.end(); ++it)
    {
        if ((*it)->staged.overwriteTargetFileWithTemporary())
            continue;

        auto error = "Can't write " + (*it)->staged.getTargetFile().getFullPathName();
        while (it != pending.begin())
        {
            const auto& old = (*--it)->previous;
            const auto ok = old.getFile().existsAsFile() ? old.overwriteTargetFileWithTemporary()
                                                         : old.getTargetFile().deleteFile();
            if (! ok)
            {
                const auto recovery = old.getTargetFile().getNonexistentSibling();
                if (old.getFile().moveFileTo (recovery))
                    error += "\nPrevious state saved at " + recovery.getFullPathName();
                else
                    error += "\nCan't restore " + old.getTargetFile().getFullPathName();
            }
        }
        throw Failure (error);
    }
}

juce::var pair (const juce::var& first, const juce::var& second)
{
    return juce::Array<juce::var> { first, second };
}

/** Notes in the form a scenario writes them, but with nothing left out, and
    numbers for names. */
juce::var describeNotes (const std::vector<Note>& notes)
{
    juce::Array<juce::var> list;

    for (const auto& note : notes)
    {
        auto* object = new juce::DynamicObject();
        object->setProperty ("note", note.number);
        object->setProperty ("at", note.at);
        object->setProperty ("length", note.length);
        object->setProperty ("velocity", note.velocity);
        list.add (object);
    }

    return list;
}

template <typename Visit>
void forEachSlot (Scenario& scenario, Visit&& visit)
{
    for (auto& track : scenario.tracks)
        for (auto& slot : track.plugins)
            visit (slot);

    for (auto& slot : scenario.master.plugins)
        visit (slot);
}

} // namespace

//==============================================================================
Controller::Controller()
{
    options.realtime = true;
    options.loadFromCopies = true;  // so a rebuilt plugin can be loaded again without a restart
    block.setSize (2, maxBlockSize);
    replaceSession (Scenario{}, 0.0);
}

Controller::~Controller()
{
    if (onPluginsWillChange)
        onPluginsWillChange();
}

void Controller::prepare (double sampleRate, int blockSize)
{
    blockSize = juce::jlimit (1, maxBlockSize, blockSize);

    if (juce::exactlyEqual (sampleRate, options.sampleRate) && blockSize == options.blockSize)
        return;

    const auto previous = options;
    options.sampleRate = sampleRate;
    options.blockSize = blockSize;

    try
    {
        replaceSession (withLiveStates(), std::nullopt);
    }
    catch (...)
    {
        // The old session carries on, at the rate it was built for.
        options = previous;
        throw;
    }
}

void Controller::process (float* const* output, int numChannels, int numSamples)
{
    for (int channel = 0; channel < numChannels; ++channel)
        juce::FloatVectorOperations::clear (output[channel], numSamples);

    // If the message thread is in the middle of swapping the session, this
    // block stays silent rather than making the audio thread wait.
    const juce::SpinLock::ScopedTryLockType lock (sessionLock);

    if (! lock.isLocked() || session == nullptr || numChannels == 0)
        return;

    for (int done = 0; done < numSamples;)
    {
        const auto played = session->process (block, 0, juce::jmin (numSamples - done, block.getNumSamples()));

        if (numChannels == 1)
        {
            juce::FloatVectorOperations::addWithMultiply (output[0] + done, block.getReadPointer (0), 0.5f, played);
            juce::FloatVectorOperations::addWithMultiply (output[0] + done, block.getReadPointer (1), 0.5f, played);
        }
        else
        {
            juce::FloatVectorOperations::copy (output[0] + done, block.getReadPointer (0), played);
            juce::FloatVectorOperations::copy (output[1] + done, block.getReadPointer (1), played);
        }

        done += played;
    }
}

//==============================================================================
Scenario Controller::withLiveStates() const
{
    auto scenario = document;

    if (session == nullptr)
        return scenario;

    const auto capture = [this] (Track& track, int index)
    {
        for (size_t slot = 0; slot < track.plugins.size(); ++slot)
        {
            auto* plugin = session->getPlugin (index, static_cast<int> (slot));

            if (plugin == nullptr)
                continue;

            try
            {
                // The state as it stands now replaces the file the plugin
                // started from.
                track.plugins[slot].stateData = saveState (*plugin);
                track.plugins[slot].state = juce::File();
            }
            catch (const Failure&)
            {
                // A plugin with nothing to save starts again as the scenario describes it.
            }

            // Parameters the scenario sets are applied after the state, so
            // they have to follow the plugin too: a knob turned in its editor
            // must not spring back the next time the session is rebuilt.
            for (auto& [name, value] : track.plugins[slot].params)
                value = ParamValue { findParameter (*plugin, name).getValue(), {} };
        }
    };

    for (size_t i = 0; i < scenario.tracks.size(); ++i)
        capture (scenario.tracks[i], static_cast<int> (i));

    capture (scenario.master, -1);
    return scenario;
}

void Controller::replaceSession (const Scenario& next, std::optional<double> startBeat)
{
    auto sessionOptions = options;
    sessionOptions.startBeat = startBeat.value_or (session != nullptr ? session->toBeats (session->getPosition()) : 0.0);

    const auto keepPlaying = ! startBeat.has_value() && session != nullptr && session->isPlaying();

    // Build the new session first. If anything about it fails, this throws and
    // the old one carries on untouched.
    // Drop unused media after the discarded session has been destroyed, even
    // if a later file or plugin failed to load partway through construction.
    const juce::ScopeGuard trimCache { [this]
    {
        cache.releaseUnused();
        std::erase_if (waveforms, [] (const auto& item) { return item.first.expired(); });
    } };

    // If a build lands while the new session is loading, the next poll
    // must still notice it. The session may have copied the earlier build.
    auto startingStamps = stampsOnDisk (next);
    juce::StringArray freshWarnings;
    auto fresh = std::make_unique<Session> (next, sessionOptions, cache, freshWarnings);
    fresh->setPlaying (keepPlaying);

    if (! startBeat)
        dirty = hasUnsavedChanges();

    if (onPluginsWillChange)
        onPluginsWillChange();

    {
        const juce::SpinLock::ScopedLockType lock (sessionLock);
        std::swap (session, fresh);
    }

    fresh.reset();  // the old session and its plugins go here, outside the lock

    document = next;
    warnings = freshWarnings;
    observedStamps = loadedStamps = std::move (startingStamps);
    settlingStamps.clear();
    reportedStamps.clear();
}

juce::StringArray Controller::stampsOnDisk (const Scenario& scenario)
{
    juce::StringArray stamps;

    for (const auto& track : scenario.tracks)
        for (const auto& slot : track.plugins)
            stamps.add (buildStampOf (slot.path));

    for (const auto& slot : scenario.master.plugins)
        stamps.add (buildStampOf (slot.path));

    return stamps;
}

bool Controller::havePluginsChangedOnDisk (bool* statusChanged)
{
    const auto now = stampsOnDisk (document);

    if (statusChanged != nullptr)
        *statusChanged = now != observedStamps;

    if (now != observedStamps)
    {
        observedStamps = now;
        inventory.reset();
    }

    // A plugin that is missing is probably in the middle of being replaced.
    if (now == loadedStamps || now == reportedStamps || now.contains (juce::String()))
    {
        settlingStamps.clear();
        return false;
    }

    // Seen twice running, a second apart, the new build has finished arriving.
    if (now != settlingStamps)
    {
        settlingStamps = now;
        return false;
    }

    reportedStamps = now;
    return true;
}

bool Controller::usesPlugin (const juce::File& bundle) const
{
    const auto id = bundle.getFileIdentifier();
    const auto uses = [&] (const Track& track)
    {
        return std::any_of (track.plugins.begin(), track.plugins.end(), [&] (const PluginSlot& slot)
        {
            return slot.path == bundle || (id != 0 && slot.path.getFileIdentifier() == id);
        });
    };

    return uses (document.master) || std::any_of (document.tracks.begin(), document.tracks.end(), uses);
}

juce::AudioPluginInstance* Controller::getPlugin (int track, int slot)
{
    return session != nullptr ? session->getPlugin (track, slot) : nullptr;
}

//==============================================================================
int Controller::trackIndex (const juce::var& command) const
{
    const auto& track = command["track"];

    if (track.toString() == "master")
        return -1;

    if (! track.isInt() && ! track.isInt64() && ! track.isDouble())
        throw Failure ("\"" + nameOf (command) + "\" needs \"track\": a track's number, counted from 0, or \"master\"");

    const auto index = static_cast<int> (track);

    if (index < 0 || index >= static_cast<int> (document.tracks.size()))
        throw Failure ("There is no track " + juce::String (index) + ": this session has "
                       + juce::String (static_cast<int> (document.tracks.size())) + ", counted from 0");

    return index;
}

Track& Controller::trackFor (Scenario& scenario, const juce::var& command) const
{
    const auto index = trackIndex (command);
    return index == -1 ? scenario.master : scenario.tracks[static_cast<size_t> (index)];
}

size_t Controller::notesClipIndex (const juce::var& command, int track) const
{
    if (track == -1)
        throw Failure ("The master has no clips");

    const auto& clips = document.tracks[static_cast<size_t> (track)].clips;
    const auto index = static_cast<size_t> (numberOf (command, "clip", 0.0, 1.0e6));

    if (index >= clips.size())
        throw Failure ("That track has no clip " + juce::String (static_cast<int> (index)) + ", counted from 0");

    if (! clips[index].hasNotes())
        throw Failure ("Clip " + juce::String (static_cast<int> (index)) + " on that track is audio, not notes");

    return index;
}

void Controller::setNotes (int track, size_t clip, std::vector<Note> notes)
{
    auto& clips = document.tracks[static_cast<size_t> (track)].clips;
    clips[clip].notes = std::move (notes);
    session->setNotes (track, clips);
    dirty = true;
}

Clip Controller::clipToStartFrom() const
{
    const auto range = document.loop.has_value() ? *document.loop
                                                 : lastLoop.value_or (std::pair { 0.0, 8.0 * beatsPerBar (document) });

    Note note;
    note.length = range.second - range.first;

    Clip clip;
    clip.notes = { note };
    clip.at = range.first;
    return clip;
}

void Controller::handle (const juce::var& command)
{
    const auto what = nameOf (command);

    //==========================================================================
    // Transport
    if (what == "play")
    {
        session->setPlaying (true);
    }
    else if (what == "stop")
    {
        if (session->isPlaying())
            session->setPlaying (false);
        else
            session->moveTo (session->toSamples (document.loop.has_value() ? document.loop->first : 0.0));
    }
    else if (what == "toggle")
    {
        session->setPlaying (! session->isPlaying());
    }
    else if (what == "locate")
    {
        session->moveTo (session->toSamples (numberOf (command, "beat", 0.0, 1.0e6)));
    }
    else if (what == "setTempo")
    {
        auto next = withLiveStates();
        next.tempo = numberOf (command, "tempo", 20.0, 999.0);
        replaceSession (next, std::nullopt);
        dirty = true;
    }
    else if (what == "setLoop")
    {
        const auto switchingOff = command["on"].isBool() && ! static_cast<bool> (command["on"]);
        std::optional<std::pair<double, double>> loop;

        if (! switchingOff)
        {
            loop = lastLoop.value_or (std::pair { 0.0, 4.0 * beatsPerBar (document) });

            if (! command["start"].isVoid() || ! command["end"].isVoid())
                loop = std::pair { numberOf (command, "start", 0.0, 1.0e6), numberOf (command, "end", 0.0, 1.0e6) };

            if (loop->second <= loop->first)
                throw Failure ("The loop ends at beat " + juce::String (loop->second) + ", which is not after its start at beat "
                               + juce::String (loop->first));
        }

        {
            const juce::SpinLock::ScopedLockType lock (sessionLock);
            session->setLoop (loop);
        }

        if (loop.has_value())
            lastLoop = loop;

        document.loop = loop;
        dirty = true;
    }
    else if (what == "renderOneLoop")
    {
        if (! document.loop)
            throw Failure ("Turn on a loop before using it for the render.");

        document.renderFrom = 0.0;
        document.renderBeats.reset();
        dirty = true;
    }

    //==========================================================================
    // Mixer
    else if (what == "soloOnly")
    {
        const auto index = trackIndex (command);
        if (index == -1)
            throw Failure ("The master has no solo");

        for (size_t i = 0; i < document.tracks.size(); ++i)
            document.tracks[i].solo = i == static_cast<size_t> (index);

        document.tracks[static_cast<size_t> (index)].mute = false;
        const juce::SpinLock::ScopedLockType lock (sessionLock);
        session->setMix (document);
        dirty = true;
    }
    else if (what == "setGain" || what == "setPan" || what == "setMute" || what == "setSolo")
    {
        const auto index = trackIndex (command);
        auto& track = index == -1 ? document.master : document.tracks[static_cast<size_t> (index)];

        if (what == "setGain")
            track.gainDb = numberOf (command, "gain", -120.0, 24.0);
        else if (index == -1)
            throw Failure ("The master has no " + what.substring (3).toLowerCase());
        else if (what == "setMute")
            track.mute = switchValue (command);
        else if (what == "setSolo")
            track.solo = switchValue (command);
        else
            track.pan = numberOf (command, "pan", -1.0, 1.0);

        session->setMix (document);
        dirty = true;
    }
    else if (what == "setBypass")
    {
        const auto track = trackIndex (command);
        auto& plugins = trackFor (document, command).plugins;
        const auto slot = static_cast<int> (numberOf (command, "slot", 0.0, 1.0e6));

        if (slot >= static_cast<int> (plugins.size()))
            throw Failure ("That track has no plugin in slot " + juce::String (slot) + ", counted from 0");

        const auto on = switchValue (command);
        plugins[static_cast<size_t> (slot)].bypass = on;
        session->setBypass (track, slot, on);
        dirty = true;
    }
    else if (what == "refreshPlugins")
    {
        observedStamps = stampsOnDisk (document);
        inventory.reset();
    }
    else if (what == "renameTrack")
    {
        const auto index = trackIndex (command);

        if (index == -1)
            throw Failure ("The master can't be renamed");

        // Sidechains name the track that feeds them, so they follow the new
        // name. If that leaves one naming two tracks at once, playOrder()
        // refuses and nothing is renamed.
        auto next = document;
        auto& track = next.tracks[static_cast<size_t> (index)];
        const auto previous = track.name;
        const auto wasASource = next.trackNamed (previous) == static_cast<size_t> (index);

        track.name = textOf (command, "name");

        if (wasASource)
            forEachSlot (next, [&] (PluginSlot& slot)
            {
                if (slot.sidechain == previous)
                    slot.sidechain = track.name;
            });

        next.playOrder();
        document = next;
        dirty = true;
    }

    //==========================================================================
    // Tracks and plugins: each builds a new session from the changed scenario.
    else if (what == "addTrack")
    {
        const auto isInstrument = ! command["plugin"].isVoid();
        const auto source = fileOf (command, isInstrument ? "plugin" : "file");
        auto next = withLiveStates();

        Track track;
        track.name = source.getFileNameWithoutExtension();

        // A name of its own, so a sidechain can always say which track it means.
        const auto taken = [&next] (const juce::String& name)
        {
            return std::any_of (next.tracks.begin(), next.tracks.end(), [&] (const Track& other) { return other.name == name; });
        };

        for (int number = 2; taken (track.name); ++number)
            track.name = source.getFileNameWithoutExtension() + " " + juce::String (number);

        // The first track in an empty session sets the loop to the length of
        // what is on it, so pressing play goes round it.
        const auto setsLoop = next.tracks.empty() && ! next.loop.has_value() && ! lastLoop.has_value();

        if (isInstrument)
        {
            track.clips.push_back (clipToStartFrom());
            track.plugins.emplace_back().path = source;

            if (setsLoop)
                next.loop = std::pair { track.clips[0].at, track.clips[0].at + track.clips[0].notesEnd() };
        }
        else
        {
            track.clips.emplace_back().file = source;

            if (setsLoop)
            {
                // Whole beats when the file is close to them, which it is when
                // the tempo matches. The session picks up any warnings below.
                juce::StringArray ignored;
                const auto audio = cache.get (source, options.sampleRate, ignored);
                const auto beats = audio->getNumSamples() / (options.sampleRate * 60.0 / next.tempo);
                const auto whole = std::round (beats);
                next.loop = std::pair { 0.0, whole >= 1.0 && std::abs (beats - whole) < 0.02 ? whole : beats };
            }
        }

        next.tracks.push_back (std::move (track));
        replaceSession (next, std::nullopt);
        lastLoop = document.loop.has_value() ? document.loop : lastLoop;
        dirty = true;
    }
    else if (what == "removeTrack")
    {
        const auto index = trackIndex (command);

        if (index == -1)
            throw Failure ("The master can't be removed");

        auto next = withLiveStates();

        // Whatever the track fed is fed by nothing now.
        if (next.trackNamed (next.tracks[static_cast<size_t> (index)].name) == static_cast<size_t> (index))
            forEachSlot (next, [name = next.tracks[static_cast<size_t> (index)].name] (PluginSlot& slot)
            {
                if (slot.sidechain == name)
                    slot.sidechain.clear();
            });

        next.tracks.erase (next.tracks.begin() + index);
        replaceSession (next, std::nullopt);
        dirty = true;

        // The tracks after it have moved up one.
        std::map<std::pair<int, size_t>, NoteHistory> kept;

        for (auto& [place, history] : noteHistory)
            if (place.first != index)
                kept[{ place.first - (place.first > index ? 1 : 0), place.second }] = std::move (history);

        noteHistory = std::move (kept);
    }
    else if (what == "addPlugin")
    {
        auto next = withLiveStates();
        trackFor (next, command).plugins.emplace_back().path = fileOf (command, "path");
        replaceSession (next, std::nullopt);
        dirty = true;
    }
    else if (what == "reloadPlugins")
    {
        replaceSession (withLiveStates(), std::nullopt);
    }
    else if (what == "removePlugin")
    {
        auto next = withLiveStates();
        auto& plugins = trackFor (next, command).plugins;
        const auto slot = static_cast<int> (numberOf (command, "slot", 0.0, 1.0e6));

        if (slot >= static_cast<int> (plugins.size()))
            throw Failure ("That track has no plugin in slot " + juce::String (slot) + ", counted from 0");

        plugins.erase (plugins.begin() + slot);
        replaceSession (next, std::nullopt);
        dirty = true;
    }
    else if (what == "setSidechain")
    {
        auto next = withLiveStates();
        auto& plugins = trackFor (next, command).plugins;
        const auto slot = static_cast<int> (numberOf (command, "slot", 0.0, 1.0e6));

        if (slot >= static_cast<int> (plugins.size()))
            throw Failure ("That track has no plugin in slot " + juce::String (slot) + ", counted from 0");

        juce::String source;

        if (! command["from"].isVoid())
        {
            const auto from = static_cast<int> (numberOf (command, "from", 0.0, 1.0e6));

            if (from >= static_cast<int> (next.tracks.size()))
                throw Failure ("\"from\" is " + juce::String (from) + ", and there is no track " + juce::String (from) + ": this session has "
                               + juce::String (static_cast<int> (next.tracks.size())) + ", counted from 0");

            source = next.tracks[static_cast<size_t> (from)].name;
        }

        plugins[static_cast<size_t> (slot)].sidechain = source;
        replaceSession (next, std::nullopt);
        dirty = true;
    }

    //==========================================================================
    // Notes
    else if (what == "addNotes")
    {
        auto next = withLiveStates();

        if (trackIndex (command) == -1)
            throw Failure ("The master has no clips");

        trackFor (next, command).clips.push_back (clipToStartFrom());
        replaceSession (next, std::nullopt);
        dirty = true;
    }
    else if (what == "setNotes")
    {
        const auto track = trackIndex (command);
        const auto index = notesClipIndex (command, track);
        const auto& current = document.tracks[static_cast<size_t> (track)].clips[index];

        auto changed = current;
        changed.readNotes (command["notes"], "notes");

        // An edit may return to the original notes. Acknowledge even that
        // case, without creating undo history or marking the document dirty.
        if (command.hasProperty ("revision"))
            noteRevision = static_cast<int> (numberOf (command, "revision", 1, std::numeric_limits<int>::max()));

        if (changed.notes == current.notes)
            return;

        auto& history = noteHistory[{ track, index }];
        history.undone.clear();
        history.done.push_back (current.notes);
        setNotes (track, index, std::move (changed.notes));
    }
    else if (what == "undo" || what == "redo")
    {
        const auto track = trackIndex (command);
        const auto index = notesClipIndex (command, track);
        auto& history = noteHistory[{ track, index }];
        auto& from = what == "undo" ? history.done : history.undone;
        auto& to = what == "undo" ? history.undone : history.done;

        if (from.empty())
            return;

        to.push_back (document.tracks[static_cast<size_t> (track)].clips[index].notes);
        setNotes (track, index, std::move (from.back()));
        from.pop_back();
    }
    else if (what == "holdKey")
    {
        const auto track = trackIndex (command);

        if (track == -1)
            throw Failure ("The master has no instrument");

        if (command["note"].isVoid())
            session->holdKey (track, 0, 0);
        else
            session->holdKey (track, static_cast<int> (numberOf (command, "note", 0.0, 127.0)),
                              static_cast<int> (numberOf (command, "velocity", 1.0, 127.0)));
    }

    //==========================================================================
    // Files
    else if (what == "new")
    {
        replaceSession (Scenario{}, 0.0);
        file = juce::File();
        lastLoop.reset();
        noteHistory.clear();
        dirty = false;
    }
    else if (what == "open" || what == "reload")
    {
        if (what == "reload" && file == juce::File())
            throw Failure ("There is nothing to reload: this session has not been saved to a file");

        const auto source = what == "open" ? fileOf (command, "path") : file;

        replaceSession (Scenario::load (source), 0.0);
        file = source;
        lastLoop = document.loop;
        noteHistory.clear();
        dirty = false;
    }
    else if (what == "save")
    {
        if (file == juce::File())
            throw Failure ("This session has no file yet: use saveAs, with a path");

        save (file);
    }
    else if (what == "saveAs")
    {
        save (fileOf (command, "path"));
    }
    else
    {
        throw Failure (what.isEmpty() ? juce::String ("A command needs \"do\": what to do")
                                      : "dawbox has no command called \"" + what + "\"");
    }
}

void Controller::save (const juce::File& destination)
{
    auto toWrite = withLiveStates();
    const auto folder = destination.getParentDirectory();
    const auto stem = destination.getFileNameWithoutExtension();

    if (! folder.createDirectory())
        throw Failure ("Can't create the folder: " + folder.getFullPathName());

    std::tie (toWrite.renderFrom, toWrite.renderBeats) = renderRange (document);

    std::vector<std::unique_ptr<PendingSave>> pending;
    const auto stage = [&] (const juce::File& target)
    {
        pending.push_back (std::make_unique<PendingSave> (target));
        return pending.back()->staged.getFile();
    };

    // Each plugin's state goes in a file of its own beside the scenario.
    const auto writeStates = [&] (Track& track, const juce::String& label)
    {
        for (size_t slot = 0; slot < track.plugins.size(); ++slot)
        {
            auto& plugin = track.plugins[slot];

            if (plugin.stateData.isEmpty())
                continue;

            const auto stateFile = folder.getChildFile (stem + "-" + label + "-" + juce::String (static_cast<int> (slot) + 1) + ".state");

            if (! stage (stateFile).replaceWithData (plugin.stateData.getData(), plugin.stateData.getSize()))
                throw Failure ("Can't write: " + stateFile.getFullPathName());

            plugin.state = stateFile;
        }
    };

    for (size_t i = 0; i < toWrite.tracks.size(); ++i)
        writeStates (toWrite.tracks[i], juce::String (static_cast<int> (i) + 1));

    writeStates (toWrite.master, "master");

    if (! stage (destination).replaceWithText (toWrite.toJson (folder)))
        throw Failure ("Can't write: " + destination.getFullPathName());

    publishSave (pending);

    // Continue following the loop on the next save in this session.
    toWrite.renderBeats = document.renderBeats;
    toWrite.renderFrom = document.renderFrom;
    document = std::move (toWrite);
    file = destination;
    session->clearPluginEdits();
    dirty = false;
}

//==============================================================================
juce::var Controller::getState() const
{
    const auto reports = session->getPluginReports();
    const auto folder = pluginFolder();
    size_t nextReport = 0;
    double lastClipEnd = 0.0;

    const auto describePlugins = [&] (const Track& track)
    {
        juce::Array<juce::var> list;

        for (const auto& slot : track.plugins)
        {
            const auto index = static_cast<int> (nextReport);
            const auto& report = reports[nextReport++];
            auto* plugin = new juce::DynamicObject();
            if (observedStamps[index] != loadedStamps[index])
                plugin->setProperty ("diskStatus", observedStamps[index].isEmpty() ? "missing" : "changed");
            plugin->setProperty ("name", report.name);
            plugin->setProperty ("version", report.version);
            plugin->setProperty ("path", slot.path.getFullPathName());
            plugin->setProperty ("latency", report.latencySamples);
            plugin->setProperty ("bypass", slot.bypass);
            plugin->setProperty ("takesMidi", report.takesMidi);

            // Whether a track can feed it, and the name of the one that does.
            plugin->setProperty ("sidechainInput", report.hasSidechainInput);
            plugin->setProperty ("sidechain", slot.sidechain);

            // Which build this is, for one that came from dawbox's own folder.
            const auto label = slot.path.isAChildOf (folder) ? slot.path.getParentDirectory().getRelativePathFrom (folder) : juce::String();
            plugin->setProperty ("label", label == "." ? juce::String() : label);

            list.add (plugin);
        }

        return list;
    };

    juce::Array<juce::var> tracks;

    for (const auto& track : document.tracks)
    {
        juce::Array<juce::var> clips;
        size_t audioIndex = 0;

        for (const auto& clip : track.clips)
        {
            // How long the clip plays for, in beats. A looped clip with no
            // length has none: it plays to the end of whatever is shown.
            std::optional<double> length = clip.length;
            auto cycle = clip.loopBeats;

            auto* object = new juce::DynamicObject();

            if (! clip.hasNotes())
            {
                const auto audio = session->getAudio (tracks.size(), audioIndex++);
                auto& wave = waveforms[audio];

                if (wave.isEmpty())
                    wave = envelope (*audio);

                cycle = session->toBeats (audio->getNumSamples());
                object->setProperty ("wave", wave);
                object->setProperty ("sourceLength", cycle);
            }

            if (! length && ! clip.loop)
                length = clip.hasNotes() ? clip.notesEnd() : cycle;

            // An open-ended clip needs room on the timeline for at least one pass.
            lastClipEnd = juce::jmax (lastClipEnd, clip.at + length.value_or (cycle));

            const auto numNotes = static_cast<int> (clip.notes.size());

            object->setProperty ("name", ! clip.hasNotes() ? clip.file.getFileName()
                                       : numNotes == 0     ? juce::String ("no notes")
                                                           : juce::String (numNotes) + (numNotes == 1 ? " note" : " notes"));
            object->setProperty ("at", clip.at);
            object->setProperty ("length", length.has_value() ? juce::var (*length) : juce::var());
            object->setProperty ("loop", clip.loop);

            // Only a clip of notes has these: the notes, and how far into the
            // clip one can be put and still be played, if there is a limit.
            if (clip.hasNotes())
            {
                object->setProperty ("notes", describeNotes (clip.notes));
                object->setProperty ("room", clip.loop               ? juce::var (juce::jmin (clip.loopBeats, clip.length.value_or (clip.loopBeats)))
                                           : clip.length.has_value() ? juce::var (*clip.length)
                                                                     : juce::var());
            }

            clips.add (object);
        }

        auto* object = new juce::DynamicObject();
        object->setProperty ("name", track.name);
        object->setProperty ("gain", track.gainDb);
        object->setProperty ("pan", track.pan);
        object->setProperty ("mute", track.mute);
        object->setProperty ("solo", track.solo);
        object->setProperty ("clips", clips);
        object->setProperty ("plugins", describePlugins (track));
        tracks.add (object);
    }

    auto* master = new juce::DynamicObject();
    master->setProperty ("gain", document.master.gainDb);
    master->setProperty ("plugins", describePlugins (document.master));

    const auto shownLoop = document.loop.has_value() ? document.loop : lastLoop;
    auto* loop = new juce::DynamicObject();
    loop->setProperty ("on", document.loop.has_value());
    loop->setProperty ("start", shownLoop.has_value() ? shownLoop->first : 0.0);
    loop->setProperty ("end", shownLoop.has_value() ? shownLoop->second : 4.0 * beatsPerBar (document));

    // How much timeline there is to show: everything that plays, to the next bar.
    const auto bar = beatsPerBar (document);
    const auto furthest = juce::jmax (lastClipEnd, shownLoop.has_value() ? shownLoop->second : 0.0, bar);

    if (! inventory)
    {
        inventory.emplace();
        inventoryError.clear();

        try
        {
            for (const auto& plugin : listInstalledPlugins())
                inventory->add (describeInstalledPlugin (plugin));
        }
        catch (const Failure& failure)
        {
            inventoryError = failure.what();
        }
    }

    juce::Array<juce::var> warningList;

    if (inventoryError.isNotEmpty())
        warningList.add (inventoryError);

    for (const auto& warning : warnings)
        warningList.add (warning);

    auto* state = new juce::DynamicObject();
    state->setProperty ("file", file.getFullPathName());
    state->setProperty ("name", file == juce::File() ? juce::String ("Untitled") : file.getFileNameWithoutExtension());
    state->setProperty ("unsaved", hasUnsavedChanges());
    state->setProperty ("noteRevision", noteRevision);
    state->setProperty ("sampleRate", options.sampleRate);
    state->setProperty ("tempo", document.tempo);
    state->setProperty ("timeSignature", pair (document.numerator, document.denominator));
    state->setProperty ("beatsPerBar", bar);
    state->setProperty ("length", std::ceil (furthest / bar - 1.0e-9) * bar);
    state->setProperty ("loop", loop);
    const auto [from, beats] = renderRange (document);
    auto* render = new juce::DynamicObject();
    render->setProperty ("from", from);
    render->setProperty ("beats", beats ? juce::var (*beats) : juce::var());
    render->setProperty ("tail", document.tailSeconds);
    state->setProperty ("render", render);
    state->setProperty ("tracks", tracks);
    state->setProperty ("master", master);
    state->setProperty ("pluginFolder", folder.getFullPathName());
    state->setProperty ("available", *inventory);
    state->setProperty ("warnings", warningList);
    return state;
}

juce::var Controller::getMeters()
{
    juce::Array<juce::var> peaks;

    for (int track = 0; track < static_cast<int> (document.tracks.size()); ++track)
        peaks.add (session->takePeak (track));

    auto* meters = new juce::DynamicObject();
    meters->setProperty ("playing", session->isPlaying());
    meters->setProperty ("beat", session->toBeats (session->getPosition()));
    meters->setProperty ("peaks", peaks);
    meters->setProperty ("master", session->takePeak (-1));
    return meters;
}

} // namespace dawbox
