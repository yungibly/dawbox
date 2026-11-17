#include "Engine.h"

#include <algorithm>
#include <cmath>

namespace dawbox
{

RenderResult render (const Scenario& scenario)
{
    using Position = Session::Position;

    RenderResult result;
    result.sampleRate = scenario.sampleRate;
    result.blockSize = scenario.blockSize;

    AudioCache cache;
    Session session (scenario,
                     { .sampleRate = scenario.sampleRate, .blockSize = scenario.blockSize, .realtime = false, .startBeat = scenario.renderFrom },
                     cache,
                     result.warnings);

    const auto start = session.toSamples (scenario.renderFrom);

    //==========================================================================
    // How long to play.
    Position played = 0;

    if (scenario.renderBeats.has_value())
    {
        played = session.toSamples (scenario.renderFrom + *scenario.renderBeats) - start;
    }
    else
    {
        if (scenario.loop.has_value())
            throw Failure ("render.beats is needed when the scenario has a loop: playback goes round it for ever, so say how long to render");

        const auto lastEnd = session.getLastClipEnd();

        if (! lastEnd.has_value())
            throw Failure ("render.beats is needed: a looped clip with no length plays for ever, so say how long to render");

        if (*lastEnd <= start)
            throw Failure ("render.beats is needed: no clip plays after render.from, so nothing says where the render ends");

        played = *lastEnd - start;
    }

    const auto tail = static_cast<Position> (std::llround (scenario.tailSeconds * scenario.sampleRate));

    if (played <= 0)
        throw Failure ("render.beats is too short to cover a single sample");

    if (played + tail > static_cast<Position> (scenario.sampleRate * 3600.0))
        throw Failure ("This render would be over an hour long, which is more than dawbox holds in memory. Shorten render.beats or render.tail");

    // A plugin that reports latency hands its sound back that many samples
    // late. The session lines the tracks up with each other; what is left is
    // cut from the start of the result here.
    const auto latency = session.getLatency();

    result.playedSamples = static_cast<int> (played);
    result.tailSamples = static_cast<int> (tail);
    result.latencySamples = latency;
    result.audio.setSize (2, static_cast<int> (played + tail));
    result.audio.clear();

    //==========================================================================
    // Play. The transport runs for `played` samples, going round the loop if
    // there is one, then stops while the tail rings out. After that the session
    // keeps going just long enough for the last delayed samples to arrive.
    juce::AudioBuffer<float> block (2, scenario.blockSize);
    const auto total = played + tail + latency;

    for (Position done = 0; done < total;)
    {
        const auto playing = done < played;
        session.setPlaying (playing);

        const auto wanted = static_cast<int> (std::min<Position> (scenario.blockSize, (playing ? played : total) - done));
        const auto numSamples = session.process (block, 0, wanted);

        // What comes out now belongs `latency` samples earlier in the result.
        const auto destination = done - latency;
        const auto skipped = static_cast<int> (std::clamp<Position> (-destination, 0, numSamples));

        for (int channel = 0; channel < 2 && skipped < numSamples; ++channel)
            result.audio.copyFrom (channel, static_cast<int> (destination + skipped), block, channel, skipped, numSamples - skipped);

        done += numSamples;
    }

    result.plugins = session.getPluginReports();
    result.warnings.addArray (session.getLatencyChanges());

    return result;
}

} // namespace dawbox
