#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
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

/** Writes a 32-bit float WAV in blocks, so levels over full scale and even
    broken samples arrive exactly as the plugin produced them. The previous
    output is left alone until finish() commits the whole file. */
class WavWriter
{
public:
    WavWriter (const juce::File& output, double sampleRate, int channels);
    void write (const juce::AudioBuffer<float>& block);
    void finish();

private:
    juce::TemporaryFile temporary;
    std::unique_ptr<juce::AudioFormatWriter> writer;
    juce::FileOutputStream* stream = nullptr;  // owned by writer
};

void writeWav (const juce::File& file, const juce::AudioBuffer<float>& audio, double sampleRate);

} // namespace dawbox
