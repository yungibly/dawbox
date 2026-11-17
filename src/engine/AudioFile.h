#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

namespace dawbox
{

/** Reads an audio file ready to be played in a session: always stereo (a mono
    file goes to both sides, anything wider keeps its first two channels) and
    at the session's sample rate.

    A file at another rate is converted, and a line saying so is added to
    `warnings`: the conversion keeps the timing, but it is one more thing
    between the file and the plugin under test. */
juce::AudioBuffer<float> readAudioForSession (const juce::File& file, double sessionRate, juce::StringArray& warnings);

/** Writes a 32-bit float WAV, so levels over full scale and even broken
    samples arrive in the file exactly as the plugin produced them. */
void writeWav (const juce::File& file, const juce::AudioBuffer<float>& audio, double sampleRate);

} // namespace dawbox
