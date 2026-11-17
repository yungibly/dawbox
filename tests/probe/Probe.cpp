// Probe: a plugin that plays back what its host tells it, so the tests can
// check dawbox from the one place that matters, inside a real VST3.
//
//   left  = the left input, times the Gain parameter, times a number kept in
//           the plugin's saved state (1 unless a state was restored)
//   right = whatever the Report parameter chooses: the right input, or a fact
//           about the transport written into every sample
//
// The Delay parameter holds everything back by that many samples and reports
// it as latency, which a host is expected to compensate for.
//
// It is built twice (PROBE_BUILD 1 and 2) with the same name and plugin ID, to
// test that two builds of one plugin can be loaded side by side.

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <cstring>
#include <vector>

namespace
{

class Probe final : public juce::AudioProcessor
{
public:
    // The order here is the order of the Report parameter's choices.
    enum Report { input, samples, beats, tempo, playing, looping, loopStart, loopEnd, blockSize, gainValue, barStart, build };

    Probe()
        : AudioProcessor (BusesProperties()
                              .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                              .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
    {
        // A range with no steps, so the plugin takes exactly the value the host
        // sends (the shorter constructor would round it to the nearest 0.01).
        addParameter (gain = new juce::AudioParameterFloat (juce::ParameterID { "gain", 1 }, "Gain",
                                                            juce::NormalisableRange<float> (0.0f, 1.0f), 1.0f));

        addParameter (report = new juce::AudioParameterChoice (
                          juce::ParameterID { "report", 1 },
                          "Report",
                          juce::StringArray { "input", "samples", "beats", "tempo", "playing", "looping", "loopStart",
                                              "loopEnd", "blockSize", "gain", "barStart", "build" },
                          input));

        addParameter (delay = new juce::AudioParameterInt (juce::ParameterID { "delay", 1 }, "Delay", 0, 4096, 0));
    }

    //==========================================================================
    void prepareToPlay (double newSampleRate, int) override
    {
        sampleRate = newSampleRate;

        for (auto& line : lines)
            line.assign (static_cast<size_t> (delay->get()), 0.0f);

        index = 0;
        setLatencySamples (delay->get());
    }

    void releaseResources() override {}

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override
    {
        return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
            && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        const auto numSamples = buffer.getNumSamples();
        auto* left = buffer.getWritePointer (0);
        auto* right = buffer.getWritePointer (1);

        juce::AudioPlayHead::PositionInfo position;

        if (const auto* playHead = getPlayHead())
            if (const auto current = playHead->getPosition())
                position = *current;

        const auto level = gain->get() * savedScale;

        for (int n = 0; n < numSamples; ++n)
            left[n] *= level;

        if (const auto chosen = report->getIndex(); chosen != input)
            for (int n = 0; n < numSamples; ++n)
                right[n] = static_cast<float> (valueOf (chosen, position, n, numSamples));

        const auto length = lines[0].size();

        if (length == 0)
            return;

        for (size_t channel = 0; channel < lines.size(); ++channel)
        {
            auto* data = buffer.getWritePointer (static_cast<int> (channel));
            auto i = index;

            for (int n = 0; n < numSamples; ++n)
            {
                std::swap (data[n], lines[channel][i]);
                i = (i + 1) % length;
            }
        }

        index = (index + static_cast<size_t> (numSamples)) % length;
    }

    //==========================================================================
    void getStateInformation (juce::MemoryBlock& destination) override
    {
        destination.append (&savedScale, sizeof (savedScale));
    }

    void setStateInformation (const void* data, int sizeInBytes) override
    {
        if (sizeInBytes >= static_cast<int> (sizeof (savedScale)))
            std::memcpy (&savedScale, data, sizeof (savedScale));
    }

    //==========================================================================
    const juce::String getName() const override { return "Probe"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    bool hasEditor() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }

private:
    double valueOf (int chosen, const juce::AudioPlayHead::PositionInfo& position, int n, int numSamples) const
    {
        const auto isPlaying = position.getIsPlaying();
        const auto bpm = position.getBpm().orFallback (0.0);
        const auto loop = position.getLoopPoints().orFallback (juce::AudioPlayHead::LoopPoints { -1.0, -1.0 });

        switch (chosen)
        {
            // While the transport runs these two count on through the block,
            // so every sample carries its own position.
            case samples:   return static_cast<double> (position.getTimeInSamples().orFallback (-1) + (isPlaying ? n : 0));
            case beats:     return position.getPpqPosition().orFallback (-1.0) + (isPlaying ? n * bpm / (60.0 * sampleRate) : 0.0);
            case tempo:     return bpm;
            case playing:   return isPlaying ? 1.0 : 0.0;
            case looping:   return position.getIsLooping() ? 1.0 : 0.0;
            case loopStart: return loop.ppqStart;
            case loopEnd:   return loop.ppqEnd;
            case blockSize: return numSamples;
            case gainValue: return gain->get();
            case barStart:  return position.getPpqPositionOfLastBarStart().orFallback (-1.0);
            case build:     return PROBE_BUILD;
            default:        return 0.0;
        }
    }

    juce::AudioParameterFloat* gain = nullptr;
    juce::AudioParameterChoice* report = nullptr;
    juce::AudioParameterInt* delay = nullptr;

    float savedScale = 1.0f;
    double sampleRate = 48000.0;
    std::array<std::vector<float>, 2> lines;
    size_t index = 0;
};

} // namespace

// The entry point JUCE's plugin wrappers call to create the plugin.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new Probe();
}
