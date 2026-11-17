#include "AudioFile.h"

#include "Scenario.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>
#include <limits>
#include <vector>

namespace dawbox
{

namespace
{

/** Converts one channel to another sample rate, keeping every sound at the
    same moment in time. */
std::vector<float> resample (const float* input, int numInput, double fromRate, double toRate)
{
    const auto ratio = fromRate / toRate;  // input samples per output sample
    const auto numOutput = static_cast<int> (std::llround (numInput / ratio));

    // The interpolator answers late by a fixed amount. Ask for that much more
    // than is wanted, then throw the late start away.
    const auto latency = static_cast<int> (std::lround (juce::WindowedSincInterpolator::getBaseLatency() / ratio));
    const auto numProduced = numOutput + latency;

    // It reads past the end of the file to finish the last samples: give it silence.
    const auto numNeeded = static_cast<size_t> (std::ceil (numProduced * ratio)) + 16;
    std::vector<float> padded (std::max (numNeeded, static_cast<size_t> (numInput)), 0.0f);
    std::copy (input, input + numInput, padded.begin());

    std::vector<float> produced (static_cast<size_t> (numProduced), 0.0f);
    juce::WindowedSincInterpolator interpolator;
    interpolator.process (ratio, padded.data(), produced.data(), numProduced);

    return { produced.begin() + latency, produced.end() };
}

} // namespace

//==============================================================================
juce::AudioBuffer<float> readAudioForSession (const juce::File& file, double sessionRate, juce::StringArray& warnings)
{
    if (! file.existsAsFile())
        throw Failure ("No audio file at: " + file.getFullPathName());

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();

    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));

    if (reader == nullptr)
        throw Failure ("Can't read this as audio: " + file.getFullPathName());

    if (reader->lengthInSamples <= 0 || reader->numChannels == 0)
        throw Failure ("This audio file is empty: " + file.getFullPathName());

    // Whole files are held in memory. Half an hour at 192 kHz still fits; a
    // file past the limit is not a test loop.
    if (reader->lengthInSamples > std::numeric_limits<int>::max() / 8)
        throw Failure ("This audio file is too long for dawbox to hold in memory: " + file.getFullPathName());

    const auto numSamples = static_cast<int> (reader->lengthInSamples);
    const auto numChannels = static_cast<int> (reader->numChannels);

    juce::AudioBuffer<float> original (numChannels, numSamples);
    reader->read (&original, 0, numSamples, 0, true, true);

    const auto needsResampling = std::abs (reader->sampleRate - sessionRate) > 1.0e-6;
    const auto numSessionSamples = needsResampling ? static_cast<int> (std::llround (numSamples * sessionRate / reader->sampleRate))
                                                   : numSamples;

    juce::AudioBuffer<float> stereo (2, numSessionSamples);

    for (int side = 0; side < 2; ++side)
    {
        const auto source = juce::jmin (side, numChannels - 1);

        if (needsResampling)
        {
            const auto converted = resample (original.getReadPointer (source), numSamples, reader->sampleRate, sessionRate);
            stereo.copyFrom (side, 0, converted.data(), numSessionSamples);
        }
        else
        {
            stereo.copyFrom (side, 0, original, source, 0, numSamples);
        }
    }

    if (needsResampling)
        warnings.add (file.getFileName() + " is " + juce::String (reader->sampleRate) + " Hz and was converted to "
                      + juce::String (sessionRate) + " Hz, the rate this session runs at.");

    return stereo;
}

void writeWav (const juce::File& file, const juce::AudioBuffer<float>& audio, double sampleRate)
{
    if (! file.getParentDirectory().createDirectory())
        throw Failure ("Can't create the folder for: " + file.getFullPathName());

    file.deleteFile();

    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();

    if (stream == nullptr)
        throw Failure ("Can't write to: " + file.getFullPathName());

    juce::WavAudioFormat wav;
    const auto writer = wav.createWriterFor (stream,
                                             juce::AudioFormatWriterOptions{}
                                                 .withSampleRate (sampleRate)
                                                 .withNumChannels (audio.getNumChannels())
                                                 .withBitsPerSample (32)
                                                 .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));

    if (writer == nullptr || ! writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples()))
        throw Failure ("Failed writing: " + file.getFullPathName());
}

} // namespace dawbox
