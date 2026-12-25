#pragma once

#include "Scenario.h"
#include "Session.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <functional>
#include <vector>

namespace dawbox
{

struct RenderInfo
{
    double sampleRate = 48000.0;
    int blockSize = 512;
    int playedSamples = 0;   // with the transport running
    int tailSamples = 0;     // after it stopped
    int latencySamples = 0;  // how much the plugins delay the sound in all, which was compensated

    int samples() const { return playedSamples + tailSamples; }

    std::vector<PluginReport> plugins;
    juce::StringArray warnings;
};

/** Loads the whole session and checks its render settings. An empty sink stops
    there. Otherwise it receives each stereo block in order, already trimmed
    for plugin latency. The block is valid only for the duration of the call.
    The output of a long render takes just one block of working memory. */
using RenderSink = std::function<void (const RenderInfo&, int offset, const juce::AudioBuffer<float>&)>;
RenderInfo renderTo (const Scenario& scenario, const RenderSink& sink);

struct RenderResult : RenderInfo
{
    juce::AudioBuffer<float> audio;
};

/** Renders the same way, keeping the master in memory. Throws Failure for
    anything wrong with the scenario or its files. */
RenderResult render (const Scenario& scenario);

} // namespace dawbox
