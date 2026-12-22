// Tests for the engine, run as `ctest --preset dev`.
//
// Each test renders a small scenario and checks the audio that comes out,
// usually sample by sample. Most of them go through Probe (probe/Probe.cpp), a
// VST3 that writes what its host tells it into its right channel.
//
// Unless a scenario says otherwise it is 48 kHz at 120 bpm, which makes a beat
// exactly 24,000 samples.

#include <engine/AudioFile.h>
#include <engine/Controller.h>
#include <engine/Engine.h>
#include <engine/PluginFolder.h>
#include <engine/PluginLoader.h>

#include <juce_events/juce_events.h>

#include <cmath>
#include <cstdlib>
#include <iostream>

namespace
{

constexpr int beat = 24000;

class EngineTests final : public juce::UnitTest
{
public:
    EngineTests() : juce::UnitTest ("dawbox engine") {}

    //==========================================================================
    void initialise() override
    {
        folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                     .getChildFile ("dawbox-tests-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()));

       #if JUCE_LINUX
        // On Linux the temporary folder is often kept in memory, and is small,
        // and these tests copy whole builds of the probe about. So they work
        // beside the test program, in the build folder.
        folder = juce::File::getSpecialLocation (juce::File::currentExecutableFile).getSiblingFile (folder.getFileName());

        // The copies a Controller loads its plugins from go in there too, to
        // be cleared away with it and not collect in the user's cache.
        setEnvironment ("DAWBOX_LOADED", folder.getChildFile ("loaded").getFullPathName());
       #endif

        folder.createDirectory();

        // One beat of noise, different on each side, so a swapped channel or
        // a one-sample slip can't go unnoticed.
        juce::Random random (1);
        noise.setSize (2, beat);

        for (int channel = 0; channel < 2; ++channel)
            for (int n = 0; n < beat; ++n)
                noise.setSample (channel, n, random.nextFloat() - 0.5f);

        dawbox::writeWav (folder.getChildFile ("noise.wav"), noise, 48000.0);

        juce::AudioBuffer<float> mono (1, 1000);

        for (int n = 0; n < 1000; ++n)
            mono.setSample (0, n, random.nextFloat() - 0.5f);

        dawbox::writeWav (folder.getChildFile ("mono.wav"), mono, 48000.0);

        // A click a tenth of a second into a file at a different sample rate.
        juce::AudioBuffer<float> click (2, 8820);
        click.clear();
        click.setSample (0, 4410, 1.0f);
        click.setSample (1, 4410, 1.0f);
        dawbox::writeWav (folder.getChildFile ("click44.wav"), click, 44100.0);

        // What Probe writes when asked to save, with its hidden scale at a quarter.
        const float quarter = 0.25f;
        folder.getChildFile ("quarter.state").replaceWithData (&quarter, sizeof (quarter));
    }

    void shutdown() override
    {
        folder.deleteRecursively();
    }

    //==========================================================================
    /** Fills in the paths of the three builds of the probe plugin. PROBE has a
        stereo sidechain input, PROBE_B has none, PROBE_C has a mono one.
        PROBE_SYNTH is the instrument. */
    static juce::String withProbes (const juce::String& json)
    {
        return json.replace ("PROBE_SYNTH", DAWBOX_PROBE_SYNTH).replace ("PROBE_B", DAWBOX_PROBE_B).replace ("PROBE_C", DAWBOX_PROBE_C).replace ("PROBE", DAWBOX_PROBE_A);
    }

    /** Renders a scenario written as JSON. */
    dawbox::RenderResult play (const juce::String& json) const
    {
        return dawbox::render (dawbox::Scenario::parse (withProbes (json), folder));
    }

    /** A scenario with the noise on one track, through Probe with these
        parameters. `rest` is added to the scenario as written. */
    dawbox::RenderResult playThroughProbe (const juce::String& params, const juce::String& rest) const
    {
        return play (R"({ "tracks": [ { "clips": [ { "file": "noise.wav", "loop": true } ],
                                      "plugins": [ { "path": "PROBE", "params": { )" + params + R"( } } ] } ], )" + rest + " }");
    }

    /** Checks samples [start, start + count) of one channel against a function
        of the sample's index, reporting only the first that is wrong. */
    template <typename Expected>
    void expectSamples (const juce::AudioBuffer<float>& audio, int channel, int start, int count,
                        Expected&& expected, float tolerance, const juce::String& what)
    {
        if (start + count > audio.getNumSamples())
        {
            expect (false, what + ": the result is only " + juce::String (audio.getNumSamples()) + " samples long");
            return;
        }

        const auto* samples = audio.getReadPointer (channel);

        for (int k = start; k < start + count; ++k)
        {
            const auto wanted = static_cast<float> (expected (k));

            if (! (std::abs (samples[k] - wanted) <= tolerance))
            {
                expect (false, what + ": sample " + juce::String (k) + " is " + juce::String (samples[k], 7)
                                   + ", expected " + juce::String (wanted, 7));
                return;
            }
        }

        expect (true);
    }

    void expectSilence (const juce::AudioBuffer<float>& audio, int start, int count, const juce::String& what)
    {
        for (int channel = 0; channel < 2; ++channel)
            expectSamples (audio, channel, start, count, [] (int) { return 0.0f; }, 0.0f, what);
    }

    /** Checks that the noise file sits at `start` on both sides, scaled. */
    void expectNoise (const juce::AudioBuffer<float>& audio, int start, int count, float leftScale, float rightScale,
                      float tolerance, const juce::String& what)
    {
        expectSamples (audio, 0, start, count, [&] (int k) { return leftScale * noise.getSample (0, (k - start) % beat); }, tolerance, what + " (left)");
        expectSamples (audio, 1, start, count, [&] (int k) { return rightScale * noise.getSample (1, (k - start) % beat); }, tolerance, what + " (right)");
    }

    /** Sets an environment variable, or clears it if the value is empty, and
        returns what it held, to put back afterwards. */
    static juce::String setEnvironment (const char* name, const juce::String& value)
    {
        const auto before = juce::SystemStats::getEnvironmentVariable (name, {});

        if (value.isEmpty())
            ::unsetenv (name);
        else
            ::setenv (name, value.toRawUTF8(), 1);

        return before;
    }

    void expectFailure (const juce::String& json, const juce::String& messageMustContain)
    {
        try
        {
            play (json);
            expect (false, "Expected a failure mentioning \"" + messageMustContain + "\", but the scenario rendered");
        }
        catch (const dawbox::Failure& failure)
        {
            expect (juce::String (failure.what()).containsIgnoreCase (messageMustContain),
                    "Expected a failure mentioning \"" + messageMustContain + "\", got: " + failure.what());
        }
    }

    //==========================================================================
    void runTest() override
    {
        clipsAndMixer();
        transport();
        pluginSettings();
        latency();
        sidechains();
        sidechainMistakes();
        instruments();
        sideBySide();
        files();
        mistakes();
        liveTransport();
        liveMixer();
        liveChanges();
        liveSidechains();
        rebuiltPlugins();
        copiesLoadedFrom();
        savingAndReopening();
        ownPluginFolder();
    }

    //==========================================================================
    void clipsAndMixer()
    {
        beginTest ("A clip plays where it is placed, untouched");
        {
            const auto result = play (R"({ "tracks": [ { "clips": [ { "file": "noise.wav", "at": 1 } ] } ], "render": { "beats": 3 } })");

            expectEquals (result.audio.getNumSamples(), 3 * beat);
            expectSilence (result.audio, 0, beat, "before the clip");
            expectNoise (result.audio, beat, beat, 1.0f, 1.0f, 0.0f, "the clip");
            expectSilence (result.audio, 2 * beat, beat, "after the clip");
        }

        beginTest ("Without a length, the render ends with the last clip");
        {
            const auto result = play (R"({ "tracks": [ { "clips": [ { "file": "noise.wav", "at": 1 } ] } ] })");
            expectEquals (result.audio.getNumSamples(), 2 * beat);
        }

        beginTest ("A looped clip repeats for its length, and no longer");
        {
            const auto result = play (R"({ "tracks": [ { "clips": [ { "file": "noise.wav", "length": 2.5, "loop": true } ] } ], "render": { "beats": 3 } })");

            expectNoise (result.audio, 0, 2 * beat + beat / 2, 1.0f, 1.0f, 0.0f, "the repeats");
            expectSilence (result.audio, 2 * beat + beat / 2, beat / 2, "after the clip's length");
        }

        beginTest ("A length shorter than the file cuts the clip off");
        {
            const auto result = play (R"({ "tracks": [ { "clips": [ { "file": "noise.wav", "length": 0.5 } ] } ], "render": { "beats": 1 } })");

            expectNoise (result.audio, 0, beat / 2, 1.0f, 1.0f, 0.0f, "the kept half");
            expectSilence (result.audio, beat / 2, beat / 2, "the cut half");
        }

        beginTest ("Clips on one track add together");
        {
            const auto result = play (R"({ "tracks": [ { "clips": [ { "file": "noise.wav" }, { "file": "noise.wav" } ] } ] })");
            expectNoise (result.audio, 0, beat, 2.0f, 2.0f, 0.0f, "two copies");
        }

        beginTest ("Gain is in decibels, on tracks and on the master");
        {
            const auto result = play (R"({ "tracks": [ { "gain": -6.0206, "clips": [ { "file": "noise.wav" } ] } ], "master": { "gain": -6.0206 } })");
            expectNoise (result.audio, 0, beat, 0.25f, 0.25f, 1.0e-5f, "a quarter of the level");
        }

        beginTest ("Pan turns one side down and leaves the other alone");
        {
            const auto left = play (R"({ "tracks": [ { "pan": -1, "clips": [ { "file": "noise.wav" } ] } ] })");
            expectNoise (left.audio, 0, beat, 1.0f, 0.0f, 0.0f, "hard left");

            const auto halfRight = play (R"({ "tracks": [ { "pan": 0.5, "clips": [ { "file": "noise.wav" } ] } ] })");
            expectNoise (halfRight.audio, 0, beat, 0.5f, 1.0f, 0.0f, "half right");
        }
    }

    //==========================================================================
    void transport()
    {
        // 90 bpm at 48 kHz: 32,000 samples a beat. Playback starts at beat 2
        // (sample 64,000), runs for 4 beats, then stops for a quarter second.
        const juce::String from2 = R"("tempo": 90, "timeSignature": [3, 4], "render": { "from": 2, "beats": 4, "tail": 0.25 })";
        const int played = 4 * 32000;
        const int tail = 12000;

        beginTest ("Plugins are told the position in samples, and it holds still once playback stops");
        {
            const auto result = playThroughProbe (R"("report": "samples")", from2);

            expectEquals (result.audio.getNumSamples(), played + tail);
            expectEquals (result.playedSamples, played);
            expectEquals (result.tailSamples, tail);
            expectSamples (result.audio, 1, 0, played, [] (int k) { return 64000 + k; }, 0.0f, "while playing");
            expectSamples (result.audio, 1, played, tail, [=] (int) { return 64000 + played; }, 0.0f, "once stopped");
        }

        beginTest ("Plugins are told the position in beats");
        {
            const auto result = playThroughProbe (R"("report": "beats")", from2);
            expectSamples (result.audio, 1, 0, played, [] (int k) { return 2.0 + k / 32000.0; }, 1.0e-4f, "while playing");
        }

        beginTest ("Plugins are told the tempo");
        {
            const auto result = playThroughProbe (R"("report": "tempo")", from2);
            expectSamples (result.audio, 1, 0, played + tail, [] (int) { return 90.0f; }, 0.0f, "throughout");
        }

        beginTest ("Plugins are told whether the transport is running");
        {
            const auto result = playThroughProbe (R"("report": "playing")", from2);

            expectSamples (result.audio, 1, 0, played, [] (int) { return 1.0f; }, 0.0f, "while playing");
            expectSamples (result.audio, 1, played, tail, [] (int) { return 0.0f; }, 0.0f, "once stopped");
        }

        beginTest ("Plugins are told where the current bar began");
        {
            // In 3/4 a bar is 3 beats: beat 2 is in the bar from 0, beat 3.5 in the one from 3.
            const auto result = playThroughProbe (R"("report": "barStart")", from2);

            expectSamples (result.audio, 1, 0, 1, [] (int) { return 0.0f; }, 0.0f, "at beat 2");
            expectSamples (result.audio, 1, 48000, 1, [] (int) { return 3.0f; }, 0.0f, "at beat 3.5");
        }

        beginTest ("Clips stop with the transport, plugins keep running");
        {
            const auto result = playThroughProbe (R"("report": "input")", R"("render": { "beats": 1, "tail": 0.5 })");

            expectNoise (result.audio, 0, beat, 1.0f, 1.0f, 0.0f, "while playing");
            expectSilence (result.audio, beat, 24000, "once stopped");
        }

        // A loop from beat 4 to beat 8, played from the top for 16 beats: 8
        // beats to reach the loop's end, then twice round it. The odd block
        // size makes the end of the loop fall in the middle of a block.
        const juce::String looped = R"("blockSize": 441, "loop": [4, 8], "render": { "beats": 16 })";

        beginTest ("At the end of the loop the position jumps back to its start");
        {
            const auto result = playThroughProbe (R"("report": "samples")", looped);

            expectSamples (result.audio, 1, 0, 8 * beat, [] (int k) { return k; }, 0.0f, "up to the loop's end");
            expectSamples (result.audio, 1, 8 * beat, 8 * beat, [] (int k) { return 4 * beat + (k - 8 * beat) % (4 * beat); }, 0.0f, "round the loop");
        }

        beginTest ("A block ends at the loop's end and the next starts at its beginning");
        {
            const auto result = playThroughProbe (R"("report": "blockSize")", looped);

            // 192,000 samples to the loop's end is 435 full blocks of 441 and 165 over.
            expectSamples (result.audio, 1, 8 * beat - 165, 165, [] (int) { return 165.0f; }, 0.0f, "the short block before the jump");
            expectSamples (result.audio, 1, 8 * beat, 441, [] (int) { return 441.0f; }, 0.0f, "the full block after it");
        }

        beginTest ("Plugins are told about the loop");
        {
            expectSamples (playThroughProbe (R"("report": "looping")", looped).audio, 1, 0, 16 * beat, [] (int) { return 1.0f; }, 0.0f, "looping");
            expectSamples (playThroughProbe (R"("report": "loopStart")", looped).audio, 1, 0, 16 * beat, [] (int) { return 4.0f; }, 0.0f, "loop start");
            expectSamples (playThroughProbe (R"("report": "loopEnd")", looped).audio, 1, 0, 16 * beat, [] (int) { return 8.0f; }, 0.0f, "loop end");
            expectSamples (playThroughProbe (R"("report": "looping")", R"("render": { "beats": 1 })").audio, 1, 0, beat, [] (int) { return 0.0f; }, 0.0f, "no loop");
        }

        beginTest ("Clips follow the transport round the loop");
        {
            const auto result = play (R"({ "loop": [1, 2], "render": { "beats": 4 }, "tracks": [ { "clips": [ { "file": "noise.wav", "at": 1 } ] } ] })");

            expectSilence (result.audio, 0, beat, "before the loop");
            expectNoise (result.audio, beat, 3 * beat, 1.0f, 1.0f, 0.0f, "three times round");
        }

        beginTest ("Playback that starts past the loop carries straight on");
        {
            const auto result = playThroughProbe (R"("report": "samples")", R"("loop": [0, 1], "render": { "from": 2, "beats": 2 })");
            expectSamples (result.audio, 1, 0, 2 * beat, [] (int k) { return 2 * beat + k; }, 0.0f, "no jump");
        }

        beginTest ("The same scenario renders the same audio twice");
        {
            const auto first = playThroughProbe (R"("report": "beats")", looped);
            const auto second = playThroughProbe (R"("report": "beats")", looped);

            for (int channel = 0; channel < 2; ++channel)
                expectSamples (second.audio, channel, 0, 16 * beat, [&] (int k) { return first.audio.getSample (channel, k); }, 0.0f, "second render");
        }
    }

    //==========================================================================
    void pluginSettings()
    {
        const juce::String oneBeat = R"("render": { "beats": 1 })";

        beginTest ("A parameter can be set by the ID in the plugin's source, by its name, or as displayed text");
        {
            expectNoise (playThroughProbe (R"("gain": 0.5)", oneBeat).audio, 0, beat, 0.5f, 1.0f, 0.0f, "by source ID");
            expectNoise (playThroughProbe (R"("Gain": 0.25)", oneBeat).audio, 0, beat, 0.25f, 1.0f, 0.0f, "by name");
            expectNoise (playThroughProbe (R"("gain": "0.125")", oneBeat).audio, 0, beat, 0.125f, 1.0f, 0.0f, "as text");
        }

        beginTest ("The report shows what the plugin made of each setting");
        {
            const auto result = playThroughProbe (R"("report": "tempo", "delay": "100")", oneBeat);

            expectEquals (static_cast<int> (result.plugins.size()), 1);
            expectEquals (result.plugins[0].name, juce::String ("Probe"));
            expectEquals (static_cast<int> (result.plugins[0].params.size()), 2);
            expectEquals (result.plugins[0].params[0].first, juce::String ("report"));
            expectEquals (result.plugins[0].params[0].second, juce::String ("tempo"));
            expectEquals (result.plugins[0].params[1].second, juce::String ("100"));
        }

        beginTest ("Automation moves a parameter in a straight line, once per block");
        {
            // Blocks of 480 samples start on exact fractions of a beat. Over 4
            // beats the gain goes from 0 to 1, so each block hears beat / 4.
            const auto result = play (R"({ "blockSize": 480, "render": { "beats": 4 }, "tracks": [ { "plugins": [ {
                "path": "PROBE", "params": { "report": "gain" }, "automation": { "gain": [[0, 0], [4, 1]] } } ] } ] })");

            expectSamples (result.audio, 1, 0, 4 * beat, [] (int k) { return (k / 480) * 480 / (4.0 * beat); }, 1.0e-6f, "the ramp");
        }

        beginTest ("Two points on one beat make a jump");
        {
            const auto result = play (R"({ "blockSize": 480, "render": { "beats": 4 }, "tracks": [ { "plugins": [ {
                "path": "PROBE", "params": { "report": "gain" }, "automation": { "gain": [[0, 0.2], [2, 0.2], [2, 0.8]] } } ] } ] })");

            expectSamples (result.audio, 1, 0, 2 * beat, [] (int) { return 0.2f; }, 1.0e-6f, "before the jump");
            expectSamples (result.audio, 1, 2 * beat, 2 * beat, [] (int) { return 0.8f; }, 1.0e-6f, "after the jump");
        }

        beginTest ("Automation follows the transport round the loop");
        {
            const auto result = play (R"({ "blockSize": 480, "loop": [0, 2], "render": { "beats": 4 }, "tracks": [ { "plugins": [ {
                "path": "PROBE", "params": { "report": "gain" }, "automation": { "gain": [[0, 0], [2, 1]] } } ] } ] })");

            expectSamples (result.audio, 1, 0, 4 * beat, [] (int k) { return ((k % (2 * beat)) / 480) * 480 / (2.0 * beat); }, 1.0e-6f, "both passes");
        }

        beginTest ("An automated parameter starts where its lane is, not at its default");
        {
            const auto result = play (R"({ "render": { "from": 2, "beats": 1 }, "tracks": [ { "plugins": [ {
                "path": "PROBE", "params": { "report": "gain" }, "automation": { "gain": [[0, 0], [4, 1]] } } ] } ] })");

            expectSamples (result.audio, 1, 0, 1, [] (int) { return 0.5f; }, 1.0e-6f, "the first sample");
        }

        beginTest ("A saved state is handed to the plugin, and parameters apply on top");
        {
            const auto restored = play (R"({ "tracks": [ { "clips": [ { "file": "noise.wav" } ],
                "plugins": [ { "path": "PROBE", "state": "quarter.state" } ] } ] })");
            expectNoise (restored.audio, 0, beat, 0.25f, 1.0f, 0.0f, "state alone");

            const auto both = play (R"({ "tracks": [ { "clips": [ { "file": "noise.wav" } ],
                "plugins": [ { "path": "PROBE", "state": "quarter.state", "params": { "gain": 0.5 } } ] } ] })");
            expectNoise (both.audio, 0, beat, 0.125f, 1.0f, 0.0f, "state and gain");
        }

        beginTest ("Plugins run in order, on tracks and on the master");
        {
            const auto result = play (R"({ "tracks": [ { "clips": [ { "file": "noise.wav" } ],
                "plugins": [ { "path": "PROBE", "params": { "gain": 0.5 } }, { "path": "PROBE", "params": { "gain": 0.5 } } ] } ],
                "master": { "plugins": [ { "path": "PROBE", "params": { "gain": 0.5 } } ] } })");

            expectNoise (result.audio, 0, beat, 0.125f, 1.0f, 0.0f, "three halvings");
        }
    }

    //==========================================================================
    void latency()
    {
        beginTest ("A plugin's latency is taken out, and other tracks wait for it");
        {
            // The same clip on two tracks, one through a plugin that answers
            // 100 samples late. Lined up properly they add to exactly double.
            const auto result = play (R"({ "render": { "beats": 2 }, "tracks": [
                { "clips": [ { "file": "noise.wav", "at": 0.5 } ], "plugins": [ { "path": "PROBE", "params": { "delay": "100" } } ] },
                { "clips": [ { "file": "noise.wav", "at": 0.5 } ] } ] })");

            expectEquals (result.latencySamples, 100);
            expectEquals (result.plugins[0].latencySamples, 100);
            expectEquals (result.audio.getNumSamples(), 2 * beat);
            expectSilence (result.audio, 0, beat / 2, "before the clip");
            expectNoise (result.audio, beat / 2, beat, 2.0f, 2.0f, 0.0f, "both tracks together");
            expectSilence (result.audio, beat / 2 + beat, beat / 2, "after the clip");
        }

        beginTest ("Latency on the master is taken out too, and the end of the sound is not lost");
        {
            const auto result = play (R"({ "tracks": [
                { "clips": [ { "file": "noise.wav" } ], "plugins": [ { "path": "PROBE", "params": { "delay": "100" } } ] },
                { "clips": [ { "file": "noise.wav" } ] } ],
                "master": { "plugins": [ { "path": "PROBE", "params": { "delay": "50" } } ] } })");

            expectEquals (result.latencySamples, 150);
            expectEquals (result.audio.getNumSamples(), beat);
            expectNoise (result.audio, 0, beat, 2.0f, 2.0f, 0.0f, "the whole clip");
        }
    }

    //==========================================================================
    // Sidechains. Kick is the noise for one beat, with its fader all the way
    // down, so it is heard only through the sidechain it feeds. Bass's probe
    // writes one side of what arrives at its sidechain into the right channel.

    static juce::String kickAt (double at, const juce::String& rest = R"("gain": -120)")
    {
        return R"({ "name": "Kick", )" + rest + R"(, "clips": [ { "file": "noise.wav", "at": )" + juce::String (at) + " } ] }";
    }

    static juce::String bassHearing (const juce::String& side, const juce::String& probe = "PROBE")
    {
        return R"({ "name": "Bass", "plugins": [ { "path": ")" + probe + R"(", "sidechain": "Kick", "params": { "report": ")" + side + R"(" } } ] })";
    }

    static juce::String tracks (const juce::String& first, const juce::String& second, const juce::String& rest = R"("render": { "beats": 3 })")
    {
        return "{ " + rest + R"(, "tracks": [ )" + first + ", " + second + " ] }";
    }

    /** Checks that a channel is one beat of one side of the noise, starting at
        `start`, and silent everywhere else. */
    void expectOneBeatOfNoise (const juce::AudioBuffer<float>& audio, int channel, int noiseChannel, int start, const juce::String& what)
    {
        expectSamples (audio, channel, 0, audio.getNumSamples(),
                       [&] (int k) { return k >= start && k < start + beat ? noise.getSample (noiseChannel, k - start) : 0.0f; }, 0.0f, what);
    }

    void sidechains()
    {
        beginTest ("A sidechain is fed the named track's sound, sample for sample");
        {
            const auto rightSide = play (tracks (kickAt (1), bassHearing ("sidechainRight")));
            expectEquals (rightSide.audio.getNumSamples(), 3 * beat);
            expectOneBeatOfNoise (rightSide.audio, 1, 1, beat, "the right side of the sidechain");
            expectSamples (rightSide.audio, 0, 0, 3 * beat, [] (int) { return 0.0f; }, 0.0f, "nothing else is heard");

            const auto leftSide = play (tracks (kickAt (1), bassHearing ("sidechainLeft")));
            expectOneBeatOfNoise (leftSide.audio, 1, 0, beat, "the left side of the sidechain");

            expectEquals (static_cast<int> (rightSide.plugins.size()), 1);
            expectEquals (rightSide.plugins[0].sidechain, juce::String ("Kick"), "the report says what feeds it");
            expect (rightSide.plugins[0].hasSidechainInput, "and that it has a sidechain input");
        }

        beginTest ("Without a sidechain named, nothing arrives there");
        {
            const auto result = play (tracks (kickAt (1, R"("gain": 0)"),
                                              R"({ "name": "Bass", "plugins": [ { "path": "PROBE", "params": { "report": "sidechainRight" } } ] })"));

            expectOneBeatOfNoise (result.audio, 1, 1, beat, "only Kick's own right side");
            expect (result.plugins[0].sidechain.isEmpty() && result.plugins[0].hasSidechainInput, "the report says nothing feeds it");
        }

        beginTest ("What a track sends is taken before its fader and its pan");
        {
            // At -6 dB and hard left, the mix gets half of Kick's left side and
            // none of its right. The sidechain gets all of both.
            const auto result = play (tracks (kickAt (1, R"("gain": -6.0206, "pan": -1)"), bassHearing ("sidechainRight")));

            expectOneBeatOfNoise (result.audio, 1, 1, beat, "the sidechain, at full level");
            expectSamples (result.audio, 0, beat, beat, [&] (int k) { return 0.5f * noise.getSample (0, k - beat); }, 1.0e-5f, "the mix, turned down");
        }

        beginTest ("A track is played before the tracks it feeds, wherever it is written");
        {
            const auto result = play (tracks (bassHearing ("sidechainRight"), kickAt (1)));
            expectOneBeatOfNoise (result.audio, 1, 1, beat, "fed from the track written after it");

            // A chain written backwards: Top hears Middle, which hears Kick.
            const juce::String hearing = R"("plugins": [ { "path": "PROBE", "params": { "report": "sidechainRight" }, "sidechain": )";
            const auto chain = play (R"({ "render": { "beats": 3 }, "tracks": [ { "name": "Top", )" + hearing + R"("Middle" } ] },
                                         { "name": "Middle", "gain": -120, )" + hearing + R"("Kick" } ] }, )" + kickAt (1) + " ] }");
            expectOneBeatOfNoise (chain.audio, 1, 1, beat, "through two sidechains");
        }

        beginTest ("The sidechain arrives lined up with the plugin's own input, whichever of them is late");
        {
            // Kick's noise at beat 1, through a plugin that answers late. Bass's
            // own noise at beat 0.5, through a late plugin and then the one
            // with the sidechain, which can be late itself.
            struct Case { int kick, before, own; };

            for (const auto late : { Case { 100, 0, 0 }, Case { 0, 64, 0 }, Case { 100, 64, 0 }, Case { 30, 64, 0 },
                                     Case { 0, 0, 50 }, Case { 100, 64, 50 }, Case { 30, 64, 50 } })
            {
                const auto delayOf = [] (int samples) { return R"("delay": ")" + juce::String (samples) + R"(")"; };

                const auto result = play (R"({ "render": { "beats": 3 }, "tracks": [
                    { "name": "Kick", "gain": -120, "clips": [ { "file": "noise.wav", "at": 1 } ],
                      "plugins": [ { "path": "PROBE", "params": { )" + delayOf (late.kick) + R"( } } ] },
                    { "name": "Bass", "clips": [ { "file": "noise.wav", "at": 0.5 } ],
                      "plugins": [ { "path": "PROBE", "params": { )" + delayOf (late.before) + R"( } },
                                   { "path": "PROBE", "sidechain": "Kick", "params": { "report": "sidechainRight", )" + delayOf (late.own) + R"( } } ] } ] })");

                const auto which = " (Kick " + juce::String (late.kick) + " late, Bass " + juce::String (late.before)
                                 + ", the plugin itself " + juce::String (late.own) + ")";

                expectEquals (result.latencySamples, juce::jmax (late.kick, late.before) + late.own, "the latency" + which);
                expectEquals (result.audio.getNumSamples(), 3 * beat);
                expectOneBeatOfNoise (result.audio, 0, 0, beat / 2, "Bass's own sound" + which);
                expectOneBeatOfNoise (result.audio, 1, 1, beat, "the sidechain" + which);
            }
        }

        beginTest ("Other tracks still line up with a track that waited for its sidechain");
        {
            // Bass waits 100 samples for Kick. Keys, with nothing on it, must
            // wait as long: together their left sides make exactly double.
            const auto result = play (R"({ "render": { "beats": 2 }, "tracks": [
                { "name": "Kick", "gain": -120, "clips": [ { "file": "noise.wav" } ], "plugins": [ { "path": "PROBE", "params": { "delay": "100" } } ] },
                { "name": "Bass", "clips": [ { "file": "noise.wav", "at": 0.5 } ], "plugins": [ { "path": "PROBE", "sidechain": "Kick", "params": { "report": "sidechainRight" } } ] },
                { "name": "Keys", "pan": -1, "clips": [ { "file": "noise.wav", "at": 0.5 } ] } ] })");

            expectEquals (result.latencySamples, 100);
            expectSamples (result.audio, 0, 0, 2 * beat,
                           [&] (int k) { return k >= beat / 2 && k < beat / 2 + beat ? 2.0f * noise.getSample (0, k - beat / 2) : 0.0f; }, 0.0f, "both left sides together");
            expectOneBeatOfNoise (result.audio, 1, 1, 0, "the sidechain");
        }

        beginTest ("The sidechain follows the transport round the loop");
        {
            // The odd block size makes the end of the loop fall inside a block.
            for (const auto kickLate : { 0, 100 })
            {
                const auto result = play (R"({ "blockSize": 441, "loop": [1, 2], "render": { "beats": 4 }, "tracks": [
                    { "name": "Kick", "gain": -120, "clips": [ { "file": "noise.wav", "at": 1 } ],
                      "plugins": [ { "path": "PROBE", "params": { "delay": ")" + juce::String (kickLate) + R"(" } } ] }, )"
                                          + bassHearing ("sidechainRight") + " ] }");

                expectEquals (result.audio.getNumSamples(), 4 * beat);
                expectSamples (result.audio, 1, 0, 4 * beat, [&] (int k) { return k < beat ? 0.0f : noise.getSample (1, k % beat); }, 0.0f,
                               "three times round, with Kick " + juce::String (kickLate) + " late");
            }
        }

        beginTest ("A plugin on the master can be fed from a track");
        {
            // By the master the mix is as late as the slowest track (100) and
            // then the plugin before this one (20). Kick is not late at all.
            const auto result = play (R"({ "render": { "beats": 2 }, "tracks": [ )" + kickAt (0.5) + R"(,
                { "name": "Keys", "clips": [ { "file": "noise.wav" } ], "plugins": [ { "path": "PROBE", "params": { "delay": "100" } } ] } ],
                "master": { "plugins": [ { "path": "PROBE", "params": { "delay": "20" } },
                                         { "path": "PROBE", "sidechain": "Kick", "params": { "report": "sidechainRight" } } ] } })");

            expectEquals (result.latencySamples, 120);
            expectOneBeatOfNoise (result.audio, 0, 0, 0, "the mix");
            expectOneBeatOfNoise (result.audio, 1, 1, beat / 2, "the sidechain");
            expectEquals (result.plugins[2].track, juce::String ("Master"));
            expectEquals (result.plugins[2].sidechain, juce::String ("Kick"));
        }

        beginTest ("A track without a name can be named by its number");
        {
            const auto result = play (R"({ "render": { "beats": 3 }, "tracks": [
                { "gain": -120, "clips": [ { "file": "noise.wav", "at": 1 } ] },
                { "plugins": [ { "path": "PROBE", "sidechain": "Track 1", "params": { "report": "sidechainRight" } } ] } ] })");

            expectOneBeatOfNoise (result.audio, 1, 1, beat, "fed from Track 1");
        }

        beginTest ("A mono sidechain input is fed both sides, summed, and the report says so");
        {
            const auto result = play (tracks (kickAt (1), bassHearing ("sidechainLeft", "PROBE_C")));

            expectSamples (result.audio, 1, 0, 3 * beat,
                           [&] (int k) { return k >= beat && k < 2 * beat ? 0.5f * noise.getSample (0, k - beat) + 0.5f * noise.getSample (1, k - beat) : 0.0f; },
                           1.0e-7f, "half of each side");
            expect (result.warnings.joinIntoString (" ").contains ("mono sidechain"), "a warning mentions it");
        }

        beginTest ("A sidechain the plugin ignores leaves the mix exactly as it was");
        {
            // Latency here and there, a loop, and a probe on Two that takes no
            // notice of its sidechain. Fed or not, and whichever of the plugin's
            // input and its sidechain has to wait for the other, every sample
            // must come out the same.
            const auto scenario = [] (const juce::String& sidechain, int threeLate)
            {
                return R"({ "blockSize": 441, "loop": [1, 3], "render": { "beats": 6, "tail": 0.1 }, "tracks": [
                    { "name": "One", "gain": -3, "clips": [ { "file": "noise.wav", "loop": true } ],
                      "plugins": [ { "path": "PROBE", "params": { "delay": "100", "gain": 0.5 } } ] },
                    { "name": "Two", "pan": 0.25, "clips": [ { "file": "noise.wav", "at": 0.5 } ],
                      "plugins": [ { "path": "PROBE", "params": { "delay": "30" } }, { "path": "PROBE", )" + sidechain + R"("params": { "gain": 0.8 } } ] },
                    { "name": "Three", "pan": -0.5, "clips": [ { "file": "mono.wav", "at": 1 } ],
                      "plugins": [ { "path": "PROBE", "params": { "delay": ")" + juce::String (threeLate) + R"(" } } ] } ],
                    "master": { "gain": -2, "plugins": [ { "path": "PROBE", "params": { "delay": "10" } } ] } })";
            };

            for (const auto threeLate : { 10, 70, 250 })
            {
                const auto without = play (scenario ({}, threeLate));
                const auto with = play (scenario (R"("sidechain": "Three", )", threeLate));

                expectEquals (with.latencySamples, without.latencySamples);
                expectEquals (with.audio.getNumSamples(), without.audio.getNumSamples());

                for (int channel = 0; channel < 2; ++channel)
                    expectSamples (with.audio, channel, 0, without.audio.getNumSamples(), [&] (int k) { return without.audio.getSample (channel, k); },
                                   0.0f, "with Three " + juce::String (threeLate) + " late");
            }
        }

        beginTest ("A scenario with sidechains written back out reads the same");
        {
            const auto original = dawbox::Scenario::parse (withProbes (R"({ "render": { "beats": 3 }, "tracks": [ )" + bassHearing ("sidechainRight") + ", " + kickAt (1) + R"( ],
                "master": { "plugins": [ { "path": "PROBE", "sidechain": "Bass" } ] } })"), folder);

            const auto written = original.toJson (folder);
            const auto reread = dawbox::Scenario::parse (written, folder);

            expect (written.contains ("\"sidechain\": \"Kick\"") && written.contains ("\"sidechain\": \"Bass\""), "the sidechains are written");
            expectEquals (reread.toJson (folder), written, "writing it again changes nothing");

            const auto first = dawbox::render (original);
            const auto second = dawbox::render (reread);

            expectOneBeatOfNoise (first.audio, 1, 1, beat, "the original");
            expectOneBeatOfNoise (second.audio, 1, 1, beat, "read back");
        }
    }

    void sidechainMistakes()
    {
        const juce::String kick = R"({ "name": "Kick", "clips": [ { "file": "noise.wav" } ] })";
        const auto fedFrom = [] (const juce::String& name, const juce::String& source, const juce::String& probe = "PROBE")
        {
            return R"({ "name": ")" + name + R"(", "plugins": [ { "path": ")" + probe + R"(", "sidechain": )" + source + " } ] }";
        };
        const auto scenario = [] (const juce::String& trackList, const juce::String& master = R"({ })")
        {
            return R"({ "render": { "beats": 1 }, "tracks": [ )" + trackList + R"( ], "master": )" + master + " }";
        };

        beginTest ("Mistakes about sidechains are explained, naming the setting");
        {
            expectFailure (scenario (kick + ", " + fedFrom ("Bass", R"("Drums")")),
                           R"(tracks[1].plugins[0].sidechain is "Drums", but no track is called that. The tracks are: Kick, Bass)");

            expectFailure (scenario (kick + ", " + kick + ", " + fedFrom ("Bass", R"("Kick")")),
                           R"(tracks[2].plugins[0].sidechain is "Kick", but 2 tracks are called that)");

            expectFailure (scenario (kick + ", " + fedFrom ("Bass", R"("Bass")")),
                           R"(tracks[1].plugins[0].sidechain is "Bass", the track the plugin is on)");

            expectFailure (scenario (kick + ", " + fedFrom ("Bass", R"("Master")")), "The master can't feed a sidechain");
            expectFailure (scenario (kick + ", " + fedFrom ("Bass", "3")), "tracks[1].plugins[0].sidechain must be text");
            expectFailure (scenario (kick + ", " + fedFrom ("Bass", R"("")")), "tracks[1].plugins[0].sidechain must be text");

            expectFailure (scenario (kick, R"({ "plugins": [ { "path": "PROBE" }, { "path": "PROBE", "sidechain": "Drums" } ] })"),
                           R"(master.plugins[1].sidechain is "Drums", but no track is called that)");
        }

        beginTest ("Tracks that feed each other in a circle are refused, and the circle is spelt out");
        {
            expectFailure (scenario (fedFrom ("A", R"("B")") + ", " + fedFrom ("B", R"("A")")),
                           "tracks[0].plugins[0].sidechain makes a loop of tracks feeding each other: A is fed from B, and B is fed from A");

            // Lead is fed from the circle without being part of it: the
            // setting named is one that is.
            expectFailure (scenario (fedFrom ("Lead", R"("A")") + ", " + fedFrom ("A", R"("B")") + ", " + fedFrom ("B", R"("C")") + ", " + fedFrom ("C", R"("A")")),
                           "tracks[1].plugins[0].sidechain makes a loop of tracks feeding each other: A is fed from B, and B is fed from C, and C is fed from A");
        }

        beginTest ("A plugin with no sidechain input can't be given one");
        {
            expectFailure (scenario (kick + ", " + fedFrom ("Bass", R"("Kick")", "PROBE_B")),
                           R"(tracks[1].plugins[0].sidechain is "Kick", but Probe has no sidechain input)");

            expectFailure (scenario (kick, R"({ "plugins": [ { "path": "PROBE_B", "sidechain": "Kick" } ] })"),
                           R"(master.plugins[0].sidechain is "Kick", but Probe has no sidechain input)");
        }
    }

    //==========================================================================
    void instruments()
    {
        beginTest ("An instrument plays on a track with nothing on it, and is told about the transport");
        {
            const auto result = play (R"({ "render": { "from": 1, "beats": 1 }, "tracks": [ { "plugins": [ { "path": "PROBE_SYNTH", "params": { "report": "samples" } } ] } ] })");
            expectSamples (result.audio, 1, 0, beat, [] (int k) { return beat + k; }, 0.0f, "the position");
            expect (result.warnings.isEmpty(), "and there is nothing to say about it");
        }

        beginTest ("Audio on an instrument's track is not heard, and the report says so");
        {
            const auto result = play (R"({ "tracks": [ { "name": "Synth", "clips": [ { "file": "noise.wav" } ], "plugins": [ { "path": "PROBE_SYNTH" } ] } ] })");
            expectSilence (result.audio, 0, beat, "an instrument with nothing to play");
            expect (result.warnings.joinIntoString (" ").contains ("ProbeSynth on Synth takes no audio in"), "a warning mentions it");
        }

        beginTest ("An instrument with a sidechain input and no other is fed there");
        {
            const auto fed = play (tracks (kickAt (1), bassHearing ("sidechainRight", "PROBE_SYNTH")));
            expectOneBeatOfNoise (fed.audio, 1, 1, beat, "the right side of the sidechain");
            expect (fed.plugins[0].hasSidechainInput, "the report says it has a sidechain input");
            expectFailure (tracks (kickAt (1), R"({ "plugins": [ { "path": "PROBE_SYNTH", "sidechain": "Drums" } ] })"), "no track is called that");
        }

        beginTest ("The parameters JUCE adds to receive MIDI controllers are told apart from the plugin's own");
        {
            const auto synth = dawbox::loadPlugin (juce::File (DAWBOX_PROBE_SYNTH), 48000.0, 512);
            juce::StringArray own;

            for (const auto* parameter : synth->getParameters())
                if (! dawbox::isMidiController (*parameter))
                    own.add (parameter->getName (256));

            expectEquals (own.joinIntoString (", "), juce::String ("Gain, Report, Delay, Bypass"));
            expect (synth->getParameters().size() > 2000, "there are some to tell apart");
            expectFailure (R"({ "render": { "beats": 1 }, "tracks": [ { "plugins": [ { "path": "PROBE_SYNTH", "params": { "wet": 1 } } ] } ] })", "It has: Gain, Report, Delay, Bypass");
        }
    }

    //==========================================================================
    void sideBySide()
    {
        beginTest ("Two builds of one plugin, same name and ID, run side by side");
        {
            // Build 1 writes 1 into its right channel, build 2 writes 2. Mixed
            // together that is 3 only if each track really got its own build.
            const auto result = play (R"({ "render": { "beats": 1 }, "tracks": [
                { "plugins": [ { "path": "PROBE", "params": { "report": "build" } } ] },
                { "plugins": [ { "path": "PROBE_B", "params": { "report": "build" } } ] } ] })");

            expectSamples (result.audio, 1, 0, beat, [] (int) { return 3.0f; }, 0.0f, "both builds");
            expectEquals (result.plugins[0].name, result.plugins[1].name);
            expectNotEquals (result.plugins[0].path, result.plugins[1].path);
        }
    }

    //==========================================================================
    void files()
    {
        beginTest ("A mono file plays on both sides");
        {
            const auto result = play (R"({ "tracks": [ { "clips": [ { "file": "mono.wav" } ] } ] })");

            expectEquals (result.audio.getNumSamples(), 1000);
            expectSamples (result.audio, 1, 0, 1000, [&] (int k) { return result.audio.getSample (0, k); }, 0.0f, "right matches left");
            expect (result.audio.getMagnitude (0, 0, 1000) > 0.1f, "and is not silent");
        }

        beginTest ("A file at another sample rate keeps its timing, and says it was converted");
        {
            const auto result = play (R"({ "tracks": [ { "clips": [ { "file": "click44.wav" } ] } ] })");

            // A tenth of a second in: sample 4410 of the file, 4800 of the session.
            int loudest = 0;

            for (int k = 0; k < result.audio.getNumSamples(); ++k)
                if (std::abs (result.audio.getSample (0, k)) > std::abs (result.audio.getSample (0, loudest)))
                    loudest = k;

            expectEquals (result.audio.getNumSamples(), 9600);
            expectWithinAbsoluteError (loudest, 4800, 1);
            expect (result.warnings.joinIntoString (" ").contains ("converted"), "a warning mentions the conversion");
        }
    }

    //==========================================================================
    void mistakes()
    {
        beginTest ("Mistakes in a scenario are explained, naming the setting");
        {
            expectFailure (R"({ "tempoo": 120 })", "tempoo");
            expectFailure (R"({ "tracks": [ { "clips": [ { "file": "noise.wav", "start": 1 } ] } ] })", "tracks[0].clips[0]");
            expectFailure (R"({ "tracks": [ { "pan": 2 } ] })", "tracks[0].pan");
            expectFailure (R"({ "loop": [4, 2] })", "loop");
            expectFailure (R"({ "tracks": [ )", "JSON");
            expectFailure (R"({ "tracks": [ { "clips": [ { "file": "missing.wav" } ] } ] })", "missing.wav");
            expectFailure (R"({ "loop": [0, 4], "tracks": [ { "clips": [ { "file": "noise.wav" } ] } ] })", "render.beats");
            expectFailure (R"({ "tracks": [ { "clips": [ { "file": "noise.wav", "loop": true } ] } ] })", "render.beats");
        }

        beginTest ("Mistakes about plugins are explained");
        {
            expectFailure (R"({ "render": { "beats": 1 }, "tracks": [ { "plugins": [ { "path": "Some.component" } ] } ] })", "Audio Unit");
            expectFailure (R"({ "render": { "beats": 1 }, "tracks": [ { "plugins": [ { "path": "missing.vst3" } ] } ] })", "No plugin at");
            expectFailure (R"({ "render": { "beats": 1 }, "tracks": [ { "plugins": [ { "path": "PROBE", "params": { "wet": 1 } } ] } ] })", "no parameter called \"wet\"");
            expectFailure (R"({ "render": { "beats": 1 }, "tracks": [ { "plugins": [ { "path": "PROBE", "params": { "gain": 50 } } ] } ] })", "normalised");
            expectFailure (R"({ "render": { "beats": 1 }, "tracks": [ { "plugins": [ { "path": "PROBE", "state": "missing.state" } ] } ] })", "missing.state");
        }
    }

    //==========================================================================
    // The live side: a Controller driven by commands, with the audio device's
    // callback played by hand.

    /** A command written as JSON. FOLDER and the probes' paths are filled in. */
    juce::var command (const juce::String& json) const
    {
        return juce::JSON::parse (withProbes (json.replace ("FOLDER", folder.getFullPathName())));
    }

    /** Writes a scenario file into the test folder and returns the command that opens it. */
    juce::var opening (const juce::String& name, const juce::String& json) const
    {
        folder.getChildFile (name).replaceWithText (withProbes (json));
        return command (R"({ "do": "open", "path": "FOLDER/)" + name + R"(" })");
    }

    /** Plays the next numSamples the way an audio device would ask for them. */
    static juce::AudioBuffer<float> pump (dawbox::Controller& controller, int numSamples, int deviceBlock = 512)
    {
        juce::AudioBuffer<float> played (2, numSamples);

        for (int done = 0; done < numSamples; done += deviceBlock)
        {
            float* channels[] = { played.getWritePointer (0, done), played.getWritePointer (1, done) };
            controller.process (channels, 2, juce::jmin (deviceBlock, numSamples - done));
        }

        return played;
    }

    void expectCommandFails (dawbox::Controller& controller, const juce::String& json, const juce::String& messageMustContain)
    {
        try
        {
            controller.handle (command (json));
            expect (false, "Expected " + json + " to fail");
        }
        catch (const dawbox::Failure& failure)
        {
            expect (juce::String (failure.what()).containsIgnoreCase (messageMustContain),
                    "Expected a failure mentioning \"" + messageMustContain + "\", got: " + failure.what());
        }
    }

    // The noise going round a one-beat loop, through a probe that writes the
    // position into the right channel.
    const juce::String positionScenario = R"({ "loop": [0, 1], "tracks": [ { "clips": [ { "file": "noise.wav", "loop": true } ],
        "plugins": [ { "path": "PROBE", "params": { "report": "samples" } } ] } ] })";

    void liveTransport()
    {
        beginTest ("Live: nothing moves until play, and stop holds the position");
        {
            dawbox::Controller controller;
            controller.handle (opening ("position.json", positionScenario));

            const auto before = pump (controller, 1024);
            expectSamples (before, 0, 0, 1024, [] (int) { return 0.0f; }, 0.0f, "silent before play");
            expectSamples (before, 1, 0, 1024, [] (int) { return 0.0f; }, 0.0f, "position 0 before play");

            controller.handle (command (R"({ "do": "play" })"));
            const auto playing = pump (controller, 10000);
            expectSamples (playing, 1, 0, 10000, [] (int k) { return k; }, 0.0f, "position while playing");
            expectSamples (playing, 0, 0, 10000, [&] (int k) { return noise.getSample (0, k); }, 0.0f, "the clip while playing");

            controller.handle (command (R"({ "do": "stop" })"));
            const auto stopped = pump (controller, 1024);
            expectSamples (stopped, 1, 0, 1024, [] (int) { return 10000.0f; }, 0.0f, "position held");
            expectSamples (stopped, 0, 0, 1024, [] (int) { return 0.0f; }, 0.0f, "silent once stopped");

            expect (! static_cast<bool> (controller.getMeters()["playing"]), "meters say stopped");
            expectWithinAbsoluteError (static_cast<double> (controller.getMeters()["beat"]), 10000.0 / beat, 1.0e-9);
        }

        beginTest ("Live: playback goes round the loop however the device asks for audio");
        {
            dawbox::Controller controller;
            controller.handle (opening ("position.json", positionScenario));
            controller.handle (command (R"({ "do": "play" })"));

            // 441 does not divide the loop, so its end falls inside a device buffer.
            const auto played = pump (controller, 3 * beat, 441);
            expectSamples (played, 1, 0, 3 * beat, [] (int k) { return k % beat; }, 0.0f, "three times round");
            expectSamples (played, 0, 0, 3 * beat, [&] (int k) { return noise.getSample (0, k % beat); }, 0.0f, "the clip, three times");
        }

        beginTest ("Live: the loop can be switched off, moved, and switched back on");
        {
            dawbox::Controller controller;
            controller.handle (opening ("position.json", positionScenario));
            controller.handle (command (R"({ "do": "setLoop", "on": false })"));
            controller.handle (command (R"({ "do": "play" })"));
            expectSamples (pump (controller, 2 * beat), 1, 0, 2 * beat, [] (int k) { return k; }, 0.0f, "straight on with the loop off");

            controller.handle (command (R"({ "do": "stop" })"));
            controller.handle (command (R"({ "do": "setLoop", "start": 4, "end": 5 })"));
            controller.handle (command (R"({ "do": "locate", "beat": 4.5 })"));
            controller.handle (command (R"({ "do": "play" })"));
            expectSamples (pump (controller, beat), 1, 0, beat, [] (int k) { return 4 * beat + (beat / 2 + k) % beat; }, 0.0f, "round the new loop");

            const auto state = controller.getState();
            expect (static_cast<bool> (state["loop"]["on"]), "the state shows the loop on");
            expectEquals (static_cast<double> (state["loop"]["start"]), 4.0);
            expectCommandFails (controller, R"({ "do": "setLoop", "start": 4, "end": 2 })", "not after its start");
        }

        beginTest ("Live: stop, when already stopped, goes back to the start");
        {
            dawbox::Controller controller;
            controller.handle (opening ("position.json", positionScenario));
            controller.handle (command (R"({ "do": "locate", "beat": 0.5 })"));
            expectSamples (pump (controller, 512), 1, 0, 512, [] (int) { return beat / 2; }, 0.0f, "located");

            controller.handle (command (R"({ "do": "stop" })"));
            expectSamples (pump (controller, 512), 1, 0, 512, [] (int) { return 0.0f; }, 0.0f, "back at the start");
        }
    }

    void liveMixer()
    {
        beginTest ("Live: a fader move glides across one buffer and lands exactly");
        {
            dawbox::Controller controller;
            controller.handle (opening ("plain.json", R"({ "tracks": [ { "clips": [ { "file": "noise.wav", "loop": true } ] } ] })"));
            controller.handle (command (R"({ "do": "play" })"));
            expectNoise (pump (controller, 512), 0, 512, 1.0f, 1.0f, 0.0f, "unity before the move");

            controller.handle (command (R"({ "do": "setGain", "track": 0, "gain": -6.0206 })"));
            const auto moving = pump (controller, 512);
            expectSamples (moving, 0, 0, 1, [&] (int) { return noise.getSample (0, 512); }, 1.0e-3f, "starts from the old level");
            expectSamples (moving, 0, 511, 1, [&] (int) { return 0.5f * noise.getSample (0, 1023); }, 1.0e-3f, "arrives at the new level");

            const auto after = pump (controller, 512);
            expectSamples (after, 0, 0, 512, [&] (int k) { return 0.5f * noise.getSample (0, 1024 + k); }, 1.0e-6f, "holds the new level");

            controller.handle (command (R"({ "do": "setPan", "track": 0, "pan": -1 })"));
            pump (controller, 512);
            const auto panned = pump (controller, 512);
            expectSamples (panned, 1, 0, 512, [] (int) { return 0.0f; }, 0.0f, "hard left silences the right");

            controller.handle (command (R"({ "do": "setGain", "track": "master", "gain": -6.0206 })"));
            pump (controller, 512);
            const auto mastered = pump (controller, 512);
            expectSamples (mastered, 0, 0, 512, [&] (int k) { return 0.25f * noise.getSample (0, 3072 + k); }, 1.0e-6f, "track and master together");

            const auto state = controller.getState();
            expectWithinAbsoluteError (static_cast<double> (state["tracks"][0]["gain"]), -6.0206, 1.0e-9);
            expectWithinAbsoluteError (static_cast<double> (state["master"]["gain"]), -6.0206, 1.0e-9);
            expect (static_cast<bool> (state["unsaved"]), "the session knows it has changed");
        }

        beginTest ("Live: the meters report each track's level");
        {
            dawbox::Controller controller;
            controller.handle (opening ("plain.json", R"({ "tracks": [ { "clips": [ { "file": "noise.wav", "loop": true } ] } ] })"));
            controller.handle (command (R"({ "do": "play" })"));
            pump (controller, 4096);

            const auto meters = controller.getMeters();
            expectWithinAbsoluteError (static_cast<double> (meters["peaks"][0]), 0.5, 0.01);
            expectWithinAbsoluteError (static_cast<double> (meters["master"]), 0.5, 0.01);
            expectEquals (static_cast<double> (controller.getMeters()["master"]), 0.0, "and start again once read");
        }
    }

    void liveChanges()
    {
        // The probe's hidden scale comes from its saved state (a quarter), and
        // its Gain parameter is set on top (a half): together an eighth.
        const juce::String withState = R"({ "tracks": [ { "name": "Noise", "clips": [ { "file": "noise.wav", "loop": true } ],
            "plugins": [ { "path": "PROBE", "state": "quarter.state", "params": { "gain": 0.5, "report": "samples" } } ] } ] })";

        beginTest ("Live: adding a track keeps the position, the playing, and every plugin's state and settings");
        {
            dawbox::Controller controller;
            controller.handle (opening ("state.json", withState));
            controller.handle (command (R"({ "do": "play" })"));
            pump (controller, 1024);

            int timesPluginsChanged = 0;
            controller.onPluginsWillChange = [&] { ++timesPluginsChanged; };

            controller.handle (command (R"({ "do": "addTrack", "file": "FOLDER/mono.wav" })"));
            expectEquals (timesPluginsChanged, 1, "the window is told its plugins are being replaced");

            const auto played = pump (controller, 2048);
            expectSamples (played, 1, 0, 2048, [] (int k) { return 1024 + k; }, 0.0f, "the position carries on");
            expectSamples (played, 0, 0, 2048, [&] (int k) { return 0.125f * noise.getSample (0, 1024 + k); }, 1.0e-7f, "state and gain survive");

            const auto state = controller.getState();
            expectEquals (state["tracks"].size(), 2);
            expectEquals (state["tracks"][1]["name"].toString(), juce::String ("mono"));
            expectEquals (state["tracks"][0]["plugins"][0]["name"].toString(), juce::String ("Probe"));
        }

        beginTest ("Live: the first audio in an empty session sets the loop to its length");
        {
            dawbox::Controller controller;
            controller.handle (command (R"({ "do": "addTrack", "file": "FOLDER/noise.wav" })"));

            const auto state = controller.getState();
            expect (static_cast<bool> (state["loop"]["on"]), "the loop is on");
            expectEquals (static_cast<double> (state["loop"]["end"]), 1.0);
            expectEquals (static_cast<double> (state["tracks"][0]["clips"][0]["length"]), 1.0);

            controller.handle (command (R"({ "do": "play" })"));
            expectNoise (pump (controller, 2 * beat), 0, 2 * beat, 1.0f, 1.0f, 0.0f, "twice round");
        }

        beginTest ("Live: plugins can be added and removed, and a failed change leaves everything as it was");
        {
            dawbox::Controller controller;
            controller.handle (opening ("state.json", withState));
            controller.handle (command (R"({ "do": "play" })"));

            controller.handle (command (R"({ "do": "addPlugin", "track": 0, "path": "PROBE_B" })"));
            controller.handle (command (R"({ "do": "addPlugin", "track": "master", "path": "PROBE" })"));
            expectEquals (controller.getState()["tracks"][0]["plugins"].size(), 2);
            expectEquals (controller.getState()["master"]["plugins"].size(), 1);
            expect (controller.getPlugin (0, 1) != nullptr && controller.getPlugin (-1, 0) != nullptr, "both can be reached");

            expectCommandFails (controller, R"({ "do": "addPlugin", "track": 0, "path": "FOLDER/missing.vst3" })", "No plugin at");
            expectCommandFails (controller, R"({ "do": "addPlugin", "track": 7, "path": "PROBE" })", "no track 7");
            expectCommandFails (controller, R"({ "do": "removePlugin", "track": 0, "slot": 5 })", "slot 5");
            expectCommandFails (controller, R"({ "do": "dance" })", "no command called \"dance\"");
            expectEquals (controller.getState()["tracks"][0]["plugins"].size(), 2, "nothing changed");

            controller.handle (command (R"({ "do": "removePlugin", "track": 0, "slot": 1 })"));
            controller.handle (command (R"({ "do": "removePlugin", "track": "master", "slot": 0 })"));
            const auto played = pump (controller, 1024);
            expectSamples (played, 0, 0, 1024, [&] (int k) { return 0.125f * noise.getSample (0, k); }, 1.0e-7f, "the first plugin is as it was");

            controller.handle (command (R"({ "do": "removeTrack", "track": 0 })"));
            expectEquals (controller.getState()["tracks"].size(), 0);
        }

        beginTest ("Live: changing the tempo keeps the place in the music");
        {
            dawbox::Controller controller;
            controller.handle (opening ("position.json", positionScenario));
            controller.handle (command (R"({ "do": "setLoop", "on": false })"));
            controller.handle (command (R"({ "do": "locate", "beat": 2 })"));
            controller.handle (command (R"({ "do": "setTempo", "tempo": 60 })"));

            // Beat 2 at 60 bpm is two seconds in: sample 96,000.
            expectSamples (pump (controller, 512), 1, 0, 512, [] (int) { return 96000.0f; }, 0.0f, "still at beat 2");
            expectEquals (static_cast<double> (controller.getState()["tempo"]), 60.0);
        }

        beginTest ("Live: a change of the device's sample rate rebuilds the session at the new rate");
        {
            dawbox::Controller controller;
            controller.handle (opening ("position.json", positionScenario));
            controller.prepare (44100.0, 256);
            controller.handle (command (R"({ "do": "locate", "beat": 1 })"));

            // A beat at 120 bpm is 22,050 samples at 44.1 kHz.
            expectSamples (pump (controller, 256, 256), 1, 0, 256, [] (int) { return 22050.0f; }, 0.0f, "positions are in the new rate");
            expectEquals (static_cast<double> (controller.getState()["sampleRate"]), 44100.0);
        }
    }

    // Kick's noise going round a one-beat loop with its fader down, and Bass's
    // probe writing the right side of its sidechain into the right channel.
    // SIDECHAIN is where the scenario says, or doesn't, what feeds it.
    const juce::String sidechainScenario = R"({ "loop": [0, 1], "tracks": [
        { "name": "Kick", "gain": -120, "clips": [ { "file": "noise.wav", "loop": true } ] },
        { "name": "Bass", "plugins": [ { "path": "PROBE", SIDECHAIN "params": { "report": "sidechainRight" } } ] } ] })";

    const juce::String fedScenario = sidechainScenario.replace ("SIDECHAIN", R"("sidechain": "Kick",)");
    const juce::String unfedScenario = sidechainScenario.replace ("SIDECHAIN", "");

    void liveSidechains()
    {
        const auto silent = [] (int) { return 0.0f; };

        beginTest ("Live: a session opened with a sidechain plays with it");
        {
            dawbox::Controller controller;
            controller.handle (opening ("fed.json", fedScenario));
            controller.handle (command (R"({ "do": "play" })"));

            // 441 does not divide the loop, so its end falls inside a device buffer.
            const auto played = pump (controller, 3 * beat, 441);
            expectSamples (played, 1, 0, 3 * beat, [&] (int k) { return noise.getSample (1, k % beat); }, 0.0f, "the sidechain, three times round");
            expectSamples (played, 0, 0, 3 * beat, silent, 0.0f, "and nothing else");

            const auto state = controller.getState();
            expectEquals (state["tracks"][1]["plugins"][0]["sidechain"].toString(), juce::String ("Kick"));
            expect (static_cast<bool> (state["tracks"][1]["plugins"][0]["sidechainInput"]), "the state says the plugin has a sidechain input");
        }

        beginTest ("Live: setSidechain feeds a plugin from a track, and from nothing again");
        {
            dawbox::Controller controller;
            controller.handle (opening ("unfed.json", unfedScenario));
            controller.handle (command (R"({ "do": "play" })"));
            expectSamples (pump (controller, 1024), 1, 0, 1024, silent, 0.0f, "nothing arrives before");
            expectEquals (controller.getState()["tracks"][1]["plugins"][0]["sidechain"].toString(), juce::String());

            controller.handle (command (R"({ "do": "setSidechain", "track": 1, "slot": 0, "from": 0 })"));
            expectSamples (pump (controller, 2048), 1, 0, 2048, [&] (int k) { return noise.getSample (1, 1024 + k); }, 0.0f, "Kick arrives, at the same place");
            expectEquals (controller.getState()["tracks"][1]["plugins"][0]["sidechain"].toString(), juce::String ("Kick"));
            expect (static_cast<bool> (controller.getState()["unsaved"]), "the session knows it has changed");

            controller.handle (command (R"({ "do": "setSidechain", "track": 1, "slot": 0 })"));
            expectSamples (pump (controller, 1024), 1, 0, 1024, silent, 0.0f, "and stops arriving");
            expectEquals (controller.getState()["tracks"][1]["plugins"][0]["sidechain"].toString(), juce::String());
        }

        beginTest ("Live: a sidechain that can't be is refused, and nothing changes");
        {
            dawbox::Controller controller;
            controller.handle (opening ("fed.json", fedScenario));
            controller.handle (command (R"({ "do": "addPlugin", "track": 0, "path": "PROBE" })"));
            controller.handle (command (R"({ "do": "addPlugin", "track": 1, "path": "PROBE_B" })"));
            controller.handle (command (R"({ "do": "play" })"));

            expectCommandFails (controller, R"({ "do": "setSidechain", "track": 1, "slot": 0, "from": 1 })", "the track the plugin is on");
            expectCommandFails (controller, R"({ "do": "setSidechain", "track": 0, "slot": 0, "from": 1 })", "makes a loop of tracks feeding each other");
            expectCommandFails (controller, R"({ "do": "setSidechain", "track": 1, "slot": 1, "from": 0 })", "Probe has no sidechain input");
            expectCommandFails (controller, R"({ "do": "setSidechain", "track": 1, "slot": 0, "from": 5 })", "there is no track 5");
            expectCommandFails (controller, R"({ "do": "setSidechain", "track": 1, "slot": 4, "from": 0 })", "slot 4");
            expectCommandFails (controller, R"({ "do": "setSidechain", "track": 1, "slot": 0, "from": "Kick" })", "\"from\", as a number");
            expectCommandFails (controller, R"({ "do": "setSidechain", "track": 1, "from": 0 })", "\"slot\", as a number");

            const auto state = controller.getState();
            expectEquals (state["tracks"][1]["plugins"][0]["sidechain"].toString(), juce::String ("Kick"), "still fed from Kick");
            expectEquals (state["tracks"][0]["plugins"][0]["sidechain"].toString(), juce::String());
            expect (! static_cast<bool> (state["tracks"][1]["plugins"][1]["sidechainInput"]), "the state says which plugin has no sidechain input");
            expectSamples (pump (controller, 1024), 1, 0, 1024, [&] (int k) { return noise.getSample (1, k); }, 0.0f, "and still playing");
        }

        beginTest ("Live: a plugin on the master can be fed from a track");
        {
            dawbox::Controller controller;
            controller.handle (opening ("unfed.json", unfedScenario));
            controller.handle (command (R"({ "do": "removePlugin", "track": 1, "slot": 0 })"));
            controller.handle (command (R"({ "do": "addPlugin", "track": "master", "path": "PROBE" })"));
            controller.handle (command (R"({ "do": "setSidechain", "track": "master", "slot": 0, "from": 0 })"));
            expectEquals (controller.getState()["master"]["plugins"][0]["sidechain"].toString(), juce::String ("Kick"));
            expect (controller.getPlugin (-1, 0)->getBus (true, 1)->isEnabled(), "its sidechain input is switched on");
        }

        beginTest ("Live: a sidechain follows its track through a rename, and goes when the track does");
        {
            dawbox::Controller controller;
            controller.handle (opening ("fed.json", fedScenario));
            controller.handle (command (R"({ "do": "play" })"));

            controller.handle (command (R"({ "do": "renameTrack", "track": 0, "name": "Drum" })"));
            expectEquals (controller.getState()["tracks"][1]["plugins"][0]["sidechain"].toString(), juce::String ("Drum"));
            expectSamples (pump (controller, 1024), 1, 0, 1024, [&] (int k) { return noise.getSample (1, k); }, 0.0f, "still fed");

            expectCommandFails (controller, R"({ "do": "renameTrack", "track": 1, "name": "Drum" })", "2 tracks are called that");
            expectEquals (controller.getState()["tracks"][1]["name"].toString(), juce::String ("Bass"), "the name is as it was");

            // Rebuilding the session, which adding a track does, must still find the renamed track.
            controller.handle (command (R"({ "do": "addTrack", "file": "FOLDER/mono.wav" })"));
            expectSamples (pump (controller, 1024), 1, 0, 1024, [&] (int k) { return noise.getSample (1, 1024 + k); }, 0.0f, "still fed after a change");

            controller.handle (command (R"({ "do": "removeTrack", "track": 0 })"));
            expectEquals (controller.getState()["tracks"][0]["name"].toString(), juce::String ("Bass"));
            expectEquals (controller.getState()["tracks"][0]["plugins"][0]["sidechain"].toString(), juce::String(), "fed from nothing now");
            expectSamples (pump (controller, 1024), 1, 0, 1024, silent, 0.0f, "and nothing arrives");
        }

        beginTest ("Live: saving keeps the sidechain");
        {
            dawbox::Controller controller;
            controller.handle (opening ("unfed.json", unfedScenario));
            controller.handle (command (R"({ "do": "setSidechain", "track": 1, "slot": 0, "from": 0 })"));
            controller.handle (command (R"({ "do": "saveAs", "path": "FOLDER/saved/fed.json" })"));

            expect (folder.getChildFile ("saved/fed.json").loadFileAsString().contains ("\"sidechain\": \"Kick\""), "it is in the file");

            dawbox::Controller reopened;
            reopened.handle (command (R"({ "do": "open", "path": "FOLDER/saved/fed.json" })"));
            reopened.handle (command (R"({ "do": "play" })"));
            expectSamples (pump (reopened, 4096), 1, 0, 4096, [&] (int k) { return noise.getSample (1, k); }, 0.0f, "played from the saved file");
        }

        beginTest ("Live: a new track gets a name no other track has");
        {
            dawbox::Controller controller;
            controller.handle (command (R"({ "do": "addTrack", "file": "FOLDER/noise.wav" })"));
            controller.handle (command (R"({ "do": "addTrack", "file": "FOLDER/noise.wav" })"));
            controller.handle (command (R"({ "do": "addTrack", "file": "FOLDER/noise.wav" })"));

            const auto state = controller.getState();
            expectEquals (state["tracks"][0]["name"].toString(), juce::String ("noise"));
            expectEquals (state["tracks"][1]["name"].toString(), juce::String ("noise 2"));
            expectEquals (state["tracks"][2]["name"].toString(), juce::String ("noise 3"));
        }
    }

    void rebuiltPlugins()
    {
        beginTest ("Live: a plugin rebuilt on disk is noticed, and reloading runs the new build with nothing lost");
        {
            // Build 1 of the probe stands in for a plugin, at a path of its own.
            const auto installed = folder.getChildFile ("rebuilt/Probe.vst3");
            dawbox::copyBundle (juce::File (DAWBOX_PROBE_A), installed);

            dawbox::Controller controller;
            controller.handle (opening ("rebuilt.json", R"({ "tracks": [ { "clips": [ { "file": "noise.wav", "loop": true } ],
                "plugins": [ { "path": "rebuilt/Probe.vst3", "state": "quarter.state", "params": { "report": "build" } } ] } ] })"));
            controller.handle (command (R"({ "do": "play" })"));

            expectSamples (pump (controller, 1024), 1, 0, 1024, [] (int) { return 1.0f; }, 0.0f, "build 1 is running");
            expect (! controller.havePluginsChangedOnDisk(), "nothing has changed yet");

            // The plugin is rebuilt: build 2 arrives at the same path.
            installed.deleteRecursively();
            expect (! controller.havePluginsChangedOnDisk(), "a plugin that is missing for a moment is not a change");
            dawbox::copyBundle (juce::File (DAWBOX_PROBE_B), installed);

            expect (! controller.havePluginsChangedOnDisk(), "a change is not acted on the first time it is seen");
            expect (controller.havePluginsChangedOnDisk(), "but is once it has settled");
            expect (! controller.havePluginsChangedOnDisk(), "and is reported only once");
            expectSamples (pump (controller, 1024), 1, 0, 1024, [] (int) { return 1.0f; }, 0.0f, "build 1 keeps running until asked");

            controller.handle (command (R"({ "do": "reloadPlugins" })"));

            const auto played = pump (controller, 1024);
            expectSamples (played, 1, 0, 1024, [] (int) { return 2.0f; }, 0.0f, "build 2 is running");
            expectSamples (played, 0, 0, 1024, [&] (int k) { return 0.25f * noise.getSample (0, 2048 + k); }, 1.0e-7f, "with its state, at the same place");
            expect (! controller.havePluginsChangedOnDisk(), "and there is nothing more to reload");
        }
    }

    void copiesLoadedFrom()
    {
       #if JUCE_LINUX
        const auto probeCopiesIn = [] (const juce::File& copies)
        {
            return copies.findChildFiles (juce::File::findDirectories, true, "Probe.vst3").size();
        };

        beginTest ("On Linux the copies plugins are loaded from are kept in the user's cache folder");
        {
            const auto home = folder.getChildFile ("home");
            const auto cache = folder.getChildFile ("cache");

            const auto usualLoaded = setEnvironment ("DAWBOX_LOADED", {});
            const auto usualCache = setEnvironment ("XDG_CACHE_HOME", {});
            const auto usualHome = setEnvironment ("HOME", home.getFullPathName());

            const auto first = dawbox::loadPlugin (juce::File (DAWBOX_PROBE_A), 48000.0, 512, true);
            expectEquals (probeCopiesIn (home.getChildFile (".cache/dawbox/loaded")), 1, "in ~/.cache/dawbox/loaded");

            setEnvironment ("XDG_CACHE_HOME", cache.getFullPathName());

            const auto second = dawbox::loadPlugin (juce::File (DAWBOX_PROBE_A), 48000.0, 512, true);
            expectEquals (probeCopiesIn (cache.getChildFile ("dawbox/loaded")), 1, "or in $XDG_CACHE_HOME/dawbox/loaded when that is set");

            setEnvironment ("HOME", usualHome);
            setEnvironment ("XDG_CACHE_HOME", usualCache);
            setEnvironment ("DAWBOX_LOADED", usualLoaded);
        }
       #endif
    }

    void savingAndReopening()
    {
        beginTest ("A scenario written back out reads the same");
        {
            const juce::String everything = R"({ "sampleRate": 44100, "blockSize": 256, "tempo": 96, "timeSignature": [3, 4],
                "loop": [1.5, 4.5], "render": { "from": 0.5, "beats": 7, "tail": 0.25 },
                "tracks": [
                    { "name": "One", "gain": -3, "pan": 0.25,
                      "clips": [ { "file": "noise.wav", "at": 1, "length": 2.5, "loop": true }, { "file": "mono.wav" } ],
                      "plugins": [ { "path": "PROBE", "state": "quarter.state", "params": { "gain": 0.5, "report": "beats" },
                                     "automation": { "gain": [[0, 0.25], [2, 0.75], [2, 0.5]] } } ] },
                    { "name": "Two", "clips": [ { "file": "click44.wav", "at": 3 } ] } ],
                "master": { "gain": -1.5, "plugins": [ { "path": "PROBE_B", "params": { "delay": "64" } } ] } })";

            const auto original = dawbox::Scenario::parse (everything.replace ("PROBE_B", DAWBOX_PROBE_B).replace ("PROBE", DAWBOX_PROBE_A), folder);
            const auto written = original.toJson (folder);
            const auto reread = dawbox::Scenario::parse (written, folder);

            expect (written.contains ("\"file\": \"noise.wav\""), "files beside the scenario are written relative to it");
            expectEquals (reread.toJson (folder), written, "writing it again changes nothing");

            const auto first = dawbox::render (original);
            const auto second = dawbox::render (reread);
            expectEquals (second.audio.getNumSamples(), first.audio.getNumSamples());

            for (int channel = 0; channel < 2; ++channel)
                expectSamples (second.audio, channel, 0, first.audio.getNumSamples(),
                               [&] (int k) { return first.audio.getSample (channel, k); }, 0.0f, "renders identically");
        }

        beginTest ("Live: saving writes a scenario, with each plugin's state, that renders what was playing");
        {
            dawbox::Controller controller;
            controller.handle (opening ("state.json", R"({ "tracks": [ { "name": "Noise", "clips": [ { "file": "noise.wav" } ],
                "plugins": [ { "path": "PROBE", "state": "quarter.state", "params": { "gain": 0.5 } } ] } ] })"));

            controller.handle (command (R"({ "do": "setGain", "track": 0, "gain": -6.0206 })"));
            controller.handle (command (R"({ "do": "saveAs", "path": "FOLDER/saved/copy.json" })"));

            const auto saved = folder.getChildFile ("saved/copy.json");
            expect (saved.existsAsFile(), "the scenario is written");
            expect (folder.getChildFile ("saved/copy-1-1.state").existsAsFile(), "and the plugin's state beside it");
            expect (controller.getFile() == saved, "the session is now that file");
            expect (! static_cast<bool> (controller.getState()["unsaved"]), "with nothing unsaved");

            // The state's quarter, the Gain parameter's half and the fader's half: a sixteenth.
            const auto rendered = dawbox::render (dawbox::Scenario::load (saved));
            expectNoise (rendered.audio, 0, beat, 0.0625f, 0.5f, 1.0e-6f, "rendered from the saved file");

            dawbox::Controller reopened;
            reopened.handle (command (R"({ "do": "open", "path": "FOLDER/saved/copy.json" })"));
            reopened.handle (command (R"({ "do": "play" })"));
            expectNoise (pump (reopened, 4096), 0, 4096, 0.0625f, 0.5f, 1.0e-6f, "played from the saved file");
        }

        beginTest ("Live: reload takes the file as it is on disk now");
        {
            dawbox::Controller controller;
            controller.handle (opening ("reload.json", R"({ "tracks": [ { "clips": [ { "file": "noise.wav" } ] } ] })"));
            controller.handle (command (R"({ "do": "setGain", "track": 0, "gain": -20 })"));

            // Someone else rewrites the file, as an agent editing the scenario would.
            folder.getChildFile ("reload.json").replaceWithText (R"({ "tracks": [ { "gain": -6.0206, "clips": [ { "file": "noise.wav" } ] } ] })");
            controller.handle (command (R"({ "do": "reload" })"));
            controller.handle (command (R"({ "do": "play" })"));

            expectNoise (pump (controller, 4096), 0, 4096, 0.5f, 0.5f, 1.0e-5f, "the file's gain, not the unsaved one");
            expect (! static_cast<bool> (controller.getState()["unsaved"]), "nothing unsaved after a reload");
        }

        beginTest ("Live: a new session has no file, so save needs a path");
        {
            dawbox::Controller controller;
            controller.handle (opening ("reload.json", R"({ "tracks": [ { "clips": [ { "file": "noise.wav" } ] } ] })"));
            controller.handle (command (R"({ "do": "new" })"));

            expectEquals (controller.getState()["tracks"].size(), 0);
            expectEquals (controller.getState()["name"].toString(), juce::String ("Untitled"));
            expectCommandFails (controller, R"({ "do": "save" })", "saveAs");
            expectCommandFails (controller, R"({ "do": "reload" })", "nothing to reload");
        }
    }

    void ownPluginFolder()
    {
        beginTest ("dawbox's own plugin folder holds builds side by side under labels");
        {
            const auto plugins = folder.getChildFile ("Plugins");
            ::setenv ("DAWBOX_PLUGINS", plugins.getFullPathName().toRawUTF8(), 1);

            expect (dawbox::pluginFolder() == plugins, "the folder can be moved for testing");
            expect (dawbox::listInstalledPlugins().empty(), "and starts empty");

            const auto everyday = dawbox::installPlugin (juce::File (DAWBOX_PROBE_A), {});
            const auto labelled = dawbox::installPlugin (juce::File (DAWBOX_PROBE_B), "other build");

            const auto installed = dawbox::listInstalledPlugins();
            expectEquals (static_cast<int> (installed.size()), 2);
            expectEquals (installed[0].name, juce::String ("Probe"));
            expectEquals (installed[0].label, juce::String());
            expectEquals (installed[1].label, juce::String ("other build"));
            expect (installed[0].path == everyday && installed[1].path == labelled, "listed where they were put");

            // Build 1 writes 1 into its right channel, build 2 writes 2.
            const auto result = play (juce::String (R"({ "render": { "beats": 1 }, "tracks": [
                { "plugins": [ { "path": "EVERYDAY", "params": { "report": "build" } } ] },
                { "plugins": [ { "path": "LABELLED", "params": { "report": "build" } } ] } ] })")
                                          .replace ("EVERYDAY", everyday.getFullPathName())
                                          .replace ("LABELLED", labelled.getFullPathName()));
            expectSamples (result.audio, 1, 0, beat, [] (int) { return 3.0f; }, 0.0f, "each copy is the build it was made from");

            dawbox::Controller controller;
            expectEquals (controller.getState()["available"].size(), 2, "the window is offered both");
            expectEquals (controller.getState()["available"][1]["label"].toString(), juce::String ("other build"));

            try
            {
                dawbox::installPlugin (juce::File (DAWBOX_PROBE_A), "a/b");
                expect (false, "a label with a slash should be refused");
            }
            catch (const dawbox::Failure&)
            {
                expect (true);
            }

            ::unsetenv ("DAWBOX_PLUGINS");
        }

       #if JUCE_LINUX
        beginTest ("On Linux the plugin folder is kept in ~/.config");
        {
            const auto home = folder.getChildFile ("home");
            const auto usualPlugins = setEnvironment ("DAWBOX_PLUGINS", {});
            const auto usualHome = setEnvironment ("HOME", home.getFullPathName());

            expectEquals (dawbox::pluginFolder().getFullPathName(), home.getChildFile (".config/dawbox/Plugins").getFullPathName());

            setEnvironment ("HOME", usualHome);
            setEnvironment ("DAWBOX_PLUGINS", usualPlugins);
        }
       #endif
    }

private:
    juce::File folder;
    juce::AudioBuffer<float> noise;
};

} // namespace

//==============================================================================
int main()
{
    // Hosted plugins expect JUCE's message thread to exist.
    const juce::ScopedJuceInitialiser_GUI juceInitialiser;

    EngineTests tests;
    juce::UnitTestRunner runner;
    runner.setAssertOnFailure (false);
    runner.runTests ({ &tests });

    int failures = 0;

    for (int i = 0; i < runner.getNumResults(); ++i)
        failures += runner.getResult (i)->failures;

    std::cout << (failures == 0 ? "All tests passed" : juce::String (failures) + " check(s) FAILED") << "\n";
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
