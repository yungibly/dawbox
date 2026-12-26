#include "AudioFile.h"

#include "Scenario.h"

#include <cmath>
#include <limits>
#include <vector>

namespace dawbox
{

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

    if (reader->sampleRate < 1.0)
        throw Failure ("Invalid sample rate: " + file.getFullPathName());

    // JUCE fills the second side of a stereo buffer from a mono input. Read
    // straight into the final buffer at the session rate, even for wide files
    // whose channels beyond the first two would otherwise be discarded.
    constexpr auto limit = std::numeric_limits<int>::max() / 8;
    const auto ratio = reader->sampleRate / sessionRate;
    const auto converted = static_cast<double> (reader->lengthInSamples) / ratio;

    if (! std::isfinite (converted) || converted < 0.5)
        throw Failure ("Can't convert this file to the session sample rate: " + file.getFullPathName());

    if (reader->lengthInSamples > limit || converted > limit)
        throw Failure ("This audio file is too long for dawbox to hold in memory: " + file.getFullPathName());

    const auto numSamples = static_cast<int> (reader->lengthInSamples);
    const auto resampling = std::abs (reader->sampleRate - sessionRate) > 1.0e-6;
    juce::AudioBuffer<float> original (resampling && reader->numChannels == 1 ? 1 : 2, numSamples);

    if (! reader->read (&original, 0, numSamples, 0, true, true))
        throw Failure ("Failed reading: " + file.getFullPathName());

    if (! resampling)
        return original;

    // The interpolator answers late. Ask for that much more, feeding zeroes
    // past the end of the input, and drop the late start.
    const auto length = static_cast<int> (std::llround (converted));
    const auto latency = static_cast<int> (std::lround (juce::WindowedSincInterpolator::getBaseLatency() / ratio));
    juce::AudioBuffer<float> stereo (2, length);
    std::vector<float> samples (static_cast<size_t> (length + latency));

    for (int side = 0; side < original.getNumChannels(); ++side)
    {
        juce::WindowedSincInterpolator interpolator;
        interpolator.process (ratio, original.getReadPointer (side), samples.data(), length + latency, numSamples, 0);
        stereo.copyFrom (side, 0, samples.data() + latency, length);
    }

    if (original.getNumChannels() == 1)
        stereo.copyFrom (1, 0, stereo, 0, 0, length);

    warnings.add (file.getFileName() + " is " + juce::String (reader->sampleRate) + " Hz and was converted to "
                  + juce::String (sessionRate) + " Hz, the rate this session runs at.");

    return stereo;
}

//==============================================================================
WavWriter::WavWriter (const juce::File& output, double sampleRate, int channels)
    : temporary (output, juce::TemporaryFile::useHiddenFile)
{
    if (output.isDirectory() || ! output.getParentDirectory().createDirectory())
        throw Failure ("Can't write to: " + output.getFullPathName());

    auto file = temporary.getFile().createOutputStream (65536);

    if (file == nullptr)
        throw Failure ("Can't write to: " + output.getFullPathName());

    stream = file.get();
    std::unique_ptr<juce::OutputStream> destination = std::move (file);
    writer = juce::WavAudioFormat{}.createWriterFor (destination,
                                                     juce::AudioFormatWriterOptions{}
                                                         .withSampleRate (sampleRate)
                                                         .withNumChannels (channels)
                                                         .withBitsPerSample (32)
                                                         .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));

    if (writer == nullptr)
        throw Failure ("Can't create the WAV: " + output.getFullPathName());
}

void WavWriter::write (const juce::AudioBuffer<float>& block)
{
    if (writer == nullptr || ! writer->writeFromAudioSampleBuffer (block, 0, block.getNumSamples()))
        throw Failure ("Failed writing: " + temporary.getTargetFile().getFullPathName());
}

void WavWriter::finish()
{
    if (writer == nullptr || ! writer->flush() || stream->getStatus().failed())
        throw Failure ("Failed writing: " + temporary.getTargetFile().getFullPathName());

    writer.reset();

    if (! temporary.overwriteTargetFileWithTemporary())
        throw Failure ("Can't replace: " + temporary.getTargetFile().getFullPathName());
}

void writeWav (const juce::File& file, const juce::AudioBuffer<float>& audio, double sampleRate)
{
    WavWriter writer (file, sampleRate, audio.getNumChannels());
    writer.write (audio);
    writer.finish();
}

} // namespace dawbox
