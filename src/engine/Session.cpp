#include "Session.h"

#include "AudioFile.h"
#include "PluginLoader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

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
/** One parameter drawn over time, with its values already in the plugin's 0..1. */
struct Lane
{
    juce::AudioProcessorParameter* parameter = nullptr;
    std::vector<std::pair<double, float>> points;  // beat, value; in beat order

    float valueAt (double beat) const
    {
        if (beat < points.front().first)
            return points.front().second;

        // The last point at or before this beat: with two points on one beat
        // that is the second, so a jump has happened once the beat is reached.
        const auto next = std::upper_bound (points.begin(), points.end(), beat,
                                            [] (double b, const std::pair<double, float>& point) { return b < point.first; });

        if (next == points.end())
            return points.back().second;

        const auto previous = std::prev (next);
        const auto along = (beat - previous->first) / (next->first - previous->first);

        return previous->second + static_cast<float> (along) * (next->second - previous->second);
    }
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

        for (const auto& [name, value] : slot.params)
        {
            auto& parameter = findParameter (*instance, name);
            parameter.setValue (toNormalised (parameter, value));
            report.params.emplace_back (name, displayedValue (parameter));
        }

        for (const auto& drawn : slot.automation)
        {
            Lane lane;
            lane.parameter = &findParameter (*instance, drawn.param);

            for (const auto& point : drawn.points)
                lane.points.emplace_back (point.beat, toNormalised (*lane.parameter, point.value));

            lanes.push_back (std::move (lane));
        }

        // Start automated parameters where their lanes say, before the plugin
        // is prepared, so playback doesn't open with a jump from the default.
        automate (startBeat);

        instance->setPlayHead (&playHead);
        instance->setNonRealtime (! options.realtime);
        instance->setRateAndBufferSizeDetails (options.sampleRate, options.blockSize);
        instance->prepareToPlay (options.sampleRate, options.blockSize);

        report.latencySamples = instance->getLatencySamples();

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

    //==========================================================================
    // The sidechain. The track that feeds it has to arrive lined up with the
    // plugin's own input, and either may be the later one: plugins before this
    // one hold its input back, plugins on the feeding track hold the feed
    // back. Whichever is early waits for the other.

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

    /** Moves every automated parameter to where its lane is at this beat. A
        plugin is told once per block, as it is by most hosts. */
    void automate (double beat)
    {
        for (auto& lane : lanes)
        {
            const auto value = lane.valueAt (beat);

            if (! juce::exactlyEqual (value, lane.parameter->getValue()))
                lane.parameter->setValue (value);
        }
    }

    void process (juce::AudioBuffer<float>& stereo, int numSamples)
    {
        inputDelay.process (stereo, numSamples);
        scratch.clear();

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
        instance->processBlock (block, midi);

        if (numOutputs == 0)
        {
            stereo.clear (0, numSamples);
            return;
        }

        stereo.copyFrom (0, 0, block, 0, 0, numSamples);
        stereo.copyFrom (1, 0, block, numOutputs >= 2 ? 1 : 0, 0, numSamples);
    }

private:
    std::unique_ptr<juce::AudioPluginInstance> instance;
    std::vector<Lane> lanes;
    PluginReport report;
    juce::AudioBuffer<float> scratch;
    juce::MidiBuffer midi;
    int numInputs = 0;
    int numOutputs = 0;

    const juce::AudioBuffer<float>* feed = nullptr;
    int sidechainChannels = 0;
    std::array<int, 2> sidechainAt {};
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

        if (hasSound && ! chain.back()->takesAudio())
            warnings.add (chain.back()->getReport().name + " on " + track.name
                          + " takes no audio in, so what comes before it there is not heard.");

        hasSound = true;
    }

    return chain;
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
    PluginChain plugins;
    Delay alignment;
    Fader fader;

    // What comes out of the track's plugins, before its fader. It is kept for
    // the whole block, because this is what the track sends to a sidechain.
    juce::AudioBuffer<float> sound;
    int latency = 0;  // how late its plugins make it
};

/** Connects the sidechains of a chain to the tracks that feed them, and makes
    each feed and the plugin's own input arrive together. `arriving` is how
    late the sound already is when it reaches the chain. Returns how late it
    is on leaving. */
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

    if (const auto found = entries.find (key); found != entries.end() && found->second.modified == modified)
        return found->second.audio;

    auto audio = std::make_shared<const juce::AudioBuffer<float>> (readAudioForSession (file, sampleRate, warnings));
    entries[key] = { audio, modified };
    return audio;
}

//==============================================================================
struct Session::Impl
{
    Impl (const Scenario& scenario, const SessionOptions& optionsIn)
        : options (optionsIn), timing (optionsIn.sampleRate, scenario.tempo), transport (scenario, timing)
    {
    }

    Fader& faderFor (int track)
    {
        if (track == -1)
            return masterFader;

        if (track < 0 || track >= static_cast<int> (tracks.size()))
            throw Failure ("There is no track " + juce::String (track + 1));

        return tracks[static_cast<size_t> (track)]->fader;
    }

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

        for (const auto& clip : track.clips)
        {
            ClipPlayer clipPlayer;
            clipPlayer.audio = cache.get (clip.file, options.sampleRate, warnings);
            clipPlayer.start = s.timing.toSamples (clip.at);
            clipPlayer.loop = clip.loop;

            if (clip.length.has_value())
                clipPlayer.end = s.timing.toSamples (clip.at + *clip.length);
            else if (! clip.loop)
                clipPlayer.end = clipPlayer.start + clipPlayer.audio->getNumSamples();

            player->clips.push_back (std::move (clipPlayer));
        }

        player->plugins = loadChain (track, "tracks[" + juce::String (static_cast<int> (index)) + "]", ! track.clips.empty(),
                                     options, s.transport, startBeat, warnings);

        const auto [left, right] = levelsFor (track.gainDb, track.pan);
        player->fader.reset (left, right);

        s.tracks.push_back (std::move (player));
    }

    s.master = loadChain (scenario.master, "master", true, options, s.transport, startBeat, warnings);

    const auto masterLevel = levelsFor (scenario.master.gainDb, 0.0).first;
    s.masterFader.reset (masterLevel, masterLevel);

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
        track->alignment.setLength (slowestTrack - track->latency);

    // By the master every track is as late as the slowest, which is at least
    // as late as any track that feeds a sidechain there.
    s.latency = connectSidechains (s.master, scenario.master, scenario, s.tracks, slowestTrack);

    s.trackBuffer.setSize (2, options.blockSize);
    s.mix.setSize (2, options.blockSize);

    setLoop (scenario.loop);
}

Session::~Session() = default;

//==============================================================================
int Session::process (juce::AudioBuffer<float>& output, int startSample, int numSamples)
{
    auto& s = *impl;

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
            for (const auto& clip : track.clips)
                clip.addTo (track.sound, s.position, numSamples);

        runChain (track.plugins, track.sound, numSamples, beat);
    }

    // Then the mix, in the order the tracks are written. A track's sound is
    // left as it is, for a sidechain on the master: what is lined up and
    // faded is a copy.
    for (auto& track : s.tracks)
    {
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

void Session::setGain (int track, double gainDb, double pan)
{
    const auto [left, right] = levelsFor (gainDb, track == -1 ? 0.0 : pan);
    impl->faderFor (track).set (left, right);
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
    Position lastEnd = 0;

    for (const auto& track : impl->tracks)
    {
        for (const auto& clip : track->clips)
        {
            if (clip.end == forever)
                return std::nullopt;

            lastEnd = std::max (lastEnd, clip.end);
        }
    }

    return lastEnd;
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
