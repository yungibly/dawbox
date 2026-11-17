#pragma once

#include "Scenario.h"
#include "Session.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <vector>

namespace dawbox
{

struct RenderResult
{
    /** Stereo, starting at render.from, with every plugin's reported latency
        already taken out: a sound sits where it sits in the scenario. */
    juce::AudioBuffer<float> audio;

    double sampleRate = 48000.0;
    int blockSize = 512;
    int playedSamples = 0;   // with the transport running
    int tailSamples = 0;     // after it stopped
    int latencySamples = 0;  // how much the plugins delay the sound in all, which was compensated

    std::vector<PluginReport> plugins;
    juce::StringArray warnings;
};

/** Plays a scenario from start to finish, faster than real time, and returns
    what came out of the master. The same scenario always gives the same audio,
    as long as its plugins do.

    Throws Failure for anything wrong with the scenario or its files. */
RenderResult render (const Scenario& scenario);

} // namespace dawbox
