#include "Scenario.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace dawbox
{

namespace
{

//==============================================================================
// Reading single values. `where` names the setting, for the error message.

double toNumber (const juce::var& value, const juce::String& where)
{
    if (! (value.isInt() || value.isInt64() || value.isDouble()))
        throw Failure (where + " must be a number");

    const auto number = static_cast<double> (value);

    if (! std::isfinite (number))
        throw Failure (where + " must be a finite number");

    return number;
}

double toNumberWithin (const juce::var& value, double lowest, double highest, const juce::String& where)
{
    const auto number = toNumber (value, where);

    if (number < lowest || number > highest)
        throw Failure (where + " is " + juce::String (number) + "; it must be between "
                       + juce::String (lowest) + " and " + juce::String (highest));

    return number;
}

int toWholeNumberWithin (const juce::var& value, int lowest, int highest, const juce::String& where)
{
    const auto number = toNumberWithin (value, lowest, highest, where);

    if (std::floor (number) != number)
        throw Failure (where + " must be a whole number");

    return static_cast<int> (number);
}

/** A place on the timeline, in beats from 0. */
double toPosition (const juce::var& value, const juce::String& where)
{
    const auto beats = toNumber (value, where);

    if (beats < 0.0)
        throw Failure (where + " is " + juce::String (beats) + "; positions are in beats counted from 0, so can't be negative");

    return beats;
}

double toLength (const juce::var& value, const juce::String& where)
{
    const auto beats = toNumber (value, where);

    if (beats <= 0.0)
        throw Failure (where + " is " + juce::String (beats) + "; a length in beats must be more than 0");

    return beats;
}

juce::String toText (const juce::var& value, const juce::String& where)
{
    if (! value.isString() || value.toString().isEmpty())
        throw Failure (where + " must be text, in quotes");

    return value.toString();
}

bool toBool (const juce::var& value, const juce::String& where)
{
    if (! value.isBool())
        throw Failure (where + " must be true or false");

    return static_cast<bool> (value);
}

const juce::Array<juce::var>& toList (const juce::var& value, const juce::String& where)
{
    if (const auto* list = value.getArray())
        return *list;

    throw Failure (where + " must be a list, written [ ... ]");
}

const juce::NamedValueSet& toSettings (const juce::var& value, const juce::String& where)
{
    if (const auto* object = value.getDynamicObject())
        return object->getProperties();

    throw Failure (where + " must be an object, written { ... }");
}

ParamValue toParamValue (const juce::var& value, const juce::String& where)
{
    if (value.isString())
        return { {}, toText (value, where) };

    if (value.isInt() || value.isInt64() || value.isDouble())
    {
        const auto number = toNumber (value, where);

        if (number < 0.0 || number > 1.0)
            throw Failure (where + " is " + juce::String (number)
                           + ", but a number here is the normalised value, from 0 to 1. To give the value as the plugin"
                             " displays it, write it as text: \"" + juce::String (number) + "\"");

        return { static_cast<float> (number), {} };
    }

    throw Failure (where + " must be a number (the normalised value, 0 to 1) or text (the value as the plugin displays it)");
}

//==============================================================================
/** Reads the settings of one JSON object and refuses any it was never asked
    for, so a misspelt setting is an error and not a silently ignored one. */
class Reader
{
public:
    Reader (const juce::var& value, juce::String location)
        : where (std::move (location)), object (value.getDynamicObject())
    {
        if (object == nullptr)
            throw Failure (name() + " must be an object, written { ... }");
    }

    /** The setting's value, or nullptr when the scenario leaves it out. */
    const juce::var* find (const char* key)
    {
        known.add (key);
        return object->hasProperty (key) ? &object->getProperty (key) : nullptr;
    }

    const juce::var& require (const char* key)
    {
        if (const auto* value = find (key))
            return *value;

        throw Failure (name() + " needs \"" + key + "\"");
    }

    /** The full name of one of this object's settings, such as tracks[0].gain. */
    juce::String path (const char* key) const
    {
        return where.isEmpty() ? juce::String (key) : where + "." + key;
    }

    /** Call after reading everything: throws if the object holds anything else. */
    void finish() const
    {
        for (const auto& property : object->getProperties())
            if (! known.contains (property.name.toString()))
                throw Failure (name() + " has a setting dawbox doesn't know: \"" + property.name.toString()
                               + "\". It knows: " + known.joinIntoString (", "));
    }

private:
    juce::String name() const { return where.isEmpty() ? juce::String ("The scenario") : where; }

    juce::String where;
    juce::DynamicObject* object;
    juce::StringArray known;
};

juce::String indexed (const juce::String& list, int index)
{
    return list + "[" + juce::String (index) + "]";
}

//==============================================================================
/** Reads something drawn over time, a list of [beat, value] points, into beat
    order. `toValue (value, where)` reads each point's value. */
template <typename Point, typename ToValue>
std::vector<Point> toPoints (const juce::var& value, const juce::String& where, ToValue&& toValue)
{
    std::vector<Point> points;
    const auto& list = toList (value, where);

    if (list.isEmpty())
        throw Failure (where + " needs at least one point, written [beat, value]");

    for (int i = 0; i < list.size(); ++i)
    {
        const auto pointWhere = indexed (where, i);
        const auto& pair = toList (list.getReference (i), pointWhere);

        if (pair.size() != 2)
            throw Failure (pointWhere + " must be a pair, written [beat, value]");

        points.push_back ({ toPosition (pair.getReference (0), pointWhere + " (the beat)"),
                            toValue (pair.getReference (1), pointWhere + " (the value)") });
    }

    // Stable, so two points on the same beat keep the order they were written
    // in: that is how a sudden jump is drawn.
    std::stable_sort (points.begin(), points.end(), [] (const Point& a, const Point& b) { return a.beat < b.beat; });

    return points;
}

PluginSlot toPluginSlot (const juce::var& value, const juce::String& where, const juce::File& base)
{
    Reader reader (value, where);
    PluginSlot slot;

    slot.path = base.getChildFile (toText (reader.require ("path"), reader.path ("path")));

    if (const auto* bypass = reader.find ("bypass"))
        slot.bypass = toBool (*bypass, reader.path ("bypass"));

    if (const auto* state = reader.find ("state"))
        slot.state = base.getChildFile (toText (*state, reader.path ("state")));

    if (const auto* params = reader.find ("params"))
        for (const auto& param : toSettings (*params, reader.path ("params")))
            slot.params.emplace_back (param.name.toString(),
                                      toParamValue (param.value, reader.path ("params") + "." + param.name.toString()));

    if (const auto* automation = reader.find ("automation"))
        for (const auto& lane : toSettings (*automation, reader.path ("automation")))
            slot.automation.push_back ({ lane.name.toString(),
                                         toPoints<AutomationPoint> (lane.value, reader.path ("automation") + "." + lane.name.toString(),
                                                                    toParamValue) });

    if (const auto* sidechain = reader.find ("sidechain"))
        slot.sidechain = toText (*sidechain, reader.path ("sidechain"));

    reader.finish();
    return slot;
}

std::vector<PluginSlot> toPluginSlots (Reader& reader, const juce::File& base)
{
    std::vector<PluginSlot> slots;

    if (const auto* plugins = reader.find ("plugins"))
    {
        const auto& list = toList (*plugins, reader.path ("plugins"));

        for (int i = 0; i < list.size(); ++i)
            slots.push_back (toPluginSlot (list.getReference (i), indexed (reader.path ("plugins"), i), base));
    }

    return slots;
}

//==============================================================================
const juce::StringArray noteLetters { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };

/** A note's name, with middle C (60) as C3: the way Logic and Ableton Live
    count octaves. */
juce::String noteName (int number)
{
    return noteLetters[number % 12] + juce::String (number / 12 - 2);
}

/** Reads a note as MIDI numbers it, or by its name: "C3", "F#2", "Bb-1". */
int toNoteNumber (const juce::var& value, const juce::String& where)
{
    if (! value.isString())
        return toWholeNumberWithin (value, 0, 127, where);

    const auto name = value.toString();
    const auto letter = noteLetters.indexOf (name.substring (0, 1), true);
    const auto accidental = name.substring (1, 2);
    const auto semitones = accidental == "#" ? 1 : accidental == "b" ? -1 : 0;
    const auto octave = name.substring (semitones == 0 ? 1 : 2);

    if (letter < 0 || octave.isEmpty() || octave != juce::String (octave.getIntValue()))
        throw Failure (where + " is \"" + name + "\", which is not a note. Write its MIDI number, from 0 to 127, or its name and octave,"
                               " such as \"C3\" (middle C, number 60), \"F#2\" or \"Bb4\"");

    const auto number = letter + semitones + 12 * (octave.getIntValue() + 2);

    if (number < 0 || number > 127)
        throw Failure (where + " is \"" + name + "\", which MIDI has no number for: notes go from " + noteName (0) + " to " + noteName (127));

    return number;
}

Note toNote (const juce::var& value, const juce::String& where)
{
    Reader reader (value, where);
    Note note;

    note.number = toNoteNumber (reader.require ("note"), reader.path ("note"));

    if (const auto* at = reader.find ("at"))
        note.at = toPosition (*at, reader.path ("at"));

    if (const auto* length = reader.find ("length"))
        note.length = toLength (*length, reader.path ("length"));

    if (const auto* velocity = reader.find ("velocity"))
        note.velocity = toWholeNumberWithin (*velocity, 1, 127, reader.path ("velocity"));

    reader.finish();
    return note;
}

/** Reads what a clip of notes adds to the settings every clip has. */
void readNotes (Clip& clip, const juce::var& notes, const juce::var* loop, const Reader& reader)
{
    if (toList (notes, reader.path ("notes")).isEmpty())
        throw Failure (reader.path ("notes") + " needs at least one note, written { \"note\": \"C3\" }");

    if (loop != nullptr)
    {
        // An audio file has a length to go round. Notes have none, and guessing
        // one (to the last note's end, to the next bar) would often be wrong.
        if (loop->isBool())
            throw Failure (reader.path ("loop") + " must be a number for a clip of notes: how many beats of it go round, such as 4");

        clip.loop = true;
        clip.loopBeats = toLength (*loop, reader.path ("loop"));
    }

    clip.readNotes (notes, reader.path ("notes"));
}

Clip toClip (const juce::var& value, const juce::String& where, const juce::File& base)
{
    Reader reader (value, where);
    Clip clip;

    const auto* file = reader.find ("file");
    const auto* notes = reader.find ("notes");
    const auto* loop = reader.find ("loop");

    if ((file == nullptr) == (notes == nullptr))
        throw Failure (where + (file == nullptr ? " needs \"file\", for a clip of audio, or \"notes\""
                                                : " has both \"file\" and \"notes\". A clip is one or the other: use two"));

    if (const auto* at = reader.find ("at"))
        clip.at = toPosition (*at, reader.path ("at"));

    if (const auto* length = reader.find ("length"))
        clip.length = toLength (*length, reader.path ("length"));

    if (notes != nullptr)
    {
        readNotes (clip, *notes, loop, reader);
    }
    else
    {
        clip.file = base.getChildFile (toText (*file, reader.path ("file")));

        if (loop != nullptr)
            clip.loop = toBool (*loop, reader.path ("loop"));
    }

    reader.finish();
    return clip;
}

//==============================================================================
juce::String controllerName (int number)
{
    return number == ControllerLane::pitchBend ? juce::String ("pitchBend")
         : number == ControllerLane::pressure  ? juce::String ("pressure")
                                               : juce::String (number);
}

ControllerLane toControllerLane (const juce::String& name, const juce::var& value, const juce::String& controllers)
{
    const auto named = name == "pitchBend" || name == "pressure";

    ControllerLane lane;
    lane.number = name == "pitchBend" ? ControllerLane::pitchBend
                : name == "pressure"  ? ControllerLane::pressure
                                      : name.getIntValue();

    if (! named && (name != juce::String (lane.number) || lane.number < 0 || lane.number > 119))
        throw Failure (controllers + " has \"" + name + "\", which is not a controller. It takes \"pitchBend\", \"pressure\","
                                     " or a controller's MIDI number from \"0\" to \"119\", such as \"1\" for the mod wheel");

    lane.points = toPoints<ControllerPoint> (value, controllers + "." + name, [&lane] (const juce::var& point, const juce::String& where)
    {
        return lane.number == ControllerLane::pitchBend ? toNumberWithin (point, -1.0, 1.0, where)
                                                        : static_cast<double> (toWholeNumberWithin (point, 0, 127, where));
    });

    return lane;
}

Track toTrack (const juce::var& value, const juce::String& where, const juce::File& base, int number)
{
    Reader reader (value, where);
    Track track;

    track.name = "Track " + juce::String (number);

    if (const auto* name = reader.find ("name"))
        track.name = toText (*name, reader.path ("name"));

    if (const auto* gain = reader.find ("gain"))
        track.gainDb = toNumber (*gain, reader.path ("gain"));

    if (const auto* pan = reader.find ("pan"))
        track.pan = toNumberWithin (*pan, -1.0, 1.0, reader.path ("pan"));

    if (const auto* mute = reader.find ("mute"))
        track.mute = toBool (*mute, reader.path ("mute"));

    if (const auto* solo = reader.find ("solo"))
        track.solo = toBool (*solo, reader.path ("solo"));

    if (const auto* clips = reader.find ("clips"))
    {
        const auto& list = toList (*clips, reader.path ("clips"));

        for (int i = 0; i < list.size(); ++i)
            track.clips.push_back (toClip (list.getReference (i), indexed (reader.path ("clips"), i), base));
    }

    if (const auto* controllers = reader.find ("controllers"))
        for (const auto& lane : toSettings (*controllers, reader.path ("controllers")))
            track.controllers.push_back (toControllerLane (lane.name.toString(), lane.value, reader.path ("controllers")));

    track.plugins = toPluginSlots (reader, base);

    reader.finish();
    return track;
}

Track toMaster (const juce::var& value, const juce::File& base)
{
    Reader reader (value, "master");
    Track master;

    master.name = "Master";

    if (const auto* gain = reader.find ("gain"))
        master.gainDb = toNumber (*gain, reader.path ("gain"));

    master.plugins = toPluginSlots (reader, base);

    reader.finish();
    return master;
}

} // namespace

//==============================================================================
double Clip::notesEnd() const
{
    double end = 0.0;

    for (const auto& note : notes)
        end = juce::jmax (end, note.at + note.length);

    return end;
}

void Clip::readNotes (const juce::var& list, const juce::String& where)
{
    std::vector<Note> read;

    for (const auto& note : toList (list, where))
    {
        const auto noteWhere = indexed (where, static_cast<int> (read.size()));
        read.push_back (toNote (note, noteWhere));

        if (loop && read.back().at >= loopBeats)
            throw Failure (noteWhere + ".at is " + juce::String (read.back().at) + ", but the clip goes round every "
                           + juce::String (loopBeats) + " beats, so it would never play");
    }

    notes = std::move (read);
}

//==============================================================================
Scenario Scenario::load (const juce::File& file)
{
    if (! file.existsAsFile())
        throw Failure ("No scenario at: " + file.getFullPathName());

    juce::MemoryBlock data;
    if (! file.loadFileAsData (data) || data.getSize() > static_cast<size_t> (std::numeric_limits<int>::max()))
        throw Failure ("Can't read the scenario: " + file.getFullPathName());

    // JUCE strings stop at the first NUL, which could hide a second
    // scenario. Check whole code units so BOM-marked UTF-16 still works.
    const auto wide = data.getSize() >= 2 && (juce::CharPointer_UTF16::isByteOrderMarkBigEndian (data.getData())
                                           || juce::CharPointer_UTF16::isByteOrderMarkLittleEndian (data.getData()));
    const size_t width = wide ? 2 : 1;
    if (data.getSize() % width != 0)
        throw Failure ("The scenario isn't valid JSON: incomplete UTF-16 character in " + file.getFullPathName());

    for (size_t i = 0; i < data.getSize(); i += width)
        if (data[i] == 0 && data[i + width - 1] == 0)
            throw Failure ("The scenario isn't valid JSON: unexpected NUL in " + file.getFullPathName());

    return parse (juce::String::createStringFromData (data.getData(), static_cast<int> (data.getSize())), file.getParentDirectory());
}

Scenario Scenario::parse (const juce::String& json, const juce::File& baseDirectory)
{
    juce::var parsed;

    if (const auto result = juce::JSON::parse (json, parsed); result.failed())
        throw Failure ("The scenario isn't valid JSON: " + result.getErrorMessage());

    Reader reader (parsed, {});

    // JUCE stops at the first complete object. Reject a second scenario or
    // stray text, skipping braces and escaped quotes inside strings.
    int depth = 0;
    juce::juce_wchar quote = 0;
    for (auto cursor = json.getCharPointer(); ! cursor.isEmpty();)
    {
        const auto c = cursor.getAndAdvance();
        if (quote != 0)
        {
            if (c == '\\' && ! cursor.isEmpty())
                ++cursor;
            else if (c == quote)
                quote = 0;
        }
        else if (c == '"' || c == '\'')
            quote = c;
        else if (c == '{')
            ++depth;
        else if (c == '}' && --depth == 0 && ! cursor.findEndOfWhitespace().isEmpty())
            throw Failure ("Expected one JSON scenario. Remove the extra text after the closing brace.");
    }

    Scenario scenario;

    scenario.master.name = "Master";

    if (const auto* sampleRate = reader.find ("sampleRate"))
        scenario.sampleRate = toWholeNumberWithin (*sampleRate, 8000, 384000, "sampleRate");

    if (const auto* blockSize = reader.find ("blockSize"))
        scenario.blockSize = toWholeNumberWithin (*blockSize, 1, 8192, "blockSize");

    if (const auto* tempo = reader.find ("tempo"))
        scenario.tempo = toNumberWithin (*tempo, 20.0, 999.0, "tempo");

    if (const auto* signature = reader.find ("timeSignature"))
    {
        const auto& pair = toList (*signature, "timeSignature");

        if (pair.size() != 2)
            throw Failure ("timeSignature must be a pair, written [4, 4]");

        scenario.numerator = toWholeNumberWithin (pair.getReference (0), 1, 64, "timeSignature (the first number)");
        scenario.denominator = toWholeNumberWithin (pair.getReference (1), 1, 64, "timeSignature (the second number)");

        if (! juce::isPowerOfTwo (scenario.denominator))
            throw Failure ("timeSignature (the second number) must be 1, 2, 4, 8, 16, 32 or 64");
    }

    if (const auto* loop = reader.find ("loop"))
    {
        const auto& pair = toList (*loop, "loop");

        if (pair.size() != 2)
            throw Failure ("loop must be a pair of beats, written [start, end]");

        const auto start = toPosition (pair.getReference (0), "loop (the start)");
        const auto end = toPosition (pair.getReference (1), "loop (the end)");

        if (end <= start)
            throw Failure ("loop ends at beat " + juce::String (end) + ", which is not after its start at beat " + juce::String (start));

        scenario.loop = std::pair { start, end };
    }

    if (const auto* render = reader.find ("render"))
    {
        Reader renderReader (*render, "render");

        if (const auto* from = renderReader.find ("from"))
            scenario.renderFrom = toPosition (*from, "render.from");

        if (const auto* beats = renderReader.find ("beats"))
            scenario.renderBeats = toLength (*beats, "render.beats");

        if (const auto* tail = renderReader.find ("tail"))
            scenario.tailSeconds = toNumberWithin (*tail, 0.0, 600.0, "render.tail");

        renderReader.finish();
    }

    if (const auto* tracks = reader.find ("tracks"))
    {
        const auto& list = toList (*tracks, "tracks");

        for (int i = 0; i < list.size(); ++i)
            scenario.tracks.push_back (toTrack (list.getReference (i), indexed ("tracks", i), baseDirectory, i + 1));
    }

    if (const auto* master = reader.find ("master"))
        scenario.master = toMaster (*master, baseDirectory);

    reader.finish();
    scenario.playOrder();  // which checks every sidechain
    return scenario;
}

//==============================================================================
std::optional<size_t> Scenario::trackNamed (const juce::String& name) const
{
    std::optional<size_t> found;

    for (size_t i = 0; i < tracks.size(); ++i)
    {
        if (tracks[i].name != name)
            continue;

        if (found.has_value())
            return std::nullopt;

        found = i;
    }

    return found;
}

std::vector<size_t> Scenario::playOrder() const
{
    const auto settingName = [] (const juce::String& track, size_t slot)
    {
        return track + ".plugins[" + juce::String (static_cast<int> (slot)) + "].sidechain";
    };

    // The track a sidechain names, or a Failure saying what is wrong with the name.
    const auto sourceOf = [this] (const PluginSlot& slot, const juce::String& setting)
    {
        if (const auto found = trackNamed (slot.sidechain))
            return *found;

        const auto sameName = std::count_if (tracks.begin(), tracks.end(), [&] (const Track& track) { return track.name == slot.sidechain; });

        if (sameName > 1)
            throw Failure (setting + " is \"" + slot.sidechain + "\", but " + juce::String (static_cast<int> (sameName))
                           + " tracks are called that. Give them different names, so the sidechain can say which it means");

        juce::StringArray names;

        for (const auto& track : tracks)
            names.add (track.name);

        throw Failure (setting + " is \"" + slot.sidechain + "\", but no track is called that. "
                       + (slot.sidechain.equalsIgnoreCase ("master") ? juce::String ("The master can't feed a sidechain: every track plays before it. ")
                                                                    : juce::String())
                       + (names.isEmpty() ? juce::String ("The scenario has no tracks")
                                          : "The tracks are: " + names.joinIntoString (", ")));
    };

    // For each track, the tracks that feed it, and the first setting that names each.
    struct Feed
    {
        size_t source;
        juce::String setting;
    };

    std::vector<std::vector<Feed>> feeds (tracks.size());

    for (size_t i = 0; i < tracks.size(); ++i)
    {
        for (size_t slot = 0; slot < tracks[i].plugins.size(); ++slot)
        {
            const auto& plugin = tracks[i].plugins[slot];

            if (plugin.sidechain.isEmpty())
                continue;

            const auto setting = settingName ("tracks[" + juce::String (static_cast<int> (i)) + "]", slot);
            const auto source = sourceOf (plugin, setting);

            if (source == i)
                throw Failure (setting + " is \"" + plugin.sidechain + "\", the track the plugin is on. A plugin can't be fed from its own track");

            feeds[i].push_back ({ source, setting });
        }
    }

    for (size_t slot = 0; slot < master.plugins.size(); ++slot)
        if (master.plugins[slot].sidechain.isNotEmpty())
            sourceOf (master.plugins[slot], settingName ("master", slot));

    // Each time round, the first track not yet placed whose feeds all are.
    std::vector<size_t> order;
    std::vector<bool> placed (tracks.size(), false);

    while (order.size() < tracks.size())
    {
        const auto before = order.size();

        for (size_t i = 0; i < tracks.size() && order.size() == before; ++i)
        {
            if (placed[i] || std::any_of (feeds[i].begin(), feeds[i].end(), [&] (const Feed& feed) { return ! placed[feed.source]; }))
                continue;

            placed[i] = true;
            order.push_back (i);
        }

        if (order.size() > before)
            continue;

        // Nothing could be placed: what is left feeds itself in a circle.
        // Walk back along the feeds from a track until one comes up twice.
        std::vector<size_t> walk;
        juce::StringArray settings;
        auto at = static_cast<size_t> (std::find (placed.begin(), placed.end(), false) - placed.begin());

        while (std::find (walk.begin(), walk.end(), at) == walk.end())
        {
            const auto& feed = *std::find_if (feeds[at].begin(), feeds[at].end(), [&] (const Feed& f) { return ! placed[f.source]; });

            walk.push_back (at);
            settings.add (feed.setting);
            at = feed.source;
        }

        // The loop starts where the walk first met the track it ended on.
        const auto loopStart = std::find (walk.begin(), walk.end(), at);
        juce::StringArray steps;

        for (auto step = loopStart; step != walk.end(); ++step)
            steps.add (tracks[*step].name + " is fed from " + tracks[std::next (step) != walk.end() ? *std::next (step) : at].name);

        throw Failure (settings[static_cast<int> (loopStart - walk.begin())] + " makes a loop of tracks feeding each other: " + steps.joinIntoString (", and ")
                       + ". A track has to play before the ones it feeds, so one of these sidechains has to go");
    }

    return order;
}

//==============================================================================
namespace
{

/** How a file is named in a scenario kept in `base`. */
juce::String pathFor (const juce::File& file, const juce::File& base)
{
    if (file.isAChildOf (base))
        return file.getRelativePathFrom (base);

    const auto home = juce::File::getSpecialLocation (juce::File::userHomeDirectory);

    if (file.isAChildOf (home))
        return "~/" + file.getRelativePathFrom (home);

    return file.getFullPathName();
}

juce::var toVar (const ParamValue& value)
{
    if (! value.normalised.has_value())
        return value.text;

    // To seven places: all a float holds, without the noise past it.
    return std::round (static_cast<double> (*value.normalised) * 1.0e7) / 1.0e7;
}

juce::var pair (const juce::var& first, const juce::var& second)
{
    return juce::Array<juce::var> { first, second };
}

juce::var toVar (const Note& note)
{
    const Note defaults;
    auto* object = new juce::DynamicObject();
    object->setProperty ("note", noteName (note.number));

    if (! juce::exactlyEqual (note.at, defaults.at))
        object->setProperty ("at", note.at);

    if (! juce::exactlyEqual (note.length, defaults.length))
        object->setProperty ("length", note.length);

    if (note.velocity != defaults.velocity)
        object->setProperty ("velocity", note.velocity);

    return object;
}

juce::var toVar (const Clip& clip, const juce::File& base)
{
    auto* object = new juce::DynamicObject();

    if (! clip.hasNotes())
        object->setProperty ("file", pathFor (clip.file, base));

    if (! juce::exactlyEqual (clip.at, 0.0))
        object->setProperty ("at", clip.at);

    if (clip.length.has_value())
        object->setProperty ("length", *clip.length);

    if (clip.loop)
        object->setProperty ("loop", clip.hasNotes() ? juce::var (clip.loopBeats) : juce::var (true));

    if (clip.hasNotes())
    {
        juce::Array<juce::var> notes;

        for (const auto& note : clip.notes)
            notes.add (toVar (note));

        object->setProperty ("notes", notes);
    }

    return object;
}

juce::var toVar (const std::vector<ControllerLane>& controllers)
{
    auto* object = new juce::DynamicObject();

    for (const auto& lane : controllers)
    {
        juce::Array<juce::var> points;

        for (const auto& point : lane.points)
            points.add (pair (point.beat, point.value));

        object->setProperty (controllerName (lane.number), points);
    }

    return object;
}

juce::var toVar (const std::vector<PluginSlot>& slots, const juce::File& base)
{
    juce::Array<juce::var> list;

    for (const auto& slot : slots)
    {
        auto* object = new juce::DynamicObject();
        object->setProperty ("path", pathFor (slot.path, base));

        if (slot.bypass)
            object->setProperty ("bypass", true);

        if (slot.state != juce::File())
            object->setProperty ("state", pathFor (slot.state, base));

        if (! slot.params.empty())
        {
            auto* params = new juce::DynamicObject();

            for (const auto& [name, value] : slot.params)
                params->setProperty (name, toVar (value));

            object->setProperty ("params", params);
        }

        if (! slot.automation.empty())
        {
            auto* automation = new juce::DynamicObject();

            for (const auto& lane : slot.automation)
            {
                juce::Array<juce::var> points;

                for (const auto& point : lane.points)
                    points.add (pair (point.beat, toVar (point.value)));

                automation->setProperty (lane.param, points);
            }

            object->setProperty ("automation", automation);
        }

        if (slot.sidechain.isNotEmpty())
            object->setProperty ("sidechain", slot.sidechain);

        list.add (object);
    }

    return list;
}

} // namespace

juce::String Scenario::toJson (const juce::File& baseDirectory) const
{
    const Scenario defaults;
    auto* root = new juce::DynamicObject();
    const juce::var scenario (root);

    if (! juce::exactlyEqual (sampleRate, defaults.sampleRate))
        root->setProperty ("sampleRate", sampleRate);

    if (blockSize != defaults.blockSize)
        root->setProperty ("blockSize", blockSize);

    root->setProperty ("tempo", tempo);

    if (numerator != defaults.numerator || denominator != defaults.denominator)
        root->setProperty ("timeSignature", pair (numerator, denominator));

    if (loop.has_value())
        root->setProperty ("loop", pair (loop->first, loop->second));

    if (! juce::exactlyEqual (renderFrom, 0.0) || renderBeats.has_value() || ! juce::exactlyEqual (tailSeconds, 0.0))
    {
        auto* render = new juce::DynamicObject();

        if (! juce::exactlyEqual (renderFrom, 0.0))
            render->setProperty ("from", renderFrom);

        if (renderBeats.has_value())
            render->setProperty ("beats", *renderBeats);

        if (! juce::exactlyEqual (tailSeconds, 0.0))
            render->setProperty ("tail", tailSeconds);

        root->setProperty ("render", render);
    }

    juce::Array<juce::var> trackList;

    for (const auto& track : tracks)
    {
        auto* object = new juce::DynamicObject();
        object->setProperty ("name", track.name);

        if (! juce::exactlyEqual (track.gainDb, 0.0))
            object->setProperty ("gain", track.gainDb);

        if (track.mute)
            object->setProperty ("mute", true);

        if (track.solo)
            object->setProperty ("solo", true);

        if (! juce::exactlyEqual (track.pan, 0.0))
            object->setProperty ("pan", track.pan);

        juce::Array<juce::var> clipList;

        for (const auto& clip : track.clips)
            if (! clip.hasNotes() || ! clip.notes.empty())
                clipList.add (toVar (clip, baseDirectory));

        if (! clipList.isEmpty())
            object->setProperty ("clips", clipList);

        if (! track.controllers.empty())
            object->setProperty ("controllers", toVar (track.controllers));

        if (! track.plugins.empty())
            object->setProperty ("plugins", toVar (track.plugins, baseDirectory));

        trackList.add (object);
    }

    root->setProperty ("tracks", trackList);

    if (! juce::exactlyEqual (master.gainDb, 0.0) || ! master.plugins.empty())
    {
        auto* object = new juce::DynamicObject();

        if (! juce::exactlyEqual (master.gainDb, 0.0))
            object->setProperty ("gain", master.gainDb);

        if (! master.plugins.empty())
            object->setProperty ("plugins", toVar (master.plugins, baseDirectory));

        root->setProperty ("master", object);
    }

    return juce::JSON::toString (scenario, juce::JSON::FormatOptions{}.withMaxDecimalPlaces (9)) + "\n";
}

} // namespace dawbox
