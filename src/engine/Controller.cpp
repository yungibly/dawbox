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
//
//   { "do": "setGain", "track": 0, "gain": -3 }    decibels
//   { "do": "setPan", "track": 0, "pan": -0.5 }    -1 left .. 1 right
//   { "do": "renameTrack", "track": 0, "name": "Keys" }
//   { "do": "addTrack", "file": "..." }            a new track playing this audio file
//   { "do": "removeTrack", "track": 0 }
//   { "do": "addPlugin", "track": 0, "path": "..." }
//   { "do": "removePlugin", "track": 0, "slot": 0 }
//   { "do": "setSidechain", "track": 0, "slot": 0, "from": 1 }
//                                                  feeds that plugin's sidechain input from track 1;
//                                                  without "from", from nothing
//   { "do": "reloadPlugins" }                      loads every plugin again, picking up any rebuilt since
//
// Adding or removing a track or plugin, changing the tempo, and opening a file
// all replace the running session with a new one built from the changed
// scenario. Each plugin's state is carried across, so nothing is lost but
// whatever was still ringing.

#include "Controller.h"

#include "PluginFolder.h"
#include "PluginLoader.h"

#include <algorithm>
#include <cmath>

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

juce::File fileOf (const juce::var& command, const char* key)
{
    return juce::File::getCurrentWorkingDirectory().getChildFile (textOf (command, key));
}

double beatsPerBar (const Scenario& scenario)
{
    return scenario.numerator * 4.0 / scenario.denominator;
}

juce::var pair (const juce::var& first, const juce::var& second)
{
    return juce::Array<juce::var> { first, second };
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
    juce::StringArray freshWarnings;
    auto fresh = std::make_unique<Session> (next, sessionOptions, cache, freshWarnings);
    fresh->setPlaying (keepPlaying);

    if (onPluginsWillChange)
        onPluginsWillChange();

    {
        const juce::SpinLock::ScopedLockType lock (sessionLock);
        std::swap (session, fresh);
    }

    fresh.reset();  // the old session and its plugins go here, outside the lock

    document = next;
    warnings = freshWarnings;
    loadedStamps = stampsOnDisk();
    settlingStamps.clear();
    reportedStamps.clear();
}

juce::StringArray Controller::stampsOnDisk() const
{
    juce::StringArray stamps;

    for (const auto& track : document.tracks)
        for (const auto& slot : track.plugins)
            stamps.add (buildStampOf (slot.path));

    for (const auto& slot : document.master.plugins)
        stamps.add (buildStampOf (slot.path));

    return stamps;
}

bool Controller::havePluginsChangedOnDisk()
{
    const auto now = stampsOnDisk();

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

    //==========================================================================
    // Mixer
    else if (what == "setGain" || what == "setPan")
    {
        const auto index = trackIndex (command);
        auto& track = index == -1 ? document.master : document.tracks[static_cast<size_t> (index)];

        if (what == "setGain")
            track.gainDb = numberOf (command, "gain", -120.0, 24.0);
        else if (index == -1)
            throw Failure ("The master has no pan");
        else
            track.pan = numberOf (command, "pan", -1.0, 1.0);

        session->setGain (index, track.gainDb, track.pan);
        dirty = true;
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
        const auto audioFile = fileOf (command, "file");
        juce::StringArray ignored;
        const auto audio = cache.get (audioFile, options.sampleRate, ignored);

        auto next = withLiveStates();

        Track track;
        track.name = audioFile.getFileNameWithoutExtension();

        // A name of its own, so a sidechain can always say which track it means.
        const auto taken = [&next] (const juce::String& name)
        {
            return std::any_of (next.tracks.begin(), next.tracks.end(), [&] (const Track& other) { return other.name == name; });
        };

        for (int number = 2; taken (track.name); ++number)
            track.name = audioFile.getFileNameWithoutExtension() + " " + juce::String (number);

        track.clips.push_back ({ .file = audioFile });
        next.tracks.push_back (std::move (track));

        // The first audio in an empty session sets the loop to its own length,
        // so pressing play goes round it. Whole beats when the file is close
        // to them, which it is when the tempo matches.
        if (next.tracks.size() == 1 && ! next.loop.has_value() && ! lastLoop.has_value())
        {
            const auto beats = audio->getNumSamples() / (options.sampleRate * 60.0 / next.tempo);
            const auto whole = std::round (beats);
            next.loop = std::pair { 0.0, whole >= 1.0 && std::abs (beats - whole) < 0.02 ? whole : beats };
        }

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
    }
    else if (what == "addPlugin")
    {
        auto next = withLiveStates();
        trackFor (next, command).plugins.push_back ({ .path = fileOf (command, "path") });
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
    // Files
    else if (what == "new")
    {
        replaceSession (Scenario{}, 0.0);
        file = juce::File();
        lastLoop.reset();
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

    // Each plugin's state goes in a file of its own beside the scenario.
    const auto writeStates = [&] (Track& track, const juce::String& label)
    {
        for (size_t slot = 0; slot < track.plugins.size(); ++slot)
        {
            auto& plugin = track.plugins[slot];

            if (plugin.stateData.isEmpty())
                continue;

            const auto stateFile = folder.getChildFile (stem + "-" + label + "-" + juce::String (static_cast<int> (slot) + 1) + ".state");

            if (! stateFile.replaceWithData (plugin.stateData.getData(), plugin.stateData.getSize()))
                throw Failure ("Can't write: " + stateFile.getFullPathName());

            plugin.state = stateFile;
        }
    };

    for (size_t i = 0; i < toWrite.tracks.size(); ++i)
        writeStates (toWrite.tracks[i], juce::String (static_cast<int> (i) + 1));

    writeStates (toWrite.master, "master");

    if (! destination.replaceWithText (toWrite.toJson (folder)))
        throw Failure ("Can't write: " + destination.getFullPathName());

    document = toWrite;
    file = destination;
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
            const auto& report = reports[nextReport++];
            auto* plugin = new juce::DynamicObject();
            plugin->setProperty ("name", report.name);
            plugin->setProperty ("version", report.version);
            plugin->setProperty ("path", slot.path.getFullPathName());
            plugin->setProperty ("latency", report.latencySamples);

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

        for (const auto& clip : track.clips)
        {
            // How long the clip plays for, in beats. A looped clip with no
            // length has none: it plays to the end of whatever is shown.
            std::optional<double> length = clip.length;

            if (! length.has_value() && ! clip.loop && clip.hasNotes())
            {
                length = clip.notesEnd();
            }
            else if (! length.has_value() && ! clip.loop)
            {
                juce::StringArray ignored;
                length = cache.get (clip.file, options.sampleRate, ignored)->getNumSamples() / (options.sampleRate * 60.0 / document.tempo);
            }

            if (length.has_value())
                lastClipEnd = juce::jmax (lastClipEnd, clip.at + *length);

            auto* object = new juce::DynamicObject();
            object->setProperty ("name", clip.hasNotes() ? juce::String (clip.notes.size()) + (clip.notes.size() == 1 ? " note" : " notes")
                                                         : clip.file.getFileName());
            object->setProperty ("at", clip.at);
            object->setProperty ("length", length.has_value() ? juce::var (*length) : juce::var());
            object->setProperty ("loop", clip.loop);
            clips.add (object);
        }

        auto* object = new juce::DynamicObject();
        object->setProperty ("name", track.name);
        object->setProperty ("gain", track.gainDb);
        object->setProperty ("pan", track.pan);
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

    juce::Array<juce::var> available;

    for (const auto& plugin : listInstalledPlugins())
    {
        auto* object = new juce::DynamicObject();
        object->setProperty ("name", plugin.name);
        object->setProperty ("label", plugin.label);
        object->setProperty ("path", plugin.path.getFullPathName());
        available.add (object);
    }

    juce::Array<juce::var> warningList;

    for (const auto& warning : warnings)
        warningList.add (warning);

    auto* state = new juce::DynamicObject();
    state->setProperty ("file", file.getFullPathName());
    state->setProperty ("name", file == juce::File() ? juce::String ("Untitled") : file.getFileNameWithoutExtension());
    state->setProperty ("unsaved", dirty);
    state->setProperty ("sampleRate", options.sampleRate);
    state->setProperty ("tempo", document.tempo);
    state->setProperty ("timeSignature", pair (document.numerator, document.denominator));
    state->setProperty ("beatsPerBar", bar);
    state->setProperty ("length", std::ceil (furthest / bar - 1.0e-9) * bar);
    state->setProperty ("loop", loop);
    state->setProperty ("tracks", tracks);
    state->setProperty ("master", master);
    state->setProperty ("pluginFolder", folder.getFullPathName());
    state->setProperty ("available", available);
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
