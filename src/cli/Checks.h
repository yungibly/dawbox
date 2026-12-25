#pragma once

#include <engine/Engine.h>

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

namespace dawbox::cli
{

/** Silence is -200 in reports, so the JSON never needs an infinity. Thresholds
    are checked in linear units before rounding anything for display. */
inline double toDb (double amplitude)
{
    return amplitude > 1.0e-10 ? std::round (2000.0 * std::log10 (amplitude)) / 100.0 : -200.0;
}

struct Channel
{
    double peak = 0, sum = 0, squares = 0, tailPeak = 0;
    int peakSample = 0, overFullScale = 0, nanOrInf = 0, firstOver = 0, firstBroken = 0;

    void measure (const float* samples, int offset, int count, int played)
    {
        for (int i = 0; i < count; ++i)
        {
            const auto sample = static_cast<double> (samples[i]);

            if (! std::isfinite (sample))
            {
                if (nanOrInf++ == 0)
                    firstBroken = offset + i;

                continue;
            }

            const auto level = std::abs (sample);
            sum += sample;
            squares += sample * sample;

            if (level > peak)
            {
                peak = level;
                peakSample = offset + i;
            }

            if (offset + i >= played)
                tailPeak = std::max (level, tailPeak);

            if (level > 1.0 && overFullScale++ == 0)
                firstOver = offset + i;
        }
    }

    juce::var report (const RenderInfo& info) const
    {
        auto* stats = new juce::DynamicObject();
        stats->setProperty ("peakDb", toDb (peak));
        stats->setProperty ("peakSample", peakSample);
        stats->setProperty ("rmsDb", toDb (std::sqrt (squares / info.samples())));
        stats->setProperty ("dcOffset", sum / info.samples());
        stats->setProperty ("overFullScale", overFullScale);
        stats->setProperty ("nanOrInf", nanOrInf);

        if (info.tailSamples > 0)
            stats->setProperty ("tailPeakDb", toDb (tailPeak));

        if (overFullScale > 0)
            stats->setProperty ("firstOverFullScale", firstOver);

        if (nanOrInf > 0)
            stats->setProperty ("firstNanOrInf", firstBroken);

        return stats;
    }
};

/** Exact sample comparison by default. Never align, resample, pad or truncate
    to make a reference match. Read only one block of the reference at a time. */
class Reference
{
public:
    Reference (const juce::File& path, std::optional<double> toleranceDb)
        : file (path), tolerance (toleranceDb ? std::pow (10.0, *toleranceDb / 20.0) : 0.0)
    {
        if (auto input = file.createInputStream())
            reader.reset (juce::WavAudioFormat{}.createReaderFor (input.release(), true));

        if (reader == nullptr)
            throw Failure ("Can't read the reference WAV: " + file.getFullPathName());
    }

    void compare (const RenderInfo& info, int offset, const juce::AudioBuffer<float>& block)
    {
        if (offset == 0)
        {
            if (reader->numChannels != 2 || ! juce::exactlyEqual (reader->sampleRate, info.sampleRate)
                || reader->lengthInSamples != info.samples())
                return;

            expected.setSize (2, info.blockSize);
        }

        if (expected.getNumSamples() == 0)
            return;

        const auto count = block.getNumSamples();

        if (! reader->read (&expected, 0, count, offset, true, true))
            throw Failure ("Failed reading the reference WAV: " + file.getFullPathName());

        for (int side = 0; side < 2; ++side)
        {
            const auto* actual = block.getReadPointer (side);
            const auto* target = expected.getReadPointer (side);

            for (int i = 0; i < count; ++i)
            {
                if (! std::isfinite (target[i]))
                    ++brokenReference;

                const auto error = std::abs (static_cast<double> (actual[i]) - target[i]);

                if (std::isfinite (error))
                {
                    peak = std::max (peak, error);
                    squares += error * error;

                    if (error <= tolerance)
                        continue;
                }

                if (mismatches++ == 0 || offset + i < firstMismatch)
                    firstMismatch = offset + i;
            }
        }
    }

    juce::var report (juce::StringArray& failures) const
    {
        auto* result = new juce::DynamicObject();
        result->setProperty ("path", file.getFullPathName());
        result->setProperty ("channels", static_cast<int> (reader->numChannels));
        result->setProperty ("samples", reader->lengthInSamples);
        result->setProperty ("sampleRate", reader->sampleRate);
        result->setProperty ("exact", tolerance == 0.0);

        if (tolerance > 0.0)
            result->setProperty ("toleranceDb", toDb (tolerance));

        if (expected.getNumSamples() == 0)
        {
            failures.add ("The reference must match the render's sample rate, channel count and length");
            return result;
        }

        result->setProperty ("peakErrorDb", toDb (peak));
        result->setProperty ("rmsErrorDb", toDb (std::sqrt (squares / (2.0 * static_cast<double> (reader->lengthInSamples)))));
        result->setProperty ("mismatches", mismatches);
        result->setProperty ("nanOrInf", brokenReference);

        if (brokenReference > 0)
            failures.add ("The reference contains NaN or infinite samples");

        if (mismatches > 0)
        {
            result->setProperty ("firstMismatch", firstMismatch);
            failures.add ("The render differs from the reference at sample " + juce::String (firstMismatch));
        }

        return result;
    }

private:
    juce::File file;
    std::unique_ptr<juce::AudioFormatReader> reader;
    juce::AudioBuffer<float> expected;
    double tolerance, peak = 0, squares = 0;
    juce::int64 mismatches = 0, brokenReference = 0;
    int firstMismatch = 0;
};

struct Checks
{
    std::optional<Reference> reference;
    std::optional<double> minimum, maximum;
    bool failOnWarning = false;

    void parse (const juce::StringArray& args)
    {
        juce::StringArray seen;
        juce::String path;
        std::optional<double> tolerance;

        for (int i = 1; i < args.size(); ++i)
        {
            const auto& option = args[i];

            if (seen.contains (option))
                throw Failure ("Repeated test option: " + option);

            seen.add (option);

            if (option == "--fail-on-warning")
            {
                failOnWarning = true;
                continue;
            }

            if (option != "--reference" && option != "--min-peak-db" && option != "--max-peak-db" && option != "--tolerance-db")
                throw Failure ("Unknown test option: " + option);

            const auto& text = args[++i];

            if (text.isEmpty() || text.startsWith ("--"))
                throw Failure (option + " needs a value");

            if (option == "--reference")
            {
                path = text;
                continue;
            }

            char* end = nullptr;
            const auto db = std::strtod (text.toRawUTF8(), &end);

            if (*end != 0 || ! std::isfinite (db) || db < -200 || db > 200 || ! text.containsOnly ("0123456789+-.eE"))
                throw Failure (option + " needs a number between -200 and 200 dB");

            if (option == "--min-peak-db") minimum = db;
            if (option == "--max-peak-db") maximum = db;
            if (option == "--tolerance-db") tolerance = db;
        }

        if (minimum && maximum && *minimum > *maximum)
            throw Failure ("--min-peak-db cannot exceed --max-peak-db");

        if (path.isNotEmpty())
            reference.emplace (juce::File::getCurrentWorkingDirectory().getChildFile (path), tolerance);
        else if (tolerance)
            throw Failure ("--tolerance-db needs --reference <file.wav>");
    }

    void evaluate (const RenderInfo& info, const std::array<Channel, 2>& levels, juce::DynamicObject& report) const
    {
        juce::StringArray failures;
        const auto peak = std::max (levels[0].peak, levels[1].peak);

        if (levels[0].nanOrInf || levels[1].nanOrInf)
            failures.add ("The render contains NaN or infinite samples");

        if (minimum && peak < std::pow (10.0, *minimum / 20.0))
            failures.add ("Peak below " + juce::String (*minimum) + " dBFS");

        if (maximum && peak > std::pow (10.0, *maximum / 20.0))
            failures.add ("Peak above " + juce::String (*maximum) + " dBFS");

        if (failOnWarning && ! info.warnings.isEmpty())
            failures.add ("The render has warnings");

        if (reference)
            report.setProperty ("reference", reference->report (failures));

        report.setProperty ("failures", failures);
        report.setProperty ("passed", failures.isEmpty());
    }
};

} // namespace dawbox::cli
