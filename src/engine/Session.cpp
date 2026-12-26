#include "Session.h"

#include "AudioFile.h"
#include "PluginLoader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

namespace dawbox
{

namespace
{

using Position = Session::Position;

constexpr auto forever = std::numeric_limits<Position>::max();

//==============================================================================
/** Converts between beats, which scenarios are written in, and samples, which
    everything is played in. Positions are rounded to a whole sample once, here,
    so every part of the engine agrees on where a beat falls. */
struct Timing
{
    Timing (double sampleRateIn, double tempo) : sampleRate (sampleRateIn), samplesPerBeat (sampleRateIn * 60.0 / tempo) {}

    Position toSamples (double beats) const { return std::llround (beats * samplesPerBeat); }
    double toBeats (Position samples) const { return static_cast<double> (samples) / samplesPerBeat; }

    double sampleRate;
    double samplesPerBeat;
};

//==============================================================================
/** What plugins are told about the song: where it is, how fast, whether it is
    running. This is the part of a DAW a bare render tool lacks, and the reason
    a tempo-synced effect only moves properly inside a host like this one. */
class Transport final : public juce::AudioPlayHead
{
public:
    Transport (const Scenario& scenario, const Timing& timingIn)
        : timing (timingIn), tempo (scenario.tempo), numerator (scenario.numerator), denominator (scenario.denominator)
    {
    }

    void moveTo (Position newPosition, bool isPlaying)
    {
        position = newPosition;
        playing = isPlaying;
    }

    void setLoop (std::optional<std::pair<double, double>> beats) { loop = beats; }

    juce::Optional<PositionInfo> getPosition() const override
    {
        const auto beats = timing.toBeats (position);
        const auto beatsPerBar = numerator * 4.0 / denominator;
        const auto bar = std::floor (beats / beatsPerBar);

        PositionInfo info;
        info.setTimeInSamples (position);
        info.setTimeInSeconds (static_cast<double> (position) / timing.sampleRate);
        info.setBpm (tempo);
        info.setTimeSignature (TimeSignature { numerator, denominator });
        info.setPpqPosition (beats);
        info.setPpqPositionOfLastBarStart (bar * beatsPerBar);
        info.setBarCount (static_cast<juce::int64> (bar));
        info.setIsPlaying (playing);
        info.setIsRecording (false);
        info.setIsLooping (loop.has_value());

        if (loop.has_value())
            info.setLoopPoints (LoopPoints { loop->first, loop->second });

        return info;
    }

private:
    const Timing& timing;
    double tempo;
    int numerator;
    int denominator;
    std::optional<std::pair<double, double>> loop;
    Position position = 0;
    bool playing = false;
};

//==============================================================================
/** One audio file placed on the timeline. */
struct ClipPlayer
{
    AudioCache::Audio audio;
    Position start = 0;
    Position end = forever;  // the first sample it no longer plays
    bool loop = false;

    /** Adds the part of the clip that falls inside [from, from + numSamples).
        It works purely from the position asked for, so when the transport
        jumps back to the start of a loop the clip simply follows. */
    void addTo (juce::AudioBuffer<float>& destination, Position from, int numSamples) const
    {
        const auto fileLength = static_cast<Position> (audio->getNumSamples());
        const auto last = std::min (from + numSamples, end);

        for (auto time = std::max (from, start); time < last;)
        {
            auto offset = time - start;

            if (loop)
                offset %= fileLength;
            else if (offset >= fileLength)
                break;

            const auto run = static_cast<int> (std::min (last - time, fileLength - offset));

            for (int channel = 0; channel < 2; ++channel)
                destination.addFrom (channel, static_cast<int> (time - from), *audio, channel, static_cast<int> (offset), run);

            time += run;
        }
    }
};

//==============================================================================
/** Points with straight lines between them, holding before the first and after
    the last. Its places are beats or samples, as its owner likes. */
struct Curve
{
    std::vector<std::pair<double, float>> points;  // place, value; in order of place

    float valueAt (double place) const
    {
        if (place < points.front().first)
            return points.front().second;

        // The last point at or before this place: with two points on one place
        // that is the second, so a jump has happened once the place is reached.
        const auto next = std::upper_bound (points.begin(), points.end(), place,
                                            [] (double p, const std::pair<double, float>& point) { return p < point.first; });

        if (next == points.end())
            return points.back().second;

        const auto previous = std::prev (next);
        const auto along = (place - previous->first) / (next->first - previous->first);

        return previous->second + static_cast<float> (along) * (next->second - previous->second);
    }
};

//==============================================================================
/** Works out, block by block, the MIDI for a track's notes and controllers.
    Everything goes out on channel 1.

    What starts in a block is found from the position alone, as with clips, so
    the transport can go anywhere. What has to be remembered is what the plugin
    was last told: a key that went down has to come up again, wherever the
    transport has gone in the meantime, and whatever has become of its note.

    Threads: play() and stop() are the playing thread's. setNotes() and
    holdKey() may be called from another while they run. The rest is for before
    playback starts. */
class MidiPlayer
{
public:
    MidiPlayer()
    {
        upAt.fill (notHeld);

        // Room enough that the audio thread never has to ask for more.
        events.ensureSize (1 << 16);
        starting.reserve (1 << 10);
    }

    ~MidiPlayer()
    {
        delete arriving.load();
        delete leaving.load();
    }

    MidiPlayer (const MidiPlayer&) = delete;
    MidiPlayer& operator= (const MidiPlayer&) = delete;

    /** Gives it the clips of notes to play, in place of any it had. It takes
        them up at its next block. No lock is shared with the playing thread,
        so a change of notes never costs it a block, and it never has to free
        what it is done with: that is left for the next call here. */
    void setNotes (const std::vector<Clip>& clips, const Timing& timing)
    {
        auto next = std::make_unique<NoteClips>();

        for (const auto& clip : clips)
            if (clip.hasNotes())
                next->clips.push_back ({ clip, endOf (clip, timing) });

        delete arriving.exchange (next.release());  // one that was never taken up
        delete leaving.exchange (nullptr);
    }

    /** The first sample a clip of notes no longer plays. */
    static Position endOf (const Clip& clip, const Timing& timing)
    {
        return clip.length.has_value() ? timing.toSamples (clip.at + *clip.length)
             : clip.loop               ? forever
                                       : timing.toSamples (clip.at + clip.notesEnd());
    }

    /** Holds a key down, until this is called again. Velocity 0 is no key. */
    void holdKey (int number, int velocity) { handAsked.store (velocity > 0 ? number * 128 + velocity : 0); }

    void add (const ControllerLane& drawn, const Timing& timing)
    {
        DrawnController controller;
        controller.number = drawn.number;
        controller.isSwitch = drawn.isSwitch();
        controller.lateBy = controller.isSwitch ? 1 : 0;

        auto& points = controller.curve.points;

        for (const auto& point : drawn.points)
        {
            const auto place = static_cast<double> (timing.toSamples (point.beat) + controller.lateBy);
            const auto value = drawn.number == ControllerLane::pitchBend ? 8192.0 + point.value * (point.value < 0.0 ? 8192.0 : 8191.0)
                                                                         : point.value;

            // A switch stays as it is right up to its next point.
            if (controller.isSwitch && ! points.empty())
                points.emplace_back (place, points.back().second);

            points.emplace_back (place, static_cast<float> (value));
        }

        controllers.push_back (std::move (controller));
    }

    bool hasNothingToPlay() const
    {
        const auto* given = arriving.load();
        return (given == nullptr || given->clips.empty()) && controllers.empty();
    }

    /** The MIDI for the block play() or stop() was last called for. */
    const juce::MidiBuffer& getEvents() const { return events; }

    /** Call for each block the transport runs through. */
    void play (Position from, int numSamples, const Timing& timing)
    {
        const auto to = from + numSamples;
        const auto jumped = from != expected;
        const auto changed = takeUpNotes();

        events.clear();

        // Playback has started, been moved, or gone back round the loop. Keys
        // still down were pressed somewhere else.
        if (jumped)
            letGoOfEveryKey();

        // A note already under way here is played from here. Without this a
        // long one would be silent until playback next came by its start.
        // The same goes for notes that were changed while they played: one
        // that is under way now goes down, and one that is not comes up.
        if (jumped || changed)
        {
            findNotesUnderWay (from, timing);
            letGoOfKeysWithNoNote();
        }

        for (auto& controller : controllers)
            controller.addTo (events, from, to, jumped);

        if (jumped || changed)
            pressKeysUnderWay();

        followHand();
        starting.clear();

        for (const auto& placed : notes->clips)
            forEachNote (placed, from, to, timing, [&] (const Press& press)
            {
                if (press.start >= from && press.start < to)
                    starting.push_back (press);
            });

        // By when they start, and then by the note, so that what a plugin is
        // sent never depends on the order notes are written in.
        std::sort (starting.begin(), starting.end(), [] (const Press& a, const Press& b)
        {
            return std::tie (a.start, a.number, a.velocity) < std::tie (b.start, b.number, b.velocity);
        });

        for (const auto& press : starting)
        {
            // Keys come up before others go down on the same sample. One that
            // is pressed while it is still down comes up first too.
            letGoOfKeysDue (press.start, from);

            if (isHeld (press.number))
                letGo (press.number, press.start - from);

            goDown (press.number, press.velocity, press.end, press.start - from);
        }

        letGoOfKeysDue (to - 1, from);
        expected = to;
    }

    /** Call for each block the transport is stopped in. The first one lets go
        of everything that is down: keys, and pedals, which would hold them.
        What is then still heard is a key held by hand. */
    void stop()
    {
        events.clear();
        takeUpNotes();

        if (expected != nowhere)
        {
            letGoOfEveryKey();

            for (auto& controller : controllers)
                if (controller.isSwitch && controller.lastSent > 0)
                    controller.send (events, 0, 0);

            expected = nowhere;
        }

        followHand();
    }

private:
    static constexpr Position nowhere = -1;
    static constexpr Position notHeld = -1;

    static constexpr int noKey = -1;

    struct NoteClip
    {
        Clip clip;
        Position end = forever;
    };

    /** All the clips of notes there are to play. */
    struct NoteClips
    {
        std::vector<NoteClip> clips;
        std::unique_ptr<NoteClips> older;  // when no longer played: the ones before them, waiting to be freed too
    };

    /** A note as it is played: its key going down, and when that comes up. */
    struct Press
    {
        Position start = nowhere;
        Position end = nowhere;
        int number = 0;
        int velocity = 0;
    };

    struct DrawnController
    {
        int number = 0;
        bool isSwitch = false;
        Curve curve;                  // places in samples, values as MIDI numbers them
        int lastSent = -1;            // before anything is sent, a value there isn't
        Position lookFrom = nowhere;  // where to look first after a jump

        // Pedals are sent one sample late. A VST3 gets its controllers apart
        // from its notes, and JUCE puts them first on any one sample: a pedal
        // going down just as a note ends, or as the loop goes back to its
        // start, would catch that note and hold it. Late, it catches only the
        // notes that start there.
        Position lateBy = 0;

        // How often, in samples, the value is looked at between points. It is
        // counted from the start of the timeline and not of the block, so a
        // slope is sent the same whatever the block size. JUCE hands a VST3 no
        // more than 2048 events at once: at this rate it takes 16 controllers,
        // all moving, to fill the longest block there can be.
        static constexpr Position step = 64;

        void send (juce::MidiBuffer& destination, int value, int offset)
        {
            if (value == lastSent)
                return;

            destination.addEvent (number == ControllerLane::pitchBend ? juce::MidiMessage::pitchWheel (1, value)
                                  : number == ControllerLane::pressure ? juce::MidiMessage::channelPressureChange (1, value)
                                                                       : juce::MidiMessage::controllerEvent (1, number, value),
                                  offset);
            lastSent = value;
        }

        /** The first place at or after `time` to look at the value. */
        Position nextLook (Position time) const
        {
            const auto onStep = (time + step - 1) / step * step;
            const auto point = std::lower_bound (curve.points.begin(), curve.points.end(), static_cast<double> (time),
                                                 [] (const std::pair<double, float>& p, double t) { return p.first < t; });

            return point == curve.points.end() ? onStep : std::min (onStep, static_cast<Position> (point->first));
        }

        void addTo (juce::MidiBuffer& destination, Position from, Position to, bool jumped)
        {
            if (jumped)
                lookFrom = from + lateBy;

            for (auto time = lookFrom >= from ? lookFrom : nextLook (from); time < to; time = nextLook (time + 1))
                send (destination, juce::roundToInt (curve.valueAt (static_cast<double> (time))), static_cast<int> (time - from));
        }
    };

    //==========================================================================
    /** Swaps in the notes setNotes() has left, if there are any, and leaves
        the ones they replace for it to free. */
    bool takeUpNotes()
    {
        if (arriving.load() == nullptr)
            return false;

        auto replaced = std::exchange (notes, std::unique_ptr<NoteClips> (arriving.exchange (nullptr)));

        // Any left there before and not freed yet go along with them. Nobody
        // else ever leaves any, so between these two lines there can be none.
        replaced->older.reset (leaving.exchange (nullptr));
        leaving.store (replaced.release());
        return true;
    }

    /** Calls visit (press) for every note that starts in [from, to), and for
        some that don't: those of the times round a looped clip that come near. */
    template <typename Visit>
    static void forEachNote (const NoteClip& placed, Position from, Position to, const Timing& timing, Visit&& visit)
    {
        const auto& clip = placed.clip;
        double firstPass = 0.0, lastPass = 0.0;

        if (clip.loop)
        {
            // The times round that reach into this stretch, and one more on
            // each side, where rounding to whole samples can move a note over.
            const auto passAt = [&] (Position time) { return std::floor ((timing.toBeats (time) - clip.at) / clip.loopBeats); };
            firstPass = juce::jmax (0.0, passAt (from) - 1.0);
            lastPass = passAt (to) + 1.0;
        }

        for (auto pass = firstPass; pass <= lastPass; ++pass)
        {
            const auto passStart = clip.at + pass * clip.loopBeats;
            const auto passEnd = clip.loop ? timing.toSamples (clip.at + (pass + 1.0) * clip.loopBeats) : forever;

            for (const auto& note : clip.notes)
            {
                const auto start = timing.toSamples (passStart + note.at);

                if (start >= placed.end)
                    continue;

                const auto end = std::min ({ timing.toSamples (passStart + note.at + note.length), passEnd, placed.end });
                visit (Press { start, std::max (end, start + 1), note.number, note.velocity });
            }
        }
    }

    /** Finds, for each key, the note under way at `time`: started before it,
        and not over by then. When several have started on one key it is the
        last of them, which ended the others. */
    void findNotesUnderWay (Position time, const Timing& timing)
    {
        underWay.fill ({});

        for (const auto& placed : notes->clips)
            forEachNote (placed, time, time, timing, [&] (const Press& press)
            {
                auto& key = underWay[static_cast<size_t> (press.number)];

                if (press.start < time && std::tie (press.start, press.velocity) >= std::tie (key.start, key.velocity))
                    key = press;
            });

        for (auto& key : underWay)
            if (key.end <= time)
                key = {};
    }

    bool isUnderWay (int number) const { return underWay[static_cast<size_t> (number)].start != nowhere; }

    void letGoOfKeysWithNoNote()
    {
        for (int number = 0; number < static_cast<int> (underWay.size()); ++number)
            if (isHeld (number) && ! isUnderWay (number) && number != heldByHand)
                letGo (number, 0);
    }

    /** A key that is down already is not struck again, but comes up when its
        note now ends. If it was held by hand, it is the note's from here on. */
    void pressKeysUnderWay()
    {
        for (const auto& press : underWay)
        {
            if (press.start == nowhere)
                continue;

            if (! isHeld (press.number))
                goDown (press.number, press.velocity, press.end, 0);
            else
                upAt[static_cast<size_t> (press.number)] = press.end;

            if (press.number == heldByHand)
                heldByHand = noKey;
        }
    }

    /** Presses the key holdKey() asks for, and lets go of the one before. A key
        that a note has down is left to the note. */
    void followHand()
    {
        const auto asked = handAsked.load();

        if (asked == handFollowed)
            return;

        handFollowed = asked;

        if (heldByHand != noKey)
            letGo (heldByHand, 0);

        if (asked == 0 || isHeld (asked / 128))
            return;

        goDown (asked / 128, asked % 128, forever, 0);
        heldByHand = asked / 128;
    }

    bool isHeld (int number) const { return upAt[static_cast<size_t> (number)] != notHeld; }

    void goDown (int number, int velocity, Position end, Position offset)
    {
        events.addEvent (juce::MidiMessage::noteOn (1, number, static_cast<juce::uint8> (velocity)), static_cast<int> (offset));
        upAt[static_cast<size_t> (number)] = end;
    }

    void letGo (int number, Position offset)
    {
        events.addEvent (juce::MidiMessage::noteOff (1, number), static_cast<int> (offset));
        upAt[static_cast<size_t> (number)] = notHeld;

        if (number == heldByHand)
            heldByHand = noKey;
    }

    /** Lets go of the keys due to come up at or before `last`. */
    void letGoOfKeysDue (Position last, Position blockStart)
    {
        for (int number = 0; number < static_cast<int> (upAt.size()); ++number)
            if (const auto up = upAt[static_cast<size_t> (number)]; up != notHeld && up <= last)
                letGo (number, up - blockStart);
    }

    void letGoOfEveryKey()
    {
        for (int number = 0; number < static_cast<int> (upAt.size()); ++number)
            if (isHeld (number))
                letGo (number, 0);
    }

    std::unique_ptr<NoteClips> notes = std::make_unique<NoteClips>();
    std::vector<DrawnController> controllers;

    // Notes on their way from setNotes() to the playing thread, and back.
    std::atomic<NoteClips*> arriving { nullptr };
    std::atomic<NoteClips*> leaving { nullptr };

    juce::MidiBuffer events;
    std::vector<Press> starting;
    std::array<Press, 128> underWay;  // for each key, the note found under way
    std::array<Position, 128> upAt;   // for each key, when it comes up
    Position expected = nowhere;      // where the next block starts, if nothing jumps

    // The key held by hand: its number times 128, plus its velocity, or 0.
    std::atomic<int> handAsked { 0 };
    int handFollowed = 0;
    int heldByHand = noKey;  // while no note has taken it over
};

//==============================================================================
/** Holds a track back by a fixed number of samples, so it lines up with a
    track whose plugins take longer to answer. */
class Delay
{
public:
    void setLength (int samples)
    {
        for (auto& line : lines)
            line.assign (static_cast<size_t> (samples), 0.0f);

        index = 0;
    }

    void process (juce::AudioBuffer<float>& audio, int numSamples)
    {
        if (! lines[0].empty())
            process (audio.getWritePointer (0), audio.getWritePointer (1), numSamples);
    }

    /** `right` may be null, for a single channel. */
    void process (float* left, float* right, int numSamples)
    {
        const auto length = lines[0].size();

        if (length == 0)
            return;

        float* const channels[] = { left, right };

        for (size_t channel = 0; channel < lines.size(); ++channel)
        {
            auto* samples = channels[channel];

            if (samples == nullptr)
                continue;

            auto& line = lines[channel];
            auto i = index;

            // Each slot holds the sample from `length` samples ago: take it
            // out and leave the new one in its place.
            for (int n = 0; n < numSamples; ++n)
            {
                std::swap (samples[n], line[i]);
                i = (i + 1) % length;
            }
        }

        index = (index + static_cast<size_t> (numSamples)) % length;
    }

private:
    std::array<std::vector<float>, 2> lines;
    size_t index = 0;
};

/** The same for MIDI: a plugin whose sound arrives late has to get its notes
    just as late. */
class MidiDelay
{
public:
    MidiDelay()
    {
        for (auto* buffer : { &waiting, &stillWaiting })
            buffer->ensureSize (1 << 16);
    }

    void setLength (int samples) { length = samples; }

    /** Takes in what `arrives` in this block and gives back what is `due` in it. */
    void process (const juce::MidiBuffer& arrives, juce::MidiBuffer& due, int numSamples)
    {
        waiting.addEvents (arrives, 0, numSamples, length);

        due.clear();
        due.addEvents (waiting, 0, numSamples, 0);

        stillWaiting.clear();
        stillWaiting.addEvents (waiting, numSamples, -1, -numSamples);
        waiting.swapWith (stillWaiting);
    }

private:
    juce::MidiBuffer waiting, stillWaiting;
    int length = 0;
};

//==============================================================================
/** A gain on each side that can be moved from another thread while audio
    runs. A move is spread across one block, so it never clicks. */
struct Fader
{
    void set (float newLeft, float newRight)
    {
        left.store (newLeft);
        right.store (newRight);
    }

    /** Sets it with nothing to glide from: for before playback starts. */
    void reset (float newLeft, float newRight)
    {
        set (newLeft, newRight);
        lastLeft = newLeft;
        lastRight = newRight;
    }

    /** Adds `source` into `destination` at this fader's level. */
    void addTo (juce::AudioBuffer<float>& destination, const juce::AudioBuffer<float>& source, int numSamples)
    {
        const auto add = [&] (int channel, float& last, float target)
        {
            // Held still it is one exact multiplication, so a track at unity
            // passes its audio through untouched.
            if (juce::exactlyEqual (last, target))
                destination.addFrom (channel, 0, source, channel, 0, numSamples, target);
            else
                destination.addFromWithRamp (channel, 0, source.getReadPointer (channel), numSamples, last, target);

            notePeak (source.getMagnitude (channel, 0, numSamples) * juce::jmax (last, target));
            last = target;
        };

        add (0, lastLeft, left.load());
        add (1, lastRight, right.load());
    }

    /** Applies this fader's level to `audio` in place. */
    void applyTo (juce::AudioBuffer<float>& audio, int numSamples)
    {
        const auto apply = [&] (int channel, float& last, float target)
        {
            if (juce::exactlyEqual (last, target))
                audio.applyGain (channel, 0, numSamples, target);
            else
                audio.applyGainRamp (channel, 0, numSamples, last, target);

            notePeak (audio.getMagnitude (channel, 0, numSamples));
            last = target;
        };

        apply (0, lastLeft, left.load());
        apply (1, lastRight, right.load());
    }

    float takePeak() { return peak.exchange (0.0f); }

private:
    void notePeak (float level)
    {
        if (level > peak.load())
            peak.store (level);
    }

    std::atomic<float> left { 1.0f };
    std::atomic<float> right { 1.0f };
    std::atomic<float> peak { 0.0f };
    float lastLeft = 1.0f;   // where the gain was at the end of the last block
    float lastRight = 1.0f;
};

//==============================================================================
/** One parameter drawn over time. */
struct Lane
{
    juce::AudioProcessorParameter* parameter = nullptr;
    Curve curve;  // places in beats, values already in the plugin's 0..1
};

/** Plain stereo in and out with nothing else connected, but for the sidechain
    input, which is as given. */
juce::AudioProcessor::BusesLayout stereoWith (const juce::AudioPluginInstance& plugin, const juce::AudioChannelSet& sidechain)
{
    const auto sidechainInput = sidechainInputOf (plugin);
    auto layout = plugin.getBusesLayout();

    for (int i = 0; i < layout.inputBuses.size(); ++i)
        layout.inputBuses.getReference (i) = i == sidechainInput ? sidechain
                                           : i == 0              ? juce::AudioChannelSet::stereo()
                                                                 : juce::AudioChannelSet::disabled();

    for (int i = 0; i < layout.outputBuses.size(); ++i)
        layout.outputBuses.getReference (i) = i == 0 ? juce::AudioChannelSet::stereo() : juce::AudioChannelSet::disabled();

    return layout;
}

/** Asks for plain stereo in and out with nothing else connected. A plugin that
    refuses keeps the layout it came with. */
void useStereoIfPossible (juce::AudioPluginInstance& plugin)
{
    plugin.setBusesLayout (stereoWith (plugin, juce::AudioChannelSet::disabled()));
}

/** Switches the plugin's sidechain input on: stereo, or mono for a plugin that
    takes no other. `setting` and `source` are for the message when it can't. */
void connectSidechain (juce::AudioPluginInstance& plugin, const juce::String& setting, const juce::String& source)
{
    const auto sidechainInput = sidechainInputOf (plugin);

    if (! sidechainInput.has_value())
        throw Failure (setting + " is \"" + source + "\", but " + plugin.getName() + " has no sidechain input");

    const auto choices = { juce::AudioChannelSet::stereo(), juce::AudioChannelSet::mono() };

    for (const auto& channels : choices)
        if (plugin.setBusesLayout (stereoWith (plugin, channels)))
            return;

    // A plugin that won't have its main input and output set to stereo keeps
    // them as they came, as it does without a sidechain.
    for (const auto& channels : choices)
    {
        auto layout = plugin.getBusesLayout();
        layout.inputBuses.getReference (*sidechainInput) = channels;

        if (plugin.setBusesLayout (layout))
            return;
    }

    throw Failure (setting + " is \"" + source + "\", but " + plugin.getName()
                   + " would not switch its sidechain input on, as stereo or as mono");
}

juce::String displayedValue (const juce::AudioProcessorParameter& parameter)
{
    return (parameter.getText (parameter.getValue(), 64) + " " + parameter.getLabel()).trim();
}

/** Name and lane, if any, of one resolved control in the scenario. */
struct Control
{
    juce::AudioProcessorParameter* parameter;
    juce::String name, lane;
};

//==============================================================================
/** A loaded plugin sitting on a track, set up the way the scenario asks. */
class HostedPlugin
{
public:
    /** `setting` is how the scenario names this plugin, such as
        tracks[0].plugins[1], for messages about it. */
    HostedPlugin (const PluginSlot& slot, const juce::String& trackName, const juce::String& setting, const SessionOptions& options,
                  juce::AudioPlayHead& playHead, double startBeat, juce::StringArray& warnings)
        : instance (loadPlugin (slot.path, options.sampleRate, options.blockSize, options.loadFromCopies))
    {
        const auto sidechainInput = sidechainInputOf (*instance);
        report.hasSidechainInput = sidechainInput.has_value();
        report.sidechain = slot.sidechain;

        if (slot.sidechain.isEmpty())
            useStereoIfPossible (*instance);
        else
            connectSidechain (*instance, setting + ".sidechain", slot.sidechain);

        // In the order a DAW reopening a session does it: the saved state
        // first, then whatever is set or automated on top of it.
        if (! slot.stateData.isEmpty())
            restoreState (*instance, slot.stateData);
        else if (slot.state != juce::File())
            restoreState (*instance, readStateFile (slot.state));

        report.track = trackName;
        report.name = instance->getName();
        report.version = instance->getPluginDescription().version;
        report.path = slot.path.getFullPathName();
        report.takesMidi = instance->acceptsMidi();

        // Source IDs, VST3 numbers and display names can all address the same
        // knob. One initial setting plus one lane is fine. Two competing
        // settings or two lanes would silently make JSON order significant.
        std::vector<Control> controls;
        const auto resolve = [&] (const juce::String& key, bool automated)
        {
            auto* parameter = &findParameter (*instance, key);
            const auto prior = std::find_if (controls.begin(), controls.end(), [parameter] (const Control& control)
            {
                return control.parameter == parameter;
            });

            if (prior == controls.end())
                controls.push_back ({ parameter, key, automated ? key : juce::String() });
            else if (automated && prior->lane.isEmpty())
                prior->lane = key;
            else
                throw Failure (setting + (automated ? ".automation" : ".params") + " sets the same parameter twice: \""
                               + (automated ? prior->lane : prior->name) + "\" and \"" + key + "\"");

            return parameter;
        };

        // A misspelt choice can be silently translated to the first item by a
        // plugin. Show the actual choice so --fail-on-warning can catch it.
        const auto normalise = [&] (const juce::AudioProcessorParameter& parameter, const ParamValue& value,
                                    const juce::String& key, std::optional<double> beat = std::nullopt)
        {
            const auto amount = toNormalised (parameter, value);
            if (value.text.isNotEmpty() && parameter.isDiscrete() && parameter.getNumSteps() <= 64)
            {
                const auto shown = parameter.getText (amount, 64).trim();
                const auto text = value.text.trim();
                if (! text.equalsIgnoreCase (shown) && ! text.equalsIgnoreCase ((shown + " " + parameter.getLabel()).trim()))
                    warnings.add (setting + (beat ? ".automation." : ".params.") + key
                                  + (beat ? " at beat " + juce::String (*beat) : juce::String())
                                  + ": " + report.name + " interpreted \"" + value.text + "\" as \"" + shown + "\".");
            }

            return amount;
        };

        for (const auto& [name, value] : slot.params)
        {
            auto* parameter = resolve (name, false);
            parameter->setValue (normalise (*parameter, value, name));
        }

        for (const auto& drawn : slot.automation)
        {
            Lane lane;
            lane.parameter = resolve (drawn.param, true);

            for (const auto& point : drawn.points)
                lane.curve.points.emplace_back (point.beat, normalise (*lane.parameter, point.value, drawn.param, point.beat));

            lanes.push_back (std::move (lane));
        }

        // Start automated parameters where their lanes say, before the plugin
        // is prepared, so playback doesn't open with a jump from the default.
        automate (startBeat);

        instance->setPlayHead (&playHead);
        instance->setNonRealtime (! options.realtime);
        instance->setRateAndBufferSizeDetails (options.sampleRate, options.blockSize);
        instance->prepareToPlay (options.sampleRate, options.blockSize);

        for (const auto& control : controls)
        {
            report.params.emplace_back (control.name, displayedValue (*control.parameter));
            if (control.lane.isNotEmpty())
                report.automated.add (control.name);
        }

        report.latencySamples = instance->getLatencySamples();
        realtime = options.realtime;
        setBypass (slot.bypass);
        wasBypassed = slot.bypass;

        if (realtime || slot.bypass)
            dry.setLength (report.latencySamples);

        // An instrument whose only input is a sidechain has nothing for the
        // track's own sound to go into.
        numInputs = sidechainInput == 0 ? 0 : instance->getMainBusNumInputChannels();
        numOutputs = instance->getMainBusNumOutputChannels();
        scratch.setSize (juce::jmax (1, instance->getTotalNumInputChannels(), instance->getTotalNumOutputChannels()),
                         options.blockSize);

        if (numInputs == 1)
            warnings.add (report.name + " on " + trackName + " takes mono only: the track is summed to mono going in.");

        if (numOutputs == 0)
            warnings.add (report.name + " on " + trackName + " has no audio output, so the track is silent after it.");

        if (slot.sidechain.isNotEmpty())
        {
            // Where the sidechain's channels sit among those the plugin is
            // handed: after the main input's, if there is one.
            sidechainChannels = juce::jmin (2, instance->getChannelCountOfBus (true, *sidechainInput));

            for (int channel = 0; channel < sidechainChannels; ++channel)
                sidechainAt[static_cast<size_t> (channel)] = instance->getChannelIndexInProcessBlockBuffer (true, *sidechainInput, channel);

            if (sidechainChannels == 1)
                warnings.add (report.name + " on " + trackName + " has a mono sidechain input: " + slot.sidechain + " is summed to mono going into it.");
        }
    }

    ~HostedPlugin()
    {
        instance->setPlayHead (nullptr);
        instance->releaseResources();
    }

    juce::AudioPluginInstance& getInstance() { return *instance; }
    const PluginReport& getReport() const { return report; }
    int currentLatency() const { return instance->getLatencySamples(); }
    bool takesAudio() const { return numInputs > 0; }
    bool takesMidi() const { return instance->acceptsMidi(); }

    //==========================================================================
    // The sidechain. The track that feeds it has to arrive lined up with the
    // plugin's own input, and either may be the later one: plugins before this
    // one hold its input back, plugins on the feeding track hold the feed
    // back. Whichever is early waits for the other.

    void setBypass (bool on)
    {
        report.bypass = on;
        bypass.store (on);
    }

    /** The sound that feeds the sidechain: the feeding track's, after its
        plugins. It is read each time this plugin plays. */
    void feedFrom (const juce::AudioBuffer<float>& source) { feed = &source; }
    bool isFed() const { return feed != nullptr; }

    void delayFeed (int samples) { feedDelay.setLength (samples); }

    void delayInput (int samples)
    {
        inputDelaySamples = samples;
        inputDelay.setLength (samples);
    }

    /** How late this plugin makes the track: its own latency, and any wait
        put on its input for the sidechain's sake. */
    int totalDelay() const { return inputDelaySamples + report.latencySamples; }

    //==========================================================================
    /** The MIDI the plugin is sent: its track's. It is read each time this
        plugin plays. */
    void playFrom (const juce::MidiBuffer& source)
    {
        incomingMidi = &source;
        report.playsMidi = true;
    }

    /** Holds the MIDI back as long as the plugins before this one hold back
        the sound, and as long as its own input waits. Call after delayInput(). */
    void delayMidi (int samplesBefore) { midiDelay.setLength (samplesBefore + inputDelaySamples); }

    //==========================================================================
    /** Moves every automated parameter to where its lane is at this beat. A
        plugin is told once per block, as it is by most hosts. */
    void automate (double beat)
    {
        for (auto& lane : lanes)
        {
            const auto value = lane.curve.valueAt (beat);

            if (! juce::exactlyEqual (value, lane.parameter->getValue()))
                lane.parameter->setValue (value);
        }
    }

    void process (juce::AudioBuffer<float>& stereo, int numSamples)
    {
        inputDelay.process (stereo, numSamples);
        const auto bypassed = bypass.load();

        // Offline skip the plugin but keep its delay, so the dry reference
        // still lines up exactly with the processed mix.
        if (bypassed && ! realtime)
        {
            dry.process (stereo, numSamples);
            return;
        }

        scratch.clear (0, numSamples);

        if (numInputs == 1)
        {
            scratch.addFrom (0, 0, stereo, 0, 0, numSamples, 0.5f);
            scratch.addFrom (0, 0, stereo, 1, 0, numSamples, 0.5f);
        }
        else if (numInputs >= 2)
        {
            scratch.copyFrom (0, 0, stereo, 0, 0, numSamples);
            scratch.copyFrom (1, 0, stereo, 1, 0, numSamples);
        }

        if (feed != nullptr && sidechainChannels == 1)
        {
            scratch.addFrom (sidechainAt[0], 0, *feed, 0, 0, numSamples, 0.5f);
            scratch.addFrom (sidechainAt[0], 0, *feed, 1, 0, numSamples, 0.5f);
            feedDelay.process (scratch.getWritePointer (sidechainAt[0]), nullptr, numSamples);
        }
        else if (feed != nullptr && sidechainChannels == 2)
        {
            scratch.copyFrom (sidechainAt[0], 0, *feed, 0, 0, numSamples);
            scratch.copyFrom (sidechainAt[1], 0, *feed, 1, 0, numSamples);
            feedDelay.process (scratch.getWritePointer (sidechainAt[0]), scratch.getWritePointer (sidechainAt[1]), numSamples);
        }

        juce::AudioBuffer<float> block (scratch.getArrayOfWritePointers(), scratch.getNumChannels(), numSamples);
        midi.clear();

        if (incomingMidi != nullptr)
            midiDelay.process (*incomingMidi, midi, numSamples);

        instance->processBlock (block, midi);

        // Live, keep tails, held notes and the editor alive. Fade only on
        // transitions, leaving steady-state samples bit-for-bit intact.
        if (realtime)
            dry.process (stereo, numSamples);

        if (bypassed != wasBypassed)
        {
            const auto from = wasBypassed ? 1.0f : 0.0f;
            const auto to = bypassed ? 1.0f : 0.0f;
            stereo.applyGainRamp (0, numSamples, from, to);

            if (numOutputs > 0)
                for (int ch = 0; ch < 2; ++ch)
                    stereo.addFromWithRamp (ch, 0, block.getReadPointer (numOutputs > 1 ? ch : 0), numSamples, to, from);

            wasBypassed = bypassed;
        }
        else if (! bypassed)
        {
            if (numOutputs == 0)
                stereo.clear (0, numSamples);
            else
            {
                stereo.copyFrom (0, 0, block, 0, 0, numSamples);
                stereo.copyFrom (1, 0, block, numOutputs >= 2 ? 1 : 0, 0, numSamples);
            }
        }
    }

private:
    std::unique_ptr<juce::AudioPluginInstance> instance;
    std::vector<Lane> lanes;
    PluginReport report;
    juce::AudioBuffer<float> scratch;
    juce::MidiBuffer midi;
    int numInputs = 0;
    int numOutputs = 0;

    const juce::MidiBuffer* incomingMidi = nullptr;
    MidiDelay midiDelay;

    const juce::AudioBuffer<float>* feed = nullptr;
    int sidechainChannels = 0;
    std::array<int, 2> sidechainAt {};
    Delay dry;
    std::atomic<bool> bypass { false };
    bool wasBypassed = false;
    bool realtime = false;
    Delay feedDelay;
    Delay inputDelay;
    int inputDelaySamples = 0;
};

using PluginChain = std::vector<std::unique_ptr<HostedPlugin>>;

/** `setting` is how the scenario names the track: tracks[0], or master.
    `hasSound` is whether there is any sound for the first plugin to work on. */
PluginChain loadChain (const Track& track, const juce::String& setting, bool hasSound, const SessionOptions& options,
                       juce::AudioPlayHead& playHead, double startBeat, juce::StringArray& warnings)
{
    PluginChain chain;

    for (size_t slot = 0; slot < track.plugins.size(); ++slot)
    {
        chain.push_back (std::make_unique<HostedPlugin> (track.plugins[slot], track.name,
                                                         setting + ".plugins[" + juce::String (static_cast<int> (slot)) + "]",
                                                         options, playHead, startBeat, warnings));

        // A bypassed slot passes on whatever audio was already there.
        if (track.plugins[slot].bypass)
            continue;

        if (hasSound && ! chain.back()->takesAudio())
            warnings.add (chain.back()->getReport().name + " on " + track.name
                          + " takes no audio in, so what comes before it there is not heard.");

        hasSound = true;
    }

    return chain;
}

/** Sends a track's MIDI to the first of its plugins that takes any. `setting`
    is how the scenario names the track. */
void connectMidi (PluginChain& chain, const MidiPlayer& midi, const Track& track, const juce::String& setting)
{
    if (midi.hasNothingToPlay())
        return;

    juce::StringArray names;

    for (auto& plugin : chain)
    {
        if (plugin->takesMidi())
        {
            plugin->playFrom (midi.getEvents());
            return;
        }

        names.add (plugin->getReport().name);
    }

    const auto notes = std::find_if (track.clips.begin(), track.clips.end(), [] (const Clip& clip) { return clip.hasNotes(); });

    throw Failure (setting + (notes != track.clips.end() ? ".clips[" + juce::String (static_cast<int> (notes - track.clips.begin())) + "].notes"
                                                         : juce::String (".controllers"))
                   + " has nothing to play it: "
                   + (names.isEmpty() ? track.name + " has no plugins"
                                      : "no plugin on " + track.name + " takes MIDI. It has: " + names.joinIntoString (", ")));
}

void runChain (PluginChain& chain, juce::AudioBuffer<float>& audio, int numSamples, double beat)
{
    for (auto& plugin : chain)
    {
        plugin->automate (beat);
        plugin->process (audio, numSamples);
    }
}

/** The level on each side for a gain in decibels and a pan from -1 to 1. Pan
    is a balance control: in the centre both sides are untouched, so a track at
    gain 0 and pan 0 passes its audio through exactly. */
std::pair<float, float> levelsFor (double gainDb, double pan)
{
    const auto gain = juce::Decibels::decibelsToGain (static_cast<float> (gainDb));
    const auto balance = static_cast<float> (pan);

    return { gain * juce::jmin (1.0f, 1.0f - balance), gain * juce::jmin (1.0f, 1.0f + balance) };
}

struct TrackPlayer
{
    std::vector<ClipPlayer> clips;
    MidiPlayer midi;
    PluginChain plugins;
    Delay alignment;
    Fader fader;

    // What comes out of the track's plugins, before its fader. It is kept for
    // the whole block, because this is what the track sends to a sidechain.
    juce::AudioBuffer<float> sound;
    int latency = 0;  // how late its plugins make it
    bool needsAlignment = false;
};

/** Connects the sidechains of a chain to the tracks that feed them, and makes
    each feed, the plugin's own input and its MIDI arrive together. `arriving`
    is how late the sound already is when it reaches the chain. Returns how
    late it is on leaving. */
int connectSidechains (PluginChain& chain, const Track& track, const Scenario& scenario,
                       const std::vector<std::unique_ptr<TrackPlayer>>& tracks, int arriving)
{
    auto lateness = arriving;

    for (size_t slot = 0; slot < chain.size(); ++slot)
    {
        auto& plugin = *chain[slot];

        if (const auto& name = track.plugins[slot].sidechain; name.isNotEmpty())
        {
            const auto& source = *tracks[*scenario.trackNamed (name)];
            plugin.feedFrom (source.sound);

            if (source.latency > lateness)
                plugin.delayInput (source.latency - lateness);
            else
                plugin.delayFeed (lateness - source.latency);
        }

        plugin.delayMidi (lateness);
        lateness += plugin.totalDelay();
    }

    return lateness;
}

} // namespace

//==============================================================================
AudioCache::Audio AudioCache::get (const juce::File& file, double sampleRate, juce::StringArray& warnings)
{
    const auto key = file.getFullPathName() + " @ " + juce::String (sampleRate);
    const auto modified = file.getLastModificationTime();

    auto found = entries.find (key);

    if (found == entries.end() || found->second.modified != modified)
    {
        juce::StringArray messages;
        auto audio = std::make_shared<const juce::AudioBuffer<float>> (readAudioForSession (file, sampleRate, messages));
        found = entries.insert_or_assign (key, Entry { std::move (audio), modified, std::move (messages) }).first;
    }

    // Report conversions once per session, even when reusing decoded audio.
    for (const auto& message : found->second.warnings)
        warnings.addIfNotAlreadyThere (message);

    return found->second.audio;
}

//==============================================================================
void AudioCache::releaseUnused()
{
    std::erase_if (entries, [] (const auto& item) { return item.second.audio.use_count() == 1; });
}

struct Session::Impl final : juce::AudioProcessorListener
{
    Impl (const Scenario& scenario, const SessionOptions& optionsIn)
        : options (optionsIn), timing (optionsIn.sampleRate, scenario.tempo), transport (scenario, timing)
    {
    }

    // VST3 sends both editor changes and processor feedback through the same
    // listener. Ignore MIDI controller and meter updates from process(), while
    // still catching a simultaneous edit on the UI thread. Host automation
    // calls setValue directly, without notifying listeners.
    inline static thread_local bool processing = false;
    std::atomic<bool> pluginEdits { false };

    void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override
    {
        if (! processing)
            pluginEdits.store (true);
    }

    void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& change) override
    {
        if (change.nonParameterStateChanged || (change.programChanged && ! processing))
            pluginEdits.store (true);
    }

    TrackPlayer& playerFor (int track)
    {
        if (track < 0 || track >= static_cast<int> (tracks.size()))
            throw Failure ("There is no track " + juce::String (track + 1));

        return *tracks[static_cast<size_t> (track)];
    }

    void updateMix (const Scenario& scenario, bool reset)
    {
        const auto solo = std::any_of (scenario.tracks.begin(), scenario.tracks.end(), [] (const auto& t) { return t.solo; });
        const auto update = [reset] (Fader& fader, const Track& track, bool silent)
        {
            const auto [left, right] = silent ? std::pair { 0.0f, 0.0f } : levelsFor (track.gainDb, track.pan);

            if (reset)
                fader.reset (left, right);
            else
                fader.set (left, right);
        };

        for (size_t i = 0; i < tracks.size(); ++i)
        {
            const auto& track = scenario.tracks[i];
            update (tracks[i]->fader, track, track.mute || (solo && ! track.solo));
        }

        update (masterFader, scenario.master, false);
    }

    Fader& faderFor (int track) { return track == -1 ? masterFader : playerFor (track).fader; }

    template <typename Visit>
    void forEachPlugin (Visit&& visit) const
    {
        for (const auto& track : tracks)
            for (const auto& plugin : track->plugins)
                visit (*plugin);

        for (const auto& plugin : master)
            visit (*plugin);
    }

    // The transport is declared before the plugins, which hold a pointer to it,
    // so that it outlives them.
    SessionOptions options;
    Timing timing;
    Transport transport;
    std::vector<std::unique_ptr<TrackPlayer>> tracks;
    std::vector<size_t> playOrder;  // each track before any it feeds a sidechain on
    PluginChain master;
    Fader masterFader;
    int latency = 0;
    Position lastClipEnd = 0;

    // The transport as the playing thread keeps it.
    Position position = 0;
    bool playing = false;
    Position loopStart = 0;
    Position loopEnd = forever;

    // What other threads have asked for, picked up at the start of a block.
    std::atomic<bool> playRequested { false };
    std::atomic<Position> moveRequested { -1 };
    std::atomic<Position> positionForOthers { 0 };

    juce::AudioBuffer<float> trackBuffer;
    juce::AudioBuffer<float> mix;
};

//==============================================================================
Session::Session (const Scenario& scenario, const SessionOptions& options, AudioCache& cache, juce::StringArray& warnings)
    : impl (std::make_unique<Impl> (scenario, options))
{
    auto& s = *impl;

    // Checks every sidechain's name before anything is loaded.
    s.playOrder = scenario.playOrder();

    s.position = s.timing.toSamples (options.startBeat);
    s.positionForOthers.store (s.position);
    const auto startBeat = s.timing.toBeats (s.position);

    for (size_t index = 0; index < scenario.tracks.size(); ++index)
    {
        const auto& track = scenario.tracks[index];
        auto player = std::make_unique<TrackPlayer>();
        player->sound.setSize (2, options.blockSize);
        player->sound.clear();

        const auto setting = "tracks[" + juce::String (static_cast<int> (index)) + "]";
        auto hasAudio = false;

        for (size_t i = 0; i < track.clips.size(); ++i)
        {
            const auto& clip = track.clips[i];
            Position end = 0;

            if (clip.hasNotes())
            {
                if (clip.loop && s.timing.toSamples (clip.loopBeats) < 1)
                    throw Failure (setting + ".clips[" + juce::String (static_cast<int> (i)) + "].loop is shorter than one sample");

                end = MidiPlayer::endOf (clip, s.timing);
            }
            else
            {
                const auto audio = cache.get (clip.file, options.sampleRate, warnings);
                const auto start = s.timing.toSamples (clip.at);
                end = clip.length.has_value() ? s.timing.toSamples (clip.at + *clip.length) : forever;

                if (end == forever && ! clip.loop)
                    end = start + audio->getNumSamples();

                player->clips.push_back ({ .audio = audio, .start = start, .end = end, .loop = clip.loop });
                hasAudio = true;
            }

            s.lastClipEnd = std::max (s.lastClipEnd, end);
        }

        player->midi.setNotes (track.clips, s.timing);

        for (const auto& controller : track.controllers)
            player->midi.add (controller, s.timing);

        player->plugins = loadChain (track, setting, hasAudio, options, s.transport, startBeat, warnings);
        connectMidi (player->plugins, player->midi, track, setting);

        s.tracks.push_back (std::move (player));
    }

    s.master = loadChain (scenario.master, "master", true, options, s.transport, startBeat, warnings);

    s.updateMix (scenario, true);

    // A plugin that reports latency hands its sound back that many samples
    // late. Work out how late each track is, in the order they play, so a
    // track's lateness is known before anything it feeds is looked at.
    for (const auto index : s.playOrder)
        s.tracks[index]->latency = connectSidechains (s.tracks[index]->plugins, scenario.tracks[index], scenario, s.tracks, 0);

    // Line the tracks up: every other track waits for the slowest one.
    int slowestTrack = 0;

    for (const auto& track : s.tracks)
        slowestTrack = juce::jmax (slowestTrack, track->latency);

    for (auto& track : s.tracks)
    {
        track->needsAlignment = track->latency < slowestTrack;
        track->alignment.setLength (slowestTrack - track->latency);
    }

    // By the master every track is as late as the slowest, which is at least
    // as late as any track that feeds a sidechain there.
    s.latency = connectSidechains (s.master, scenario.master, scenario, s.tracks, slowestTrack);

    s.trackBuffer.setSize (2, options.blockSize);
    s.mix.setSize (2, options.blockSize);

    setLoop (scenario.loop);

    // Wait until all settings are restored and all plugins prepared.
    if (options.realtime)
        s.forEachPlugin ([&] (HostedPlugin& plugin) { plugin.getInstance().addListener (&s); });
}

Session::~Session()
{
    if (impl->options.realtime)
        impl->forEachPlugin ([this] (HostedPlugin& plugin) { plugin.getInstance().removeListener (impl.get()); });
}

//==============================================================================
int Session::process (juce::AudioBuffer<float>& output, int startSample, int numSamples)
{
    auto& s = *impl;
    const juce::ScopedValueSetter<bool> inProcess (Impl::processing, true);

    if (const auto target = s.moveRequested.exchange (-1); target >= 0)
        s.position = target;

    s.playing = s.playRequested.load();

    numSamples = juce::jmin (numSamples, s.options.blockSize);

    // A block never straddles the end of the loop: it ends there, and the next
    // one begins back at the loop's start. Real hosts do the same.
    if (s.playing && s.position < s.loopEnd)
        numSamples = static_cast<int> (std::min<Position> (numSamples, s.loopEnd - s.position));

    s.transport.moveTo (s.position, s.playing);
    const auto beat = s.timing.toBeats (s.position);

    s.mix.clear (0, numSamples);

    // Every track's own sound first, each before any track it feeds.
    for (const auto index : s.playOrder)
    {
        auto& track = *s.tracks[index];
        track.sound.clear (0, numSamples);

        if (s.playing)
        {
            for (const auto& clip : track.clips)
                clip.addTo (track.sound, s.position, numSamples);

            track.midi.play (s.position, numSamples, s.timing);
        }
        else
        {
            track.midi.stop();
        }

        runChain (track.plugins, track.sound, numSamples, beat);
    }

    // Then the mix, in the order the tracks are written. A track's sound is
    // left as it is, for a sidechain on the master: what is lined up and
    // faded is a copy.
    for (auto& track : s.tracks)
    {
        if (! track->needsAlignment)
        {
            track->fader.addTo (s.mix, track->sound, numSamples);
            continue;
        }

        for (int channel = 0; channel < 2; ++channel)
            s.trackBuffer.copyFrom (channel, 0, track->sound, channel, 0, numSamples);

        track->alignment.process (s.trackBuffer, numSamples);
        track->fader.addTo (s.mix, s.trackBuffer, numSamples);
    }

    runChain (s.master, s.mix, numSamples, beat);
    s.masterFader.applyTo (s.mix, numSamples);

    for (int channel = 0; channel < 2; ++channel)
        output.copyFrom (channel, startSample, s.mix, channel, 0, numSamples);

    if (s.playing)
    {
        s.position += numSamples;

        if (s.position == s.loopEnd)
            s.position = s.loopStart;
    }

    s.positionForOthers.store (s.position);
    return numSamples;
}

//==============================================================================
void Session::setPlaying (bool shouldPlay) { impl->playRequested.store (shouldPlay); }
bool Session::isPlaying() const { return impl->playRequested.load(); }

void Session::moveTo (Position position)
{
    impl->moveRequested.store (juce::jmax (Position (0), position));
    impl->positionForOthers.store (juce::jmax (Position (0), position));
}

Session::Position Session::getPosition() const { return impl->positionForOthers.load(); }

bool Session::hasPluginEdits() const { return impl->pluginEdits.load(); }
void Session::clearPluginEdits() { impl->pluginEdits.store (false); }

void Session::setMix (const Scenario& scenario)
{
    impl->updateMix (scenario, false);
}

void Session::setBypass (int track, int slot, bool bypass)
{
    auto& chain = track == -1 ? impl->master : impl->playerFor (track).plugins;
    chain.at (static_cast<size_t> (slot))->setBypass (bypass);
}

AudioCache::Audio Session::getAudio (int track, size_t index) const
{
    return impl->playerFor (track).clips.at (index).audio;
}

void Session::holdKey (int track, int number, int velocity)
{
    impl->playerFor (track).midi.holdKey (number, velocity);
}

void Session::setNotes (int track, const std::vector<Clip>& clips)
{
    impl->playerFor (track).midi.setNotes (clips, impl->timing);
}

float Session::takePeak (int track) { return impl->faderFor (track).takePeak(); }

void Session::setLoop (std::optional<std::pair<double, double>> beats)
{
    auto& s = *impl;

    if (! beats.has_value())
    {
        s.loopStart = 0;
        s.loopEnd = forever;
    }
    else
    {
        const auto start = s.timing.toSamples (beats->first);
        const auto end = s.timing.toSamples (beats->second);

        if (end <= start)
            throw Failure ("The loop is shorter than one sample");

        s.loopStart = start;
        s.loopEnd = end;

        // Moving the loop behind the live playhead would otherwise leave it
        // running past the loop forever. Explicit offline starts stay exact.
        if (s.options.realtime && getPosition() >= end)
            moveTo (start);
    }

    s.transport.setLoop (beats);
}

juce::AudioPluginInstance* Session::getPlugin (int track, int slot)
{
    auto& s = *impl;

    if (track < -1 || track >= static_cast<int> (s.tracks.size()))
        return nullptr;

    auto& chain = track == -1 ? s.master : s.tracks[static_cast<size_t> (track)]->plugins;

    if (slot < 0 || slot >= static_cast<int> (chain.size()))
        return nullptr;

    return &chain[static_cast<size_t> (slot)]->getInstance();
}

//==============================================================================
Session::Position Session::toSamples (double beats) const { return impl->timing.toSamples (beats); }
double Session::toBeats (Position samples) const { return impl->timing.toBeats (samples); }
int Session::getLatency() const { return impl->latency; }

std::optional<Session::Position> Session::getLastClipEnd() const
{
    return impl->lastClipEnd == forever ? std::nullopt : std::optional<Position> (impl->lastClipEnd);
}

std::vector<PluginReport> Session::getPluginReports() const
{
    std::vector<PluginReport> reports;
    impl->forEachPlugin ([&] (const HostedPlugin& plugin) { reports.push_back (plugin.getReport()); });
    return reports;
}

juce::StringArray Session::getLatencyChanges() const
{
    juce::StringArray changes;

    impl->forEachPlugin ([&] (const HostedPlugin& plugin)
    {
        const auto& report = plugin.getReport();

        if (const auto now = plugin.currentLatency(); now != report.latencySamples)
            changes.add (report.name + " on " + report.track + " changed its latency while playing, from "
                         + juce::String (report.latencySamples) + " to " + juce::String (now)
                         + " samples. Tracks are lined up for the first value only.");
    });

    return changes;
}

} // namespace dawbox
