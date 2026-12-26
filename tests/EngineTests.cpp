// Tests for the engine, run as `ctest --preset dev`.
//
// Each test renders a small scenario and checks the audio that comes out,
// usually sample by sample. Most of them go through Probe (probe/Probe.cpp), a
// VST3 that writes what its host tells it into its right channel, or through
// ProbeSynth, an instrument that writes the notes it is holding.
//
// Unless a scenario says otherwise it is 48 kHz at 120 bpm, which makes a beat
// exactly 24,000 samples.

#include <engine/AudioFile.h>
#include <engine/Controller.h>
#include <engine/Engine.h>
#include <engine/PluginFolder.h>
#include <engine/PluginLoader.h>

#include <juce_events/juce_events.h>

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <map>
#include <thread>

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
        notes();
        controllers();
        instruments();
        noteMistakes();
        sideBySide();
        streaming();
        files();
        mistakes();
        liveTransport();
        liveMixer();
        audition();
        liveChanges();
        liveSidechains();
        liveNotes();
        liveNoteChanges();
        liveKeys();
        liveNewNotes();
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
    // Notes and controllers. ProbeSynth writes the numbers of the notes it is
    // holding into the left channel, added together, and into the right their
    // velocities, or whatever its Report parameter chooses.

    /** A track of these clips, played by ProbeSynth. `rest` is added to the track as written. */
    static juce::String synthTrack (const juce::String& clips, const juce::String& params = {}, const juce::String& rest = {})
    {
        return R"({ "name": "Synth", )" + rest + R"( "clips": [ )" + clips + R"( ],
            "plugins": [ { "path": "PROBE_SYNTH", "params": { )" + params + " } } ] }";
    }

    /** The same, as the only track of a scenario. */
    dawbox::RenderResult playNotes (const juce::String& clips, const juce::String& scenarioRest, const juce::String& params = {}) const
    {
        return play ("{ " + scenarioRest + R"(, "tracks": [ )" + synthTrack (clips, params) + " ] }");
    }

    /** ProbeSynth playing nothing but these controllers, with one of them written into its right channel. */
    dawbox::RenderResult playControllers (const juce::String& lanes, const juce::String& report, const juce::String& scenarioRest) const
    {
        return play ("{ " + scenarioRest + R"(, "tracks": [ )"
                     + synthTrack ({}, R"("report": ")" + report + R"(")", R"("controllers": { )" + lanes + " },") + " ] }");
    }

    struct Held
    {
        int value;
        double from, to;  // in beats of the result
    };

    /** Checks a whole channel: at every sample, the sum of the values of the notes held there. */
    void expectHeld (const juce::AudioBuffer<float>& audio, int channel, const std::vector<Held>& held, const juce::String& what)
    {
        expectSamples (audio, channel, 0, audio.getNumSamples(), [&] (int k)
        {
            int sum = 0;

            for (const auto& note : held)
                sum += k >= std::llround (note.from * beat) && k < std::llround (note.to * beat) ? note.value : 0;

            return sum;
        }, 0.0f, what);
    }

    /** Checks a whole channel: these counts at these samples, and nothing anywhere else. */
    void expectCounts (const juce::AudioBuffer<float>& audio, int channel, const std::map<int, int>& counts, const juce::String& what)
    {
        expectSamples (audio, channel, 0, audio.getNumSamples(), [&] (int k)
        {
            const auto found = counts.find (k);
            return found != counts.end() ? found->second : 0;
        }, 0.0f, what);
    }

    void notes()
    {
        beginTest ("A note is held from its start to its end, to the sample, at its velocity");
        {
            // The odd block size puts both ends of the note inside blocks.
            const auto result = playNotes (R"({ "at": 0.5, "notes": [ { "note": 60, "at": 0.1, "length": 0.35, "velocity": 37 } ] })",
                                           R"("blockSize": 441, "render": { "beats": 2 })");

            expectHeld (result.audio, 0, { { 60, 0.6, 0.95 } }, "the note");
            expectHeld (result.audio, 1, { { 37, 0.6, 0.95 } }, "its velocity");
        }

        beginTest ("A note can be named or numbered, and what is left out has a default");
        {
            const auto result = playNotes (R"({ "notes": [ { "note": "C3" }, { "note": 61, "at": 1 }, { "note": "C#3", "at": 2 }, { "note": "Db3", "at": 3 },
                { "note": "C-2", "at": 4 }, { "note": "G8", "at": 5 }, { "note": "b2", "at": 6 }, { "note": "Bb-1", "at": 7 }, { "note": "Cb3", "at": 8 } ] })",
                                           R"("render": { "beats": 10 })");

            expectHeld (result.audio, 0, { { 60, 0, 1 }, { 61, 1, 4 }, { 0, 4, 5 }, { 127, 5, 6 }, { 59, 6, 7 }, { 22, 7, 8 }, { 59, 8, 9 } }, "the notes, a beat each");
            expectHeld (result.audio, 1, { { 100, 0, 9 } }, "at velocity 100");
        }

        beginTest ("Notes sound together, and each ends at its own time");
        {
            const auto result = playNotes (R"({ "notes": [ { "note": 60, "length": 2 }, { "note": 64, "at": 0.5 } ] }, { "at": 1, "notes": [ { "note": 67, "length": 2 } ] })",
                                           R"("render": { "beats": 4 })");

            expectHeld (result.audio, 0, { { 60, 0, 2 }, { 64, 0.5, 1.5 }, { 67, 1, 3 } }, "three notes from two clips");
        }

        beginTest ("A note that starts while the same one is held ends it, and is not cut off by its end");
        {
            const juce::String clip = R"({ "notes": [ { "note": 60, "length": 2 }, { "note": 60, "at": 1, "length": 1.5, "velocity": 50 } ] })";
            const juce::String threeBeats = R"("render": { "beats": 3 })";

            const auto result = playNotes (clip, threeBeats);
            expectHeld (result.audio, 0, { { 60, 0, 2.5 } }, "held to the end of the second");
            expectHeld (result.audio, 1, { { 100, 0, 1 }, { 50, 1, 2.5 } }, "which takes over at its own velocity");

            expectCounts (playNotes (clip, threeBeats, R"("report": "noteOns")").audio, 1, { { 0, 1 }, { beat, 1 } }, "the note-ons");
            expectCounts (playNotes (clip, threeBeats, R"("report": "noteOffs")").audio, 1, { { beat, 1 }, { 5 * beat / 2, 1 } }, "the note-offs");
        }

        beginTest ("A note that ends where the same one starts is let go before it is pressed again, whichever is written first");
        {
            const juce::String clip = R"({ "notes": [ { "note": 60, "at": 1 }, { "note": 60 } ] })";

            expectHeld (playNotes (clip, R"("render": { "beats": 3 })").audio, 0, { { 60, 0, 2 } }, "both notes");
            expectCounts (playNotes (clip, R"("render": { "beats": 3 })", R"("report": "messages")").audio, 1,
                          { { 0, 1 }, { beat, 2 }, { 2 * beat, 1 } }, "the messages");
        }

        beginTest ("A note that ends where another starts is let go first, so a melody never has two keys down");
        {
            const auto result = playNotes (R"({ "notes": [ { "note": 67 }, { "note": 60, "at": 1 }, { "note": 72, "at": 2 } ] })", R"("tempo": 120)", R"("report": "keysDown")");
            expectSamples (result.audio, 1, 0, 3 * beat, [] (int) { return 1; }, 0.0f, "three notes in a row");
        }

        beginTest ("Without a length, a clip of notes ends with the last of them, and so does the render");
        {
            const auto result = playNotes (R"({ "at": 1, "notes": [ { "note": 60, "length": 2.5 }, { "note": 64, "at": 1 } ] })", R"("tempo": 120)");
            expectEquals (result.audio.getNumSamples(), 7 * beat / 2);
            expectHeld (result.audio, 0, { { 60, 1, 3.5 }, { 64, 2, 3 } }, "the notes");
        }

        beginTest ("A clip's length cuts its notes off");
        {
            const juce::String clip = R"({ "at": 1, "length": 2, "notes": [ { "note": 60, "at": 1, "length": 4 }, { "note": 64, "at": 2 } ] })";

            expectEquals (playNotes (clip, R"("tempo": 120)").audio.getNumSamples(), 3 * beat, "the render ends with the clip");
            expectHeld (playNotes (clip, R"("render": { "beats": 5 })").audio, 0, { { 60, 2, 3 } }, "nothing sounds past it");
        }

        beginTest ("A looped clip of notes goes round every so many beats, for its length and no longer");
        {
            const juce::String pattern = R"("loop": 2, "notes": [ { "note": 60, "length": 0.5 }, { "note": 64, "at": 1.5 } ] })";

            const auto result = playNotes (R"({ "at": 1, "length": 5, )" + pattern, R"("blockSize": 441, "render": { "beats": 8 })");
            expectHeld (result.audio, 0, { { 60, 1, 1.5 }, { 64, 2.5, 3 }, { 60, 3, 3.5 }, { 64, 4.5, 5 }, { 60, 5, 5.5 } }, "two and a half times round");

            const auto forever = playNotes ("{ " + pattern, R"("render": { "from": 100, "beats": 4 })");
            expectHeld (forever.audio, 0, { { 60, 0, 0.5 }, { 64, 1.5, 2 }, { 60, 2, 2.5 }, { 64, 3.5, 4 } }, "still going round at beat 100");
        }

        beginTest ("A looped clip never drifts, at a tempo where a beat is not a whole number of samples");
        {
            const auto samplesPerBeat = 48000.0 * 60.0 / 97.0;
            const auto result = playNotes (R"({ "loop": 0.75, "notes": [ { "note": 60, "length": 0.5 } ] })", R"("tempo": 97, "blockSize": 441, "render": { "beats": 24 })");

            expectSamples (result.audio, 0, 0, result.audio.getNumSamples(), [&] (int k)
            {
                for (int pass = juce::jmax (0, static_cast<int> (k / samplesPerBeat / 0.75) - 1); pass < 32; ++pass)
                    if (k < std::llround ((pass + 1) * 0.75 * samplesPerBeat))
                        return k >= std::llround (pass * 0.75 * samplesPerBeat) && k < std::llround ((pass * 0.75 + 0.5) * samplesPerBeat) ? 60 : 0;

                return 0;
            }, 0.0f, "thirty-two times round");
        }

        beginTest ("At the end of the loop held notes are let go, and those under way at its start are played from there");
        {
            const juce::String clip = R"({ "notes": [ { "note": 60, "at": 0.5 }, { "note": 64, "at": 1, "length": 0.25 }, { "note": 62, "at": 2.5 } ] })";
            const juce::String looped = R"("blockSize": 441, "loop": [1, 3], "render": { "beats": 7, "tail": 0.25 })";

            const auto result = playNotes (clip, looped);
            expectHeld (result.audio, 0, { { 60, 0.5, 1.5 }, { 64, 1, 1.25 }, { 62, 2.5, 3 }, { 60, 3, 3.5 }, { 64, 3, 3.25 }, { 62, 4.5, 5 }, { 60, 5, 5.5 }, { 64, 5, 5.25 }, { 62, 6.5, 7 } },
                        "up to the loop's end, then twice round it");

            // 62 is let go exactly where the loop jumps, and once more where the render stops.
            expectCounts (playNotes (clip, looped, R"("report": "noteOffs")").audio, 1,
                          { { 5 * beat / 4, 1 }, { 3 * beat / 2, 1 }, { 3 * beat, 1 }, { 13 * beat / 4, 1 }, { 7 * beat / 2, 1 }, { 5 * beat, 1 },
                            { 21 * beat / 4, 1 }, { 11 * beat / 2, 1 }, { 7 * beat, 1 } }, "one note-off for each note");
        }

        beginTest ("A note held longer than the loop is struck again each time round");
        {
            const juce::String clip = R"({ "notes": [ { "note": 60, "length": 8 } ] })";
            const juce::String looped = R"("blockSize": 441, "loop": [2, 4], "render": { "beats": 8 })";

            expectHeld (playNotes (clip, looped).audio, 0, { { 60, 0, 8 } }, "held throughout");
            expectCounts (playNotes (clip, looped, R"("report": "messages")").audio, 1, { { 0, 1 }, { 4 * beat, 2 }, { 6 * beat, 2 } }, "let go and struck where the loop jumps");
        }

        beginTest ("When the transport stops, held notes are let go and the tail is without them");
        {
            const juce::String clip = R"({ "notes": [ { "note": 60, "length": 8 }, { "note": 64, "at": 2 } ] })";
            const juce::String stopped = R"("blockSize": 441, "render": { "beats": 1, "tail": 1 })";

            const auto result = playNotes (clip, stopped);
            expectEquals (result.audio.getNumSamples(), 3 * beat);
            expectHeld (result.audio, 0, { { 60, 0, 1 } }, "held until the stop");
            expectCounts (playNotes (clip, stopped, R"("report": "messages")").audio, 1, { { 0, 1 }, { beat, 1 } }, "one message for each end of it");
        }

        beginTest ("A note under way where playback starts is played from there to its end, at its velocity");
        {
            // At beat 1.5: 60 is under way, 61 ends there, 62 starts there, and
            // 63 was struck twice, the second time for less long than the first.
            const juce::String clip = R"({ "notes": [ { "note": 60, "length": 3, "velocity": 37 }, { "note": 61, "at": 0.5 }, { "note": 62, "at": 1.5, "velocity": 1 },
                                                      { "note": 63, "length": 4 }, { "note": 63, "at": 0.5, "length": 0.5 } ] })";
            const juce::String fromInside = R"("blockSize": 441, "render": { "from": 1.5, "beats": 3 })";

            const auto result = playNotes (clip, fromInside);
            expectHeld (result.audio, 0, { { 60, 0, 1.5 }, { 62, 0, 1 } }, "the two that sound there");
            expectHeld (result.audio, 1, { { 37, 0, 1.5 }, { 1, 0, 1 } }, "their velocities");
            expectCounts (playNotes (clip, fromInside, R"("report": "messages")").audio, 1, { { 0, 2 }, { beat, 1 }, { 3 * beat / 2, 1 } }, "each struck once and let go once");
        }

        beginTest ("The same goes for a looped clip, which is under way somewhere in one of its rounds");
        {
            const juce::String clip = R"({ "at": 0.5, "length": 9.25, "loop": 2, "notes": [ { "note": 60, "length": 1.5 }, { "note": 64, "at": 1, "length": 4 } ] })";

            expectHeld (playNotes (clip, R"("render": { "from": 5.25, "beats": 1.5 })").audio, 0, { { 60, 0, 0.75 }, { 64, 0.25, 1.25 }, { 60, 1.25, 1.5 } }, "in the third round, before the second note");
            expectHeld (playNotes (clip, R"("render": { "from": 9.625, "beats": 1 })").audio, 0, { { 60, 0, 0.125 }, { 64, 0, 0.125 } }, "in the last, which the clip's length cuts off");
        }

        beginTest ("Notes and controllers come out the same whatever the block size");
        {
            const auto scenario = [] (int blockSize, const juce::String& report)
            {
                return R"({ "tempo": 97, "loop": [0.7, 3.1], "render": { "beats": 6, "tail": 0.1 }, "blockSize": )" + juce::String (blockSize) + R"(, "tracks": [ )"
                     + synthTrack (R"({ "loop": 0.9, "notes": [ { "note": 60, "length": 0.3 }, { "note": 60, "at": 0.2, "length": 0.4 }, { "note": 64, "at": 0.5, "length": 0.4 } ] },
                                      { "at": 1.3, "notes": [ { "note": 67, "length": 3 } ] })",
                                   R"("delay": "100", "report": ")" + report + R"(")",
                                   R"("controllers": { "pitchBend": [[0, -1], [2, 1], [2, 0]], "1": [[1, 0], [1.5, 127]], "64": [[0, 127], [1.1, 0]] },)") + " ] }";
            };

            for (const auto& report : { "input", "messages", "bend", "pedal" })
            {
                const auto expected = play (scenario (512, report));
                expect (expected.audio.getMagnitude (1, 0, expected.audio.getNumSamples()) > 0.0f, "there is something to compare");

                for (const auto blockSize : { 31, 441, 8192 })
                {
                    const auto result = play (scenario (blockSize, report));

                    for (int channel = 0; channel < 2; ++channel)
                        expectSamples (result.audio, channel, 0, expected.audio.getNumSamples(), [&] (int k) { return expected.audio.getSample (channel, k); },
                                       0.0f, juce::String (report) + " in blocks of " + juce::String (blockSize));
                }
            }
        }

        beginTest ("A scenario with notes and controllers written back out reads the same");
        {
            const auto original = dawbox::Scenario::parse (withProbes (R"({ "loop": [0, 2], "render": { "beats": 6, "tail": 0.1 }, "tracks": [ )"
                + synthTrack (R"({ "at": 0.25, "length": 1.5, "loop": 0.5, "notes": [ { "note": "Bb-1", "at": 0.25, "length": 0.125, "velocity": 1 }, { "note": 60 } ] },
                                 { "notes": [ { "note": "G8", "length": 0.5 } ] }, { "file": "noise.wav" })",
                              R"("report": "bend")",
                              R"("controllers": { "pitchBend": [[0, -0.25], [1, 0.75], [1, 0]], "pressure": [[0, 3]], "64": [[0, 127], [1, 0]] },)") + " ] }"), folder);

            const auto written = original.toJson (folder);
            const auto reread = dawbox::Scenario::parse (written, folder);

            expect (written.contains ("\"note\": \"A#-1\"") && written.contains ("\"loop\": 0.5"), "the notes are written");
            expect (written.contains ("\"pitchBend\"") && written.contains ("\"pressure\"") && written.contains ("\"64\""), "and the controllers");
            expectEquals (reread.toJson (folder), written, "writing it again changes nothing");

            const auto first = dawbox::render (original);
            const auto second = dawbox::render (reread);
            expect (first.audio.getMagnitude (0, 0, first.audio.getNumSamples()) > 100.0f, "it plays");

            for (int channel = 0; channel < 2; ++channel)
                expectSamples (second.audio, channel, 0, first.audio.getNumSamples(), [&] (int k) { return first.audio.getSample (channel, k); }, 0.0f, "renders identically");
        }
    }

    void controllers()
    {
        beginTest ("A controller moves in a straight line between points, and holds before the first and after the last");
        {
            // It is looked at every 64 samples. Both points fall on one of those.
            const auto result = playControllers (R"("1": [[1, 20], [2, 127]])", "modWheel", R"("blockSize": 441, "render": { "beats": 3 })");

            expectSamples (result.audio, 1, 0, 3 * beat, [] (int k)
            {
                const auto place = juce::jlimit (0.0, 1.0, (k / 64 * 64 - beat) / static_cast<double> (beat));
                return std::round (20.0 + 107.0 * place);
            }, 0.0f, "the mod wheel");
        }

        beginTest ("Two points on one beat make a controller jump, on that very sample");
        {
            // Sample 2400 is not one of every 64.
            const auto result = playControllers (R"("1": [[0.1, 10], [0.1, 90]])", "modWheel", R"("blockSize": 441, "render": { "beats": 1 })");
            expectSamples (result.audio, 1, 0, beat, [] (int k) { return k < 2400 ? 10 : 90; }, 0.0f, "the jump");
        }

        beginTest ("The pitch bend goes from -1 to 1, and pressure is a controller too");
        {
            const juce::String lanes = R"("pitchBend": [[0, 0], [1, 0], [1, 1], [2, 1], [2, -1]], "pressure": [[0, 5], [1, 5], [1, 127]])";

            expectSamples (playControllers (lanes, "bend", R"("render": { "beats": 3 })").audio, 1, 0, 3 * beat,
                           [] (int k) { return k < beat ? 8192 : k < 2 * beat ? 16383 : 0; }, 0.0f, "the middle, all the way up, all the way down");
            expectSamples (playControllers (lanes, "pressure", R"("render": { "beats": 3 })").audio, 1, 0, 3 * beat,
                           [] (int k) { return k < beat ? 5 : 127; }, 0.0f, "the pressure");
        }

        beginTest ("A pedal jumps at each point instead of moving between them, and comes up when the transport stops");
        {
            // It is sent one sample late: see the next test.
            const auto result = playControllers (R"("64": [[0, 127], [1.5, 0], [2, 100]])", "pedal", R"("render": { "beats": 3, "tail": 0.5 })");
            expectSamples (result.audio, 1, 0, 4 * beat, [] (int k) { return k < 1 ? -1 : k <= 3 * beat / 2 ? 127 : k <= 2 * beat ? 0 : k < 3 * beat ? 100 : 0; },
                           0.0f, "the pedal");
        }

        beginTest ("A pedal goes down after the notes that end there, also where the loop goes back to its start");
        {
            // Blocks of one sample, for a moment, to carry it over a block's end.
            for (const auto blockSize : { 1, 441 })
            {
                const auto scenario = [&] (const juce::String& report)
                {
                    return R"({ "tempo": 960, "blockSize": )" + juce::String (blockSize) + R"(, "loop": [0, 2], "render": { "beats": 4 }, "tracks": [ )"
                         + synthTrack (R"({ "notes": [ { "note": 60 }, { "note": 62, "at": 1 } ] })", R"("report": ")" + report + R"(")",
                                       R"("controllers": { "64": [[0, 127], [0.5, 0], [1, 127], [1.5, 0]] },)") + " ] }";
                };

                // At this tempo a beat is 3000 samples.
                expectCounts (play (scenario ("noteOffs")).audio, 1, { { 3000, 1 }, { 6000, 1 }, { 9000, 1 } }, "the notes end");
                expectSamples (play (scenario ("pedal")).audio, 1, 1, 11999, [] (int k) { return (k - 1) % 3000 < 1500 ? 127 : 0; }, 0.0f, "the pedal, a sample later");
            }
        }

        beginTest ("Controllers other than pedals stay where they are when the transport stops");
        {
            const auto result = playControllers (R"("1": [[0, 40]])", "modWheel", R"("render": { "beats": 1, "tail": 0.5 })");
            expectSamples (result.audio, 1, 0, 2 * beat, [] (int) { return 40; }, 0.0f, "the mod wheel");
        }

        beginTest ("Playback that starts in the middle starts with every controller where it should be");
        {
            const auto result = playControllers (R"("1": [[0, 0], [4, 100]])", "modWheel", R"("render": { "from": 1, "beats": 1 })");
            expectSamples (result.audio, 1, 0, 1, [] (int) { return 25; }, 0.0f, "the first sample");
        }

        beginTest ("Controllers follow the transport round the loop, and are sent only when they change");
        {
            const juce::String lanes = R"("1": [[0, 10], [1, 10], [1, 80]], "11": [[0, 64]])";
            const juce::String looped = R"("blockSize": 441, "loop": [0, 2], "render": { "beats": 6 })";

            expectSamples (playControllers (lanes, "modWheel", looped).audio, 1, 0, 6 * beat, [] (int k) { return k % (2 * beat) < beat ? 10 : 80; }, 0.0f, "three times round");
            expectCounts (playControllers (lanes, "messages", looped).audio, 1,
                          { { 0, 2 }, { beat, 1 }, { 2 * beat, 1 }, { 3 * beat, 1 }, { 4 * beat, 1 }, { 5 * beat, 1 } }, "the messages");
        }

        beginTest ("A controller on the same sample as a note reaches the plugin with it");
        {
            const auto result = play (R"({ "render": { "beats": 2 }, "tracks": [ )"
                                      + synthTrack (R"({ "at": 0.3, "notes": [ { "note": 60 } ] })", R"("report": "modWheel")", R"("controllers": { "1": [[0.3, 0], [0.3, 99]] },)") + " ] }");

            expectHeld (result.audio, 0, { { 60, 0.3, 1.3 } }, "the note");
            expectHeld (result.audio, 1, { { 99, 0.3, 2 } }, "the controller");
        }
    }

    void instruments()
    {
        const juce::String clip = R"({ "at": 0.5, "notes": [ { "note": 60 } ] })";

        beginTest ("Notes go to the first plugin on the track that takes MIDI, and the plugins after it work on its sound");
        {
            const auto result = play (R"({ "render": { "beats": 2 }, "tracks": [ { "gain": -6.0206, "clips": [ )" + clip + R"( ], "plugins": [
                { "path": "PROBE" }, { "path": "PROBE_SYNTH" }, { "path": "PROBE", "params": { "gain": 0.5 } } ] } ] })");

            expectSamples (result.audio, 0, 0, 2 * beat, [] (int k) { return k >= beat / 2 && k < 3 * beat / 2 ? 15.0f : 0.0f; }, 1.0e-4f, "halved by the plugin and again by the fader");
            expectEquals (static_cast<int> (result.plugins.size()), 3);
            expect (! result.plugins[0].playsMidi && result.plugins[1].playsMidi && ! result.plugins[2].playsMidi, "the report says which plugin plays them");
        }

        beginTest ("Only one plugin is sent the notes, and an instrument after it is heard in its place");
        {
            const auto result = play (R"({ "render": { "beats": 2 }, "tracks": [ { "name": "Keys", "clips": [ )" + clip + R"( ], "plugins": [
                { "path": "PROBE_SYNTH" }, { "path": "PROBE_SYNTH" } ] } ] })");

            expectSilence (result.audio, 0, 2 * beat, "the second instrument, which has nothing to play");
            expect (result.warnings.joinIntoString (" ").contains ("ProbeSynth on Keys takes no audio in"), "a warning mentions it");
        }

        beginTest ("Audio on an instrument's track is not heard, and the report says so");
        {
            const auto result = play (R"({ "render": { "beats": 2 }, "tracks": [ )" + synthTrack (clip + R"(, { "file": "noise.wav" })") + " ] }");
            expectHeld (result.audio, 0, { { 60, 0.5, 1.5 } }, "the note alone");
            expect (result.warnings.joinIntoString (" ").contains ("ProbeSynth on Synth takes no audio in"), "a warning mentions it");

            expect (playNotes (clip, R"("tempo": 120)").warnings.isEmpty(), "with only notes there is nothing to say");
        }

        beginTest ("An instrument is told about the transport, and tracks of notes and of audio line up");
        {
            const auto position = playNotes (clip, R"("render": { "from": 1, "beats": 1 })", R"("report": "samples")");
            expectSamples (position.audio, 1, 0, beat, [] (int k) { return beat + k; }, 0.0f, "the position");

            // The noise waits for the instrument, which answers 100 samples late.
            const auto result = play (R"({ "blockSize": 441, "render": { "beats": 2 }, "tracks": [ )" + synthTrack (clip, R"("delay": "100")", R"("pan": -1,)")
                                      + R"(, { "pan": 1, "clips": [ { "file": "noise.wav", "at": 0.5 } ] } ] })");

            expectEquals (result.latencySamples, 100);
            expectHeld (result.audio, 0, { { 60, 0.5, 1.5 } }, "the note, on the left");
            expectOneBeatOfNoise (result.audio, 1, 1, beat / 2, "the noise, on the right");
        }

        beginTest ("Notes wait for the sound that reaches their plugin late");
        {
            // Through a loop, so that what waits is carried over the jump.
            const auto result = play (R"({ "blockSize": 441, "loop": [0, 1], "render": { "beats": 3, "tail": 0.1 }, "tracks": [ { "clips": [ { "notes": [ { "note": 60, "at": 0.5 } ] } ],
                "plugins": [ { "path": "PROBE", "params": { "delay": "700" } }, { "path": "PROBE_SYNTH", "params": { "delay": "50" } } ] } ] })");

            expectEquals (result.latencySamples, 750);
            expectHeld (result.audio, 0, { { 60, 0.5, 1 }, { 60, 1.5, 2 }, { 60, 2.5, 3 } }, "each where it is written");
        }

        beginTest ("An instrument with a sidechain input and no other is fed there, lined up with its notes");
        {
            for (const auto kickLate : { 0, 100 })
            {
                const auto result = play (R"({ "blockSize": 441, "render": { "beats": 3 }, "tracks": [
                    { "name": "Kick", "gain": -120, "clips": [ { "file": "noise.wav", "at": 1 } ], "plugins": [ { "path": "PROBE", "params": { "delay": ")" + juce::String (kickLate) + R"(" } } ] },
                    { "clips": [ )" + clip + R"( ], "plugins": [ { "path": "PROBE_SYNTH", "sidechain": "Kick", "params": { "report": "sidechainRight", "delay": "50" } } ] } ] })");

                expectEquals (result.latencySamples, kickLate + 50);
                expectHeld (result.audio, 0, { { 60, 0.5, 1.5 } }, "the note, with Kick " + juce::String (kickLate) + " late");
                expectOneBeatOfNoise (result.audio, 1, 1, beat, "the sidechain, with Kick " + juce::String (kickLate) + " late");
                expect (result.plugins[1].hasSidechainInput, "the report says it has a sidechain input");
            }

            const auto unfed = playNotes (clip, R"("render": { "beats": 2 })", R"("report": "sidechainRight")");
            expectHeld (unfed.audio, 0, { { 60, 0.5, 1.5 } }, "the note");
            expectSamples (unfed.audio, 1, 0, 2 * beat, [] (int) { return 0.0f; }, 0.0f, "nothing arrives without one");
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
            expectFailure (R"({ "render": { "beats": 1 }, "tracks": [ )" + synthTrack ({}, R"("wet": 1)") + " ] }", "It has: Gain, Report, Delay, Bypass");
        }
    }

    void noteMistakes()
    {
        const auto oneNote = [] (const juce::String& settings) { return R"({ "tracks": [ )" + synthTrack ("{ \"notes\": [ { " + settings + " } ] }") + " ] }"; };
        const auto oneClip = [] (const juce::String& settings) { return R"({ "render": { "beats": 1 }, "tracks": [ )" + synthTrack ("{ " + settings + " }") + " ] }"; };
        const auto lanes = [] (const juce::String& settings) { return R"({ "render": { "beats": 1 }, "tracks": [ )" + synthTrack ({}, {}, R"("controllers": { )" + settings + " },") + " ] }"; };

        beginTest ("Mistakes about notes are explained, naming the setting");
        {
            for (const auto& name : { "", "H3", "C", "3", "C3b", "C##3", "C3.5", "C+3", "C 3", "do" })
                expectFailure (oneNote (R"("note": ")" + juce::String (name) + R"(")"),
                               R"(tracks[0].clips[0].notes[0].note is ")" + juce::String (name) + R"(", which is not a note)");

            expectFailure (oneNote (R"("note": "G#8")"), "notes go from C-2 to G8");
            expectFailure (oneNote (R"("note": "Cb-2")"), "notes go from C-2 to G8");
            expectFailure (oneNote (R"("note": 128)"), "tracks[0].clips[0].notes[0].note is 128; it must be between 0 and 127");
            expectFailure (oneNote (R"("note": 60.5)"), "tracks[0].clips[0].notes[0].note must be a whole number");
            expectFailure (oneNote (R"("at": 1)"), R"(tracks[0].clips[0].notes[0] needs "note")");
            expectFailure (oneNote (R"("note": 60, "start": 1)"), R"(tracks[0].clips[0].notes[0] has a setting dawbox doesn't know: "start")");
            expectFailure (oneNote (R"("note": 60, "at": -1)"), "tracks[0].clips[0].notes[0].at");
            expectFailure (oneNote (R"("note": 60, "length": 0)"), "tracks[0].clips[0].notes[0].length");
            expectFailure (oneNote (R"("note": 60, "velocity": 0)"), "tracks[0].clips[0].notes[0].velocity is 0; it must be between 1 and 127");
        }

        beginTest ("Mistakes about clips of notes are explained");
        {
            expectFailure (oneClip (R"("at": 1)"), R"(tracks[0].clips[0] needs "file", for a clip of audio, or "notes")");
            expectFailure (oneClip (R"("file": "noise.wav", "notes": [ { "note": 60 } ])"), R"(tracks[0].clips[0] has both "file" and "notes")");
            expectFailure (oneClip (R"("notes": [])"), "tracks[0].clips[0].notes needs at least one note");
            expectFailure (oneClip (R"("notes": [ 60 ])"), "tracks[0].clips[0].notes[0] must be an object");
            expectFailure (oneClip (R"("notes": [ { "note": 60 } ], "loop": true)"), "tracks[0].clips[0].loop must be a number for a clip of notes");
            expectFailure (oneClip (R"("notes": [ { "note": 60 } ], "loop": 0)"), "tracks[0].clips[0].loop");
            expectFailure (oneClip (R"("notes": [ { "note": 60 } ], "loop": 0.00001)"), "tracks[0].clips[0].loop is shorter than one sample");
            expectFailure (oneClip (R"("notes": [ { "note": 60 }, { "note": 60, "at": 4 } ], "loop": 4)"), "tracks[0].clips[0].notes[1].at is 4, but the clip goes round every 4 beats");
            expectFailure (oneClip (R"("file": "noise.wav", "loop": 4)"), "tracks[0].clips[0].loop must be true or false");

            expectFailure (R"({ "tracks": [ )" + synthTrack (R"({ "loop": 4, "notes": [ { "note": 60 } ] })") + " ] }", "render.beats is needed: a looped clip");
        }

        beginTest ("Notes and controllers with nothing on the track to play them are refused");
        {
            const juce::String clips = R"("clips": [ { "file": "noise.wav" }, { "notes": [ { "note": 60 } ] } ])";

            expectFailure (R"({ "tracks": [ { "name": "Keys", )" + clips + " } ] }", "tracks[0].clips[1].notes has nothing to play it: Keys has no plugins");
            expectFailure (R"({ "tracks": [ { "name": "Keys", )" + clips + R"(, "plugins": [ { "path": "PROBE" }, { "path": "PROBE_B" } ] } ] })",
                           "tracks[0].clips[1].notes has nothing to play it: no plugin on Keys takes MIDI. It has: Probe, Probe");
            expectFailure (R"({ "render": { "beats": 1 }, "tracks": [ { "controllers": { "1": [[0, 0]] } } ] })", "tracks[0].controllers has nothing to play it");
        }

        beginTest ("Mistakes about controllers are explained");
        {
            for (const auto& name : { "120", "128", "129", "-1", "01", "modWheel", "bend" })
                expectFailure (lanes ("\"" + juce::String (name) + "\": [[0, 0]]"), R"(tracks[0].controllers has ")" + juce::String (name) + R"(", which is not a controller)");

            expectFailure (lanes (R"("1": [[0, 128]])"), "tracks[0].controllers.1[0] (the value) is 128; it must be between 0 and 127");
            expectFailure (lanes (R"("1": [[0, 0.5]])"), "tracks[0].controllers.1[0] (the value) must be a whole number");
            expectFailure (lanes (R"("1": [[0, "64"]])"), "tracks[0].controllers.1[0] (the value) must be a number");
            expectFailure (lanes (R"("pressure": [[0, -1]])"), "tracks[0].controllers.pressure[0] (the value)");
            expectFailure (lanes (R"("pitchBend": [[0, 0], [1, 2]])"), "tracks[0].controllers.pitchBend[1] (the value) is 2; it must be between -1 and 1");
            expectFailure (lanes (R"("pitchBend": [])"), "tracks[0].controllers.pitchBend needs at least one point");
            expectFailure (R"({ "master": { "controllers": { "1": [[0, 0]] } } })", R"(master has a setting dawbox doesn't know: "controllers")");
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
    void streaming()
    {
        beginTest ("Preflight and a streamed WAV agree across short blocks, a loop, latency and the tail");
        {
            const auto scenario = dawbox::Scenario::parse (withProbes (R"({
                "blockSize": 127, "loop": [0, 0.25], "render": { "beats": 0.75, "tail": 0.02 },
                "tracks": [ { "clips": [ { "file": "noise.wav" } ],
                              "plugins": [ { "path": "PROBE", "params": { "delay": "317" } } ] } ]
            })"), folder);

            const auto plan = dawbox::renderTo (scenario, {});
            expectEquals (plan.playedSamples, 18000);
            expectEquals (plan.tailSamples, 960);
            expectEquals (plan.latencySamples, 317);
            expectEquals (static_cast<int> (plan.plugins.size()), 1);

            const auto file = folder.getChildFile ("streamed.wav");
            dawbox::WavWriter writer (file, plan.sampleRate, 2);
            int next = 0;

            const auto result = dawbox::renderTo (scenario, [&] (const dawbox::RenderInfo& info, int offset, const juce::AudioBuffer<float>& block)
            {
                expectEquals (info.samples(), plan.samples());
                expectEquals (offset, next);
                expect (block.getNumSamples() > 0 && block.getNumSamples() <= plan.blockSize);
                writer.write (block);
                next += block.getNumSamples();
            });

            expectEquals (next, plan.samples());
            expectEquals (result.samples(), plan.samples());
            expect (! file.exists(), "nothing visible until the WAV is finished");
            writer.finish();

            // Abandoning a later attempt should leave that first file intact.
            {
                dawbox::WavWriter incomplete (file, plan.sampleRate, 2);
                incomplete.write (noise);
            }

            juce::StringArray warnings;
            const auto audio = dawbox::readAudioForSession (file, plan.sampleRate, warnings);
            expectEquals (audio.getNumSamples(), next);
            for (int start = 0; start < plan.playedSamples; start += 6000)
                expectNoise (audio, start, 6000, 1.0f, 1.0f, 0.0f, "latency compensated on each loop");
            expectSilence (audio, plan.playedSamples, plan.tailSamples, "the tail");
        }
    }

    void files()
    {
        beginTest ("Resampling a mono file gives the same samples on both sides");
        {
            const auto result = play (R"({ "sampleRate": 96000, "tracks": [ { "clips": [ { "file": "mono.wav" } ] } ] })");
            expectEquals (result.audio.getNumSamples(), 2000);
            expectSamples (result.audio, 1, 0, 2000, [&] (int k) { return result.audio.getSample (0, k); }, 0.0f, "right matches left");
            expect (result.audio.getMagnitude (0, 0, 2000) > 0.1f, "and is not silent");
        }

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

        beginTest ("A NUL cannot hide a second scenario in a file");
        {
            const auto path = folder.getChildFile ("joined.json");
            constexpr char joined[] = "{\"render\":{\"beats\":1}}\0{\"render\":{\"beats\":2}}";
            expect (path.replaceWithData (joined, sizeof (joined) - 1));
            dawbox::Controller controller;
            expectCommandFails (controller, R"({ "do": "open", "path": "FOLDER/joined.json" })", "NUL");

            expect (path.replaceWithText (R"({ "render": { "beats": 2 } })", true, true));
            expectEquals (dawbox::Scenario::load (path).renderBeats.value_or (0.0), 2.0, "UTF-16 still works");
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

            controller.handle (command (R"({ "do": "setLoop", "start": 1.5, "end": 2 })"));
            expectSamples (pump (controller, beat), 1, 0, beat, [] (int k) { return 3 * beat / 2 + k % (beat / 2); }, 0,
                           "moving the loop behind the playhead starts it at the new left edge");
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

        beginTest ("Live: the timeline shows a full pass of an open-ended audio clip starting after the first bar");
        {
            dawbox::Controller controller;
            controller.handle (opening ("late.json", R"({ "tracks": [ { "clips": [ { "file": "noise.wav", "at": 8, "loop": true } ] } ] })"));
            const auto state = controller.getState();
            expectEquals (static_cast<double> (state["length"]), 12.0);
            expect (state["tracks"][0]["clips"][0]["length"].isVoid(), "the clip itself still has no end");
        }

        beginTest ("Live: a conversion warning follows cached audio once per session");
        {
            dawbox::Controller controller;
            const auto add = command (R"({ "do": "addTrack", "file": "FOLDER/click44.wav" })");
            controller.handle (add);
            expect (controller.getState()["warnings"][0].toString().contains ("click44.wav"));
            controller.handle (add);
            expectEquals (controller.getState()["warnings"].size(), 1, "two tracks use the same conversion");
            controller.handle (command (R"({ "do": "setTempo", "tempo": 80 })"));
            expect (controller.getState()["warnings"][0].toString().contains ("click44.wav"));
            controller.prepare (44100.0, 512);
            expectEquals (controller.getState()["warnings"].size(), 0, "no conversion at the original sample rate");
        }

        beginTest ("Live: a failed open releases the audio it read before the error");
        {
            dawbox::Controller controller;
            const auto source = folder.getChildFile ("changed.wav");
            const juce::Time stamp (1700000000000LL);
            dawbox::writeWav (source, noise, 48000.0);
            expect (source.setLastModificationTime (stamp));
            folder.getChildFile ("broken.json").replaceWithText (R"({ "tracks": [
                { "clips": [ { "file": "changed.wav" }, { "file": "missing.wav" } ] } ] })");
            expectCommandFails (controller, R"({ "do": "open", "path": "FOLDER/broken.json" })", "missing.wav");

            // Give the replacement the same cache key and timestamp. A stale
            // entry left behind by the failed open would play for one beat.
            dawbox::writeWav (source, noise, 24000.0);
            expect (source.setLastModificationTime (stamp));
            controller.handle (command (R"({ "do": "addTrack", "file": "FOLDER/changed.wav" })"));
            expectEquals (static_cast<double> (controller.getState()["tracks"][0]["clips"][0]["sourceLength"]), 2.0);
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

    // A half-beat note at the start of a one-beat loop and another held past
    // its end, with the pedal down throughout.
    const juce::String notesScenario = R"({ "loop": [0, 1], "tracks": [ )" + synthTrack (R"({ "notes": [ { "note": 60, "length": 0.5 }, { "note": 64, "at": 0.75 } ] })",
        R"("report": "pedal")", R"("controllers": { "64": [[0, 127]] },)") + " ] }";

    void liveNotes()
    {
        const auto heldRoundTheLoop = [] (int k) { return k % beat < beat / 2 ? 60 : k % beat >= 3 * beat / 4 ? 64 : 0; };

        beginTest ("Live: notes play round the loop, and stop lets go of them and of the pedal");
        {
            dawbox::Controller controller;
            controller.handle (opening ("notes.json", notesScenario));

            const auto before = pump (controller, 1024);
            expectSamples (before, 0, 0, 1024, [] (int) { return 0; }, 0.0f, "nothing is held before play");
            expectSamples (before, 1, 0, 1024, [] (int) { return -1; }, 0.0f, "and nothing is sent");

            controller.handle (command (R"({ "do": "play" })"));
            const auto playing = pump (controller, 2 * beat + 1000, 441);
            expectSamples (playing, 0, 0, 2 * beat + 1000, heldRoundTheLoop, 0.0f, "twice round and into the third");
            expectSamples (playing, 1, 1, 2 * beat + 999, [] (int) { return 127; }, 0.0f, "the pedal is down");

            controller.handle (command (R"({ "do": "stop" })"));
            const auto stopped = pump (controller, 1024);
            expectSamples (stopped, 0, 0, 1024, [] (int) { return 0; }, 0.0f, "the note is let go");
            expectSamples (stopped, 1, 0, 1024, [] (int) { return 0; }, 0.0f, "and the pedal");

            // Playback carries on from the middle of the first note, so the
            // rest of it is played.
            controller.handle (command (R"({ "do": "play" })"));
            const auto again = pump (controller, beat);
            expectSamples (again, 0, 0, beat - 1000, [&] (int k) { return heldRoundTheLoop (1000 + k); }, 0.0f, "from where it stopped");
            expectSamples (again, 0, beat - 1000, 1000, [] (int) { return 60; }, 0.0f, "and round again");
            expectSamples (again, 1, 1, beat - 1, [] (int) { return 127; }, 0.0f, "with the pedal down again");
        }

        beginTest ("Live: moving the playhead lets go of held notes");
        {
            dawbox::Controller controller;
            controller.handle (opening ("notes.json", notesScenario));
            controller.handle (command (R"({ "do": "play" })"));
            expectSamples (pump (controller, 1024), 0, 0, 1024, [] (int) { return 60; }, 0.0f, "held");

            controller.handle (command (R"({ "do": "locate", "beat": 0.6 })"));
            expectSamples (pump (controller, 1024), 0, 0, 1024, [] (int) { return 0; }, 0.0f, "let go");
        }

        beginTest ("Live: a held note goes on when playback stops and starts, when it is moved, and when its plugin is reloaded or swapped");
        {
            // One note over eight bars, going round them.
            dawbox::Controller controller;
            controller.handle (opening ("held.json", R"({ "loop": [0, 32], "tracks": [ )"
                + synthTrack (R"({ "notes": [ { "note": 60, "length": 32, "velocity": 90 } ] })") + " ] }"));

            const auto expectStruck = [&] (const juce::String& what)
            {
                const auto played = pump (controller, 1024, 441);
                expectSamples (played, 0, 0, 1024, [] (int) { return 60; }, 0.0f, what);
                expectSamples (played, 1, 0, 1024, [] (int) { return 90; }, 0.0f, what + ", at its velocity");
            };

            controller.handle (command (R"({ "do": "play" })"));
            expectStruck ("from the start");
            controller.handle (command (R"({ "do": "stop" })"));
            expectSamples (pump (controller, 512), 0, 0, 512, [] (int) { return 0; }, 0.0f, "let go at the stop");
            controller.handle (command (R"({ "do": "play" })"));
            expectStruck ("played again, from where it stopped");
            controller.handle (command (R"({ "do": "locate", "beat": 17.3 })"));
            expectStruck ("moved");
            controller.handle (command (R"({ "do": "reloadPlugins" })"));
            expectStruck ("reloaded");
            controller.handle (command (R"({ "do": "addPlugin", "track": 0, "path": "PROBE_SYNTH" })"));
            controller.handle (command (R"({ "do": "removePlugin", "track": 0, "slot": 0 })"));
            expectStruck ("swapped");
            controller.handle (command (R"({ "do": "setTempo", "tempo": 90 })"));
            expectStruck ("at another tempo");
        }

        beginTest ("Live: notes carry on when the session changes, and at a new sample rate");
        {
            dawbox::Controller controller;
            controller.handle (opening ("notes.json", notesScenario));
            controller.handle (command (R"({ "do": "play" })"));
            pump (controller, beat / 2 + 1000);

            controller.handle (command (R"({ "do": "addTrack", "file": "FOLDER/mono.wav" })"));
            controller.handle (command (R"({ "do": "setGain", "track": 1, "gain": -120 })"));
            pump (controller, 1000);  // the fader moves
            expectSamples (pump (controller, beat, 441), 0, 0, beat, [&] (int k) { return heldRoundTheLoop (beat / 2 + 2000 + k); }, 1.0e-4f, "from the same place");

            controller.handle (command (R"({ "do": "removeTrack", "track": 1 })"));
            controller.handle (command (R"({ "do": "stop" })"));
            pump (controller, 512);
            controller.handle (command (R"({ "do": "stop" })"));
            controller.prepare (44100.0, 256);
            controller.handle (command (R"({ "do": "play" })"));

            // A beat at 120 bpm is 22,050 samples at 44.1 kHz.
            expectSamples (pump (controller, 22050, 256), 0, 0, 22050, [] (int k) { return k < 11025 ? 60 : k >= 16538 ? 64 : 0; }, 0.0f, "at the new rate");
        }

        beginTest ("Live: the instrument can't be taken away from its notes, and can be swapped for another");
        {
            dawbox::Controller controller;
            controller.handle (opening ("notes.json", notesScenario));

            expectCommandFails (controller, R"({ "do": "removePlugin", "track": 0, "slot": 0 })", "tracks[0].clips[0].notes has nothing to play it: Synth has no plugins");
            expectEquals (controller.getState()["tracks"][0]["plugins"].size(), 1, "nothing changed");

            controller.handle (command (R"({ "do": "addPlugin", "track": 0, "path": "PROBE_SYNTH" })"));
            controller.handle (command (R"({ "do": "removePlugin", "track": 0, "slot": 0 })"));
            controller.handle (command (R"({ "do": "play" })"));
            expectSamples (pump (controller, beat), 0, 0, beat, heldRoundTheLoop, 0.0f, "the new one plays them");
        }

        beginTest ("Live: the state shows a clip of notes, and saving keeps the notes and the controllers");
        {
            dawbox::Controller controller;
            controller.handle (opening ("notes.json", R"({ "loop": [0, 1], "tracks": [ )"
                + synthTrack (R"({ "notes": [ { "note": 60, "length": 0.5 }, { "note": 64, "at": 0.75 } ] }, { "at": 2, "loop": 4, "notes": [ { "note": 72 } ] })",
                              R"("report": "pedal")", R"("controllers": { "64": [[0, 127]] },)") + " ] }"));

            const auto clips = controller.getState()["tracks"][0]["clips"];
            expectEquals (clips[0]["name"].toString(), juce::String ("2 notes"));
            expectEquals (static_cast<double> (clips[0]["length"]), 1.75);
            expect (! static_cast<bool> (clips[0]["loop"]), "not looped");
            expectEquals (clips[1]["name"].toString(), juce::String ("1 note"));
            expectEquals (static_cast<double> (clips[1]["at"]), 2.0);
            expect (clips[1]["length"].isVoid() && static_cast<bool> (clips[1]["loop"]), "looped for ever");
            expectEquals (static_cast<double> (controller.getState()["length"]), 8.0, "room for its whole four-beat pattern");

            controller.handle (command (R"({ "do": "saveAs", "path": "FOLDER/saved/notes.json" })"));

            const auto written = dawbox::Scenario::load (folder.getChildFile ("saved/notes.json"));
            expectEquals (static_cast<int> (written.tracks[0].clips.size()), 2, "both clips are in the file");
            expectEquals (static_cast<int> (written.tracks[0].controllers.size()), 1, "and the controller");

            dawbox::Controller reopened;
            reopened.handle (command (R"({ "do": "open", "path": "FOLDER/saved/notes.json" })"));
            reopened.handle (command (R"({ "do": "play" })"));

            const auto played = pump (reopened, 2 * beat);
            expectSamples (played, 0, 0, 2 * beat, heldRoundTheLoop, 0.0f, "the notes, played from the saved file");
            expectSamples (played, 1, 1, 2 * beat - 1, [] (int) { return 127; }, 0.0f, "and the pedal");
        }
    }

    //==========================================================================
    // Writing notes in a session that is open.

    const juce::String longC = R"({ "note": 60, "length": 4 })";

    /** Opens a session of one clip with these notes, going round four beats,
        through ProbeSynth, which counts the messages it is sent. */
    juce::var openingNotes (const juce::String& notes, const juce::String& clipRest = {}) const
    {
        return opening ("writing.json", R"({ "loop": [0, 4], "tracks": [ )" + synthTrack ("{ " + clipRest + R"( "notes": [ )" + notes + " ] }", R"("report": "messages")") + " ] }");
    }

    juce::var settingNotes (const juce::String& notes, int track = 0, int clip = 0) const
    {
        return command (R"({ "do": "setNotes", "track": )" + juce::String (track) + R"(, "clip": )" + juce::String (clip) + R"(, "notes": [ )" + notes + " ] }");
    }

    /** A clip's notes as the state reports them. */
    static juce::String notesOf (const dawbox::Controller& controller, int track = 0, int clip = 0)
    {
        juce::StringArray notes;

        if (const auto state = controller.getState(); const auto* list = state["tracks"][track]["clips"][clip]["notes"].getArray())
            for (const auto& note : *list)
                notes.add (juce::String (static_cast<int> (note["note"])) + " at " + juce::String (static_cast<double> (note["at"]))
                           + " for " + juce::String (static_cast<double> (note["length"])) + " v" + juce::String (static_cast<int> (note["velocity"])));

        return notes.joinIntoString (", ");
    }

    /** Plays the next 4096 samples and checks that these notes are held all through them, and what was sent. */
    void expectHeldNow (dawbox::Controller& controller, int sum, const std::map<int, int>& messages, const juce::String& what)
    {
        const auto played = pump (controller, 4096, 441);
        expectSamples (played, 0, 0, 4096, [=] (int) { return sum; }, 0.0f, what);
        expectCounts (played, 1, messages, what + ": the messages");
    }

    void liveNoteChanges()
    {
        beginTest ("Live: notes changed while they play: what is still there is held on, what is gone is let go, what is new under the playhead starts");
        {
            dawbox::Controller controller;
            controller.handle (openingNotes (longC));
            controller.handle (command (R"({ "do": "play" })"));
            expectHeldNow (controller, 60, { { 0, 1 } }, "one note");

            int timesPluginsChanged = 0;
            controller.onPluginsWillChange = [&] { ++timesPluginsChanged; };

            controller.handle (settingNotes (longC + R"(, { "note": 64, "length": 4 }, { "note": 67, "length": 4 })"));
            expectHeldNow (controller, 60 + 64 + 67, { { 0, 2 } }, "a chord written over it, the first note not touched");

            controller.handle (settingNotes (longC + R"(, { "note": 65, "length": 4 }, { "note": 67, "length": 4 })"));
            expectHeldNow (controller, 60 + 65 + 67, { { 0, 2 } }, "one moved up, and the others not touched");

            controller.handle (settingNotes (longC + R"(, { "note": 65, "length": 3 }, { "note": 67, "at": 0.1, "length": 2, "velocity": 1 })"));
            expectHeldNow (controller, 60 + 65 + 67, {}, "new ends, a new start and a new velocity for notes that stay under way: nothing is sent");

            controller.handle (settingNotes (longC + R"(, { "note": 65, "at": 2 }, { "note": 67, "length": 0.25 })"));
            expectHeldNow (controller, 60, { { 0, 2 } }, "one moved ahead and one made too short");

            controller.handle (settingNotes ({}));
            expectHeldNow (controller, 0, { { 0, 1 } }, "none left");

            controller.handle (settingNotes (longC));
            expectHeldNow (controller, 60, { { 0, 1 } }, "and back");

            expectEquals (timesPluginsChanged, 0, "the plugin and its window were left alone");
            controller.onPluginsWillChange = nullptr;

            // Playback is seven stretches of 4096 in, past the start of 72. Each
            // of the rest comes once, and what is held is let go once at the end
            // of the loop, where 67 would go on.
            const auto at = 7 * 4096;
            controller.handle (settingNotes (longC + R"(, { "note": 65, "at": 2 }, { "note": 72, "at": 0.5, "length": 0.25 }, { "note": 67, "at": 3.5, "length": 4 })"));
            const auto played = pump (controller, 8 * beat - at, 441);

            const auto held = [] (int k)
            {
                const auto place = k % (4 * beat);
                return 60 + (place >= 2 * beat && place < 3 * beat ? 65 : 0) + (place >= 7 * beat / 2 ? 67 : 0)
                         + (k >= 4 * beat && place >= beat / 2 && place < 3 * beat / 4 ? 72 : 0);
            };

            expectSamples (played, 0, 0, played.getNumSamples(), [&] (int k) { return held (at + k); }, 0.0f, "to the end of the loop and once more round it");
            expectCounts (played, 1, { { 2 * beat - at, 1 }, { 3 * beat - at, 1 }, { 7 * beat / 2 - at, 1 }, { 4 * beat - at, 3 },
                                       { 9 * beat / 2 - at, 1 }, { 19 * beat / 4 - at, 1 }, { 6 * beat - at, 1 }, { 7 * beat - at, 1 }, { 15 * beat / 2 - at, 1 } },
                          "with nothing sent twice, and nothing left out");

            // The loop's end again, and the stop with it, all in one block.
            controller.handle (command (R"({ "do": "stop" })"));
            expectHeldNow (controller, 0, { { 0, 2 } }, "nothing hangs when it stops");
        }

        beginTest ("Live: notes changed just where the loop goes round are let go, and come round once");
        {
            dawbox::Controller controller;
            controller.handle (openingNotes (longC));
            controller.handle (command (R"({ "do": "play" })"));
            pump (controller, 4 * beat, 480);

            controller.handle (settingNotes (R"({ "note": 62, "length": 4 }, { "note": 64, "length": 6 })"));
            expectHeldNow (controller, 62 + 64, { { 0, 3 } }, "the old one up, the new ones down");
            const auto rest = 4 * beat - 4096 + 100;
            expectSamples (pump (controller, rest, 480), 0, 0, rest, [] (int) { return 62 + 64; }, 0.0f, "and once more round");
        }

        beginTest ("Live: a change to one note leaves alone another that has gone round the loop");
        {
            // 60 is longer than the loop, and was struck again where it went round.
            dawbox::Controller controller;
            controller.handle (opening ("writing.json", R"({ "loop": [1, 2], "tracks": [ )"
                + synthTrack (R"({ "notes": [ { "note": 60, "length": 4 }, { "note": 64, "at": 1.5, "length": 0.25 } ] })", R"("report": "messages")") + " ] }"));
            controller.handle (command (R"({ "do": "play" })"));
            pump (controller, 2 * beat + 1000);

            controller.handle (settingNotes (R"({ "note": 60, "length": 4 }, { "note": 65, "at": 1.5, "length": 0.25 })"));
            const auto played = pump (controller, beat);
            expectSamples (played, 0, 0, beat, [] (int k) { return 60 + (1000 + k >= beat / 2 && 1000 + k < 3 * beat / 4 ? 65 : 0); }, 0.0f, "the one that changed, over the one that didn't");
            expectCounts (played, 1, { { beat / 2 - 1000, 1 }, { 3 * beat / 4 - 1000, 1 }, { beat - 1000, 2 } }, "which is only struck again where the loop goes round");
        }

        beginTest ("Live: the notes of a looped clip can be changed, playing or stopped");
        {
            dawbox::Controller controller;
            controller.handle (openingNotes (R"({ "note": 60, "length": 0.5 })", R"("loop": 1, )"));
            controller.handle (command (R"({ "do": "locate", "beat": 2.25 })"));
            controller.handle (settingNotes (R"({ "note": 60, "length": 0.75 })"));
            expectHeldNow (controller, 0, {}, "nothing is sent while stopped");

            controller.handle (command (R"({ "do": "play" })"));
            expectHeldNow (controller, 60, { { 0, 1 } }, "the third time round, from its middle");

            controller.handle (settingNotes (R"({ "note": 62, "length": 0.75 })"));
            expectSamples (pump (controller, beat), 0, 0, beat, [] (int k) { return (beat / 4 + 4096 + k) % beat < 3 * beat / 4 ? 62 : 0; }, 0.0f, "changed there, and the next time round");
        }

        beginTest ("Live: changing notes never costs the sound a block, however often it is done");
        {
            // Note 1 is held throughout. Note 0, the one that changes, adds
            // nothing to what is heard, so the sound should never vary.
            dawbox::Controller controller;
            controller.handle (opening ("writing.json", R"({ "tracks": [ )"
                + synthTrack (R"({ "notes": [ { "note": 1, "length": 100000 }, { "note": 0 } ] })", R"("report": "samples")") + " ] }"));
            controller.handle (command (R"({ "do": "play" })"));

            std::atomic<bool> finished { false };
            int blocks = 0, wrong = 0;

            std::thread audio ([&]
            {
                juce::AudioBuffer<float> block (2, 64);
                float* channels[] = { block.getWritePointer (0), block.getWritePointer (1) };

                for (; ! finished.load() || blocks < 1000; ++blocks)
                {
                    controller.process (channels, 2, 64);

                    for (int k = 0; k < 64; ++k)
                        if (! juce::exactlyEqual (block.getSample (0, k), 1.0f) || ! juce::exactlyEqual (block.getSample (1, k), static_cast<float> (blocks * 64 + k)))
                            ++wrong;
                }
            });

            for (int i = 0; i < 3000; ++i)
                controller.handle (settingNotes (R"({ "note": 1, "length": 100000 }, { "note": 0, "at": )" + juce::String (i % 50) + R"(, "length": 60 })"));

            finished.store (true);
            audio.join();
            expectEquals (wrong, 0, "samples that are silent, or not in their place");
        }
    }

    void liveKeys()
    {
        beginTest ("Live: a key can be held by hand while stopped, one at a time, and let go");
        {
            dawbox::Controller controller;
            controller.handle (openingNotes (longC));

            controller.handle (command (R"({ "do": "holdKey", "track": 0, "note": 64, "velocity": 90 })"));
            expectHeldNow (controller, 64, { { 0, 1 } }, "down");
            controller.handle (command (R"({ "do": "holdKey", "track": 0, "note": 65, "velocity": 90 })"));
            expectHeldNow (controller, 65, { { 0, 2 } }, "another in its place");
            controller.handle (command (R"({ "do": "holdKey", "track": 0 })"));
            expectHeldNow (controller, 0, { { 0, 1 } }, "none");
            expect (! controller.hasUnsavedChanges(), "and that is no change to the session");

            controller.handle (command (R"({ "do": "holdKey", "track": 0, "note": 64, "velocity": 90 })"));
            expectHeldNow (controller, 64, { { 0, 1 } }, "down again");
            controller.handle (command (R"({ "do": "play" })"));
            expectHeldNow (controller, 60, { { 0, 2 } }, "playing lets go of it");
        }

        beginTest ("Live: a key held by hand while playing leaves the notes alone, and a note written there takes it over");
        {
            dawbox::Controller controller;
            controller.handle (openingNotes (longC));
            controller.handle (command (R"({ "do": "play" })"));
            expectHeldNow (controller, 60, { { 0, 1 } }, "the note");

            controller.handle (command (R"({ "do": "holdKey", "track": 0, "note": 60, "velocity": 90 })"));
            expectHeldNow (controller, 60, {}, "a key its note already has down");
            controller.handle (command (R"({ "do": "holdKey", "track": 0, "note": 64, "velocity": 90 })"));
            expectHeldNow (controller, 60 + 64, { { 0, 1 } }, "one that is free");

            controller.handle (settingNotes (longC + R"(, { "note": 64, "length": 2 })"));
            expectHeldNow (controller, 60 + 64, {}, "a note written there: it is not struck again");
            controller.handle (command (R"({ "do": "holdKey", "track": 0 })"));
            expectHeldNow (controller, 60 + 64, {}, "and the hand letting go doesn't end it");

            controller.handle (command (R"({ "do": "holdKey", "track": 0, "note": 67, "velocity": 90 })"));
            controller.handle (settingNotes (R"({ "note": 64, "length": 2 })"));
            expectHeldNow (controller, 64 + 67, { { 0, 2 } }, "other changes leave the hand's key down");

            const auto at = 6 * 4096;
            const auto played = pump (controller, 4 * beat - at + 100);
            expectSamples (played, 0, 0, played.getNumSamples(), [=] (int k) { return at + k >= 4 * beat ? 64 : at + k < 2 * beat ? 64 + 67 : 67; }, 0.0f,
                           "up to the loop's end, where every key comes up");
        }

        beginTest ("Live: a note that starts on a key held by hand ends when it should");
        {
            dawbox::Controller controller;
            controller.handle (openingNotes (R"({ "note": 60, "at": 1 })"));
            controller.handle (command (R"({ "do": "play" })"));
            controller.handle (command (R"({ "do": "holdKey", "track": 0, "note": 60, "velocity": 90 })"));

            const auto played = pump (controller, 3 * beat);
            expectHeld (played, 0, { { 60, 0, 2 } }, "held by hand, then by the note");
            expectCounts (played, 1, { { 0, 1 }, { beat, 2 }, { 2 * beat, 1 } }, "which strikes it again");

            expectCommandFails (controller, R"({ "do": "holdKey", "track": "master", "note": 60, "velocity": 90 })", "no instrument");
            expectCommandFails (controller, R"({ "do": "holdKey", "track": 0, "note": 128, "velocity": 90 })", R"("note" is 128)");
            expectCommandFails (controller, R"({ "do": "holdKey", "track": 0, "note": 60 })", R"("velocity")");
        }
    }

    void liveNewNotes()
    {
        beginTest ("Live: an instrument added to an empty session comes with a note held over a loop of eight bars");
        {
            dawbox::Controller controller;
            controller.handle (command (R"({ "do": "addTrack", "plugin": "PROBE_SYNTH" })"));

            const auto state = controller.getState();
            expectEquals (state["tracks"][0]["name"].toString(), juce::String ("ProbeSynth"));
            expectEquals (state["tracks"][0]["clips"][0]["name"].toString(), juce::String ("1 note"));
            expectEquals (notesOf (controller), juce::String ("60 at 0 for 32 v100"));
            expect (static_cast<bool> (state["loop"]["on"]), "the loop is on");
            expectEquals (static_cast<double> (state["loop"]["end"]), 32.0);
            expectEquals (static_cast<double> (state["length"]), 32.0);

            controller.handle (command (R"({ "do": "play" })"));
            expectSamples (pump (controller, 33 * beat, 4096), 0, 0, 33 * beat, [] (int) { return 60; }, 0.0f, "it plays at once, round and round");
        }

        beginTest ("Live: one added to a session goes over its loop, and plays at once in the middle of it");
        {
            dawbox::Controller controller;
            controller.handle (opening ("loop.json", R"({ "loop": [2, 6], "tracks": [ )" + synthTrack ({}) + " ] }"));
            controller.handle (command (R"({ "do": "locate", "beat": 3 })"));
            controller.handle (command (R"({ "do": "play" })"));
            controller.handle (command (R"({ "do": "addTrack", "plugin": "PROBE_SYNTH" })"));
            controller.handle (command (R"({ "do": "addTrack", "plugin": "PROBE_SYNTH" })"));

            const auto state = controller.getState();
            expectEquals (state["tracks"][1]["name"].toString() + ", " + state["tracks"][2]["name"].toString(), juce::String ("ProbeSynth, ProbeSynth 2"));
            expectEquals (static_cast<double> (state["tracks"][1]["clips"][0]["at"]), 2.0);
            expectEquals (notesOf (controller, 1), juce::String ("60 at 0 for 4 v100"));
            expectEquals (static_cast<double> (state["loop"]["end"]), 6.0);
            expectSamples (pump (controller, 512), 0, 0, 512, [] (int) { return 120; }, 0.0f, "both");

            // Switched off, the loop is remembered, and new notes don't bring it back.
            controller.handle (command (R"({ "do": "setLoop", "on": false })"));
            controller.handle (command (R"({ "do": "addNotes", "track": 0 })"));
            expectEquals (static_cast<double> (controller.getState()["tracks"][0]["clips"][0]["at"]), 2.0);
            expectEquals (notesOf (controller), juce::String ("60 at 0 for 4 v100"));
            expect (! static_cast<bool> (controller.getState()["loop"]["on"]), "still off");
        }

        beginTest ("Live: notes need something to play them");
        {
            dawbox::Controller controller;
            expectCommandFails (controller, R"({ "do": "addTrack", "plugin": "PROBE" })", "no plugin on Probe takes MIDI");
            expectCommandFails (controller, R"({ "do": "addTrack" })", R"("addTrack" needs "file")");
            expectEquals (controller.getState()["tracks"].size(), 0, "nothing changed");
            expect (! static_cast<bool> (controller.getState()["loop"]["on"]), "nor did the loop");

            controller.handle (opening ("audio.json", R"({ "tracks": [ { "name": "Noise", "clips": [ { "file": "noise.wav" } ], "plugins": [ { "path": "PROBE" } ] } ] })"));
            expectCommandFails (controller, R"({ "do": "addNotes", "track": 0 })", "no plugin on Noise takes MIDI");
            expectCommandFails (controller, R"({ "do": "addNotes", "track": "master" })", "no clips");
            expectCommandFails (controller, R"({ "do": "setNotes", "track": 0, "clip": 0, "notes": [] })", "is audio, not notes");
            expect (! static_cast<bool> (controller.getState()["tracks"][0]["plugins"][0]["takesMidi"]), "the window can tell from its state");
            expect (controller.getState()["tracks"][0]["clips"][0]["notes"].isVoid(), "and tell audio from notes");
        }

        beginTest ("Live: changes to notes can be taken back and done again, clip by clip");
        {
            const juce::String clips = R"({ "notes": [ { "note": 60 } ] }, { "at": 2, "notes": [ { "note": 70 } ] })";

            dawbox::Controller controller;
            controller.handle (opening ("writing.json", R"({ "tracks": [ )" + synthTrack (R"({ "notes": [ { "note": 50 } ] })") + ", " + synthTrack (clips) + " ] }"));

            const auto set = [&] (int track, int clip, int note) { controller.handle (settingNotes (R"({ "note": )" + juce::String (note) + " }", track, clip)); };
            const auto numberIn = [&] (int track, int clip) { return notesOf (controller, track, clip).getIntValue(); };

            const auto step = [&] (const juce::String& what, int track, int clip)
            {
                controller.handle (command (R"({ "do": ")" + what + R"(", "track": )" + juce::String (track) + R"(, "clip": )" + juce::String (clip) + " }"));
            };

            controller.handle (command (R"({ "do": "setNotes", "track": 1, "clip": 0, "notes": [ { "note": 60 } ], "revision": 6 })"));
            expectEquals (static_cast<int> (controller.getState()["noteRevision"]), 6, "acknowledge even an unchanged clip");
            step ("undo", 1, 0);
            expect (! controller.hasUnsavedChanges(), "the same notes again are no change, and there is nothing to take back");

            controller.handle (command (R"({ "do": "setNotes", "track": 1, "clip": 0, "notes": [ { "note": 61 } ], "revision": 7 })"));
            expectEquals (static_cast<int> (controller.getState()["noteRevision"]), 7, "the latest edit is acknowledged");
            set (1, 1, 71);
            set (1, 0, 62);
            step ("undo", 1, 0);
            expectEquals (numberIn (1, 0), 61);
            expectEquals (numberIn (1, 1), 71, "the other clip is left alone");

            // A track that goes takes its history with it, and the others keep theirs.
            set (0, 0, 51);
            controller.handle (command (R"({ "do": "removeTrack", "track": 0 })"));
            step ("undo", 0, 0);
            step ("undo", 0, 0);
            expectEquals (numberIn (0, 0), 60, "as far back as it goes");

            for (int i = 0; i < 3; ++i)
                step ("redo", 0, 0);

            expectEquals (numberIn (0, 0), 62, "and as far forward");

            step ("undo", 0, 0);
            set (0, 0, 65);
            step ("redo", 0, 0);
            expectEquals (numberIn (0, 0), 65, "a new change leaves nothing to do again");

            expectCommandFails (controller, R"({ "do": "setNotes", "track": 0, "clip": 5, "notes": [] })", "no clip 5");
            expectCommandFails (controller, R"({ "do": "setNotes", "track": 0, "clip": 0 })", "notes must be a list");
            expectCommandFails (controller, R"({ "do": "setNotes", "track": 0, "clip": 0, "notes": [ { "note": 60 }, { "note": 60, "length": 0 } ] })", "notes[1].length is 0");
            expectEquals (numberIn (0, 0), 65, "nothing changed");
        }

        beginTest ("Live: a clip keeps its own settings when its notes are changed, saved and opened again");
        {
            dawbox::Controller controller;
            controller.handle (opening ("settings.json", R"({ "loop": [0, 8], "tracks": [ )" + synthTrack (R"(
                { "at": 1, "length": 6.5, "loop": 2, "notes": [ { "note": "Bb-1", "at": 0.33, "length": 5, "velocity": 17 } ] },
                { "length": 3, "notes": [ { "note": 62 }, { "note": 64, "at": 7 } ] })", {}, R"("controllers": { "1": [[0, 0], [4, 127]] },)") + " ] }"));

            const auto clips = controller.getState()["tracks"][0]["clips"];
            expectEquals (static_cast<double> (clips[0]["room"]), 2.0, "a note can go anywhere in what goes round");
            expectEquals (static_cast<double> (clips[1]["room"]), 3.0, "or in the clip's length");

            controller.handle (settingNotes (R"({ "note": 22, "at": 0.33, "length": 5, "velocity": 17 }, { "note": 23, "at": 1.5, "length": 0.5, "velocity": 90 })"));
            expectCommandFails (controller, R"({ "do": "setNotes", "track": 0, "clip": 0, "notes": [ { "note": 22, "at": 2 } ] })", "goes round every 2 beats");
            controller.handle (command (R"({ "do": "saveAs", "path": "FOLDER/saved/settings.json" })"));

            const auto written = dawbox::Scenario::load (folder.getChildFile ("saved/settings.json"));
            const auto& clip = written.tracks[0].clips[0];
            expect (clip.loop, "the clip still goes round");
            expectEquals (clip.loopBeats, 2.0);
            expectEquals (clip.length.value_or (0.0), 6.5);
            expectEquals (clip.at, 1.0);
            expect (clip.notes == std::vector<dawbox::Note> { { 22, 0.33, 5.0, 17 }, { 23, 1.5, 0.5, 90 } }, "its notes are as they were set, one longer than it can sound");
            expectEquals (static_cast<int> (written.tracks[0].clips[1].notes.size()), 2, "the other clip has all its notes, one past its end");
            expectEquals (static_cast<int> (written.tracks[0].controllers.size()), 1, "and the controller is there");
        }

        beginTest ("Live: a clip can be emptied and written in again, and is not saved while it is empty");
        {
            dawbox::Controller controller;
            controller.handle (openingNotes (R"({ "note": 60 })"));
            controller.handle (settingNotes ({}));
            expectEquals (controller.getState()["tracks"][0]["clips"][0]["name"].toString(), juce::String ("no notes"));

            controller.handle (command (R"({ "do": "saveAs", "path": "FOLDER/saved/empty.json" })"));
            controller.handle (command (R"({ "do": "addPlugin", "track": 0, "path": "PROBE" })"));
            expectEquals (controller.getState()["tracks"][0]["clips"].size(), 1, "it is still in the session");
            controller.handle (settingNotes (R"({ "note": 62 })"));
            controller.handle (command (R"({ "do": "play" })"));
            expectSamples (pump (controller, 512), 0, 0, 512, [] (int) { return 62; }, 0.0f, "and plays what is written in it");

            controller.handle (command (R"({ "do": "open", "path": "FOLDER/saved/empty.json" })"));
            expectEquals (controller.getState()["tracks"][0]["clips"].size(), 0, "but it is not in the file");
            expect (static_cast<bool> (controller.getState()["tracks"][0]["plugins"][0]["takesMidi"]), "where the window can tell there could be one");

            controller.handle (command (R"({ "do": "addNotes", "track": 0 })"));
            expectEquals (notesOf (controller), juce::String ("60 at 0 for 4 v100"), "and be given one");
        }
    }

    //==========================================================================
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
            const auto status = [&] { return controller.getState()["tracks"][0]["plugins"][0]["diskStatus"].toString(); };
            expect (status().isEmpty());

            // The plugin is rebuilt: build 2 arrives at the same path.
            installed.deleteRecursively();
            bool update = false;
            expect (! controller.havePluginsChangedOnDisk (&update) && update, "show the missing file without reloading");
            expectEquals (status(), juce::String ("missing"));
            dawbox::copyBundle (juce::File (DAWBOX_PROBE_B), installed);

            expect (! controller.havePluginsChangedOnDisk (&update) && update, "show the replacement while it settles");
            expectEquals (status(), juce::String ("changed"));
            expect (controller.havePluginsChangedOnDisk (&update) && ! update, "ready to reload with the same status");
            expect (! controller.havePluginsChangedOnDisk(), "and is reported only once");
            expectSamples (pump (controller, 1024), 1, 0, 1024, [] (int) { return 1.0f; }, 0.0f, "build 1 keeps running until asked");

            controller.handle (command (R"({ "do": "reloadPlugins" })"));

            const auto played = pump (controller, 1024);
            expectSamples (played, 1, 0, 1024, [] (int) { return 2.0f; }, 0.0f, "build 2 is running");
            expectSamples (played, 0, 0, 1024, [&] (int k) { return 0.25f * noise.getSample (0, 2048 + k); }, 1.0e-7f, "with its state, at the same place");
            expect (! controller.havePluginsChangedOnDisk(), "and there is nothing more to reload");
            expect (status().isEmpty(), "the warning clears once the new build is running");
        }

        beginTest ("Live: a build arriving during session construction is still noticed");
        {
            const auto installed = folder.getChildFile ("during-load/Probe.vst3");
            dawbox::copyBundle (juce::File (DAWBOX_PROBE_A), installed);
            dawbox::Controller controller;
            // The new session has copied build 1 but has yet to go live.
            {
                controller.onPluginsWillChange = [&]
                {
                    expect (installed.deleteRecursively());
                    dawbox::copyBundle (juce::File (DAWBOX_PROBE_B), installed);
                };
                const juce::ScopeGuard clearCallback { [&] { controller.onPluginsWillChange = nullptr; } };
                controller.handle (opening ("during-load.json", R"({ "tracks": [ { "plugins": [
                    { "path": "during-load/Probe.vst3", "params": { "report": "build" } } ] } ] })"));
            }
            controller.handle (command (R"({ "do": "play" })"));
            expectSamples (pump (controller, 512), 1, 0, 512, [] (int) { return 1.0f; }, 0, "still running build 1");
            bool update = false;
            expect (! controller.havePluginsChangedOnDisk (&update) && update, "a newer build is on disk");
            expect (controller.havePluginsChangedOnDisk(), "reload after the change settles");
            controller.handle (command (R"({ "do": "reloadPlugins" })"));
            expectSamples (pump (controller, 512), 1, 0, 512, [] (int) { return 2.0f; }, 0, "picked up build 2");
            expect (! controller.havePluginsChangedOnDisk(), "now up to date");
        }
    }

    void copiesLoadedFrom()
    {
       #if JUCE_LINUX
        beginTest ("Closing the output pipe early cannot publish a failed copy");
        {
            // Simulate cp making part of a bundle, closing its output and
            // only then exiting with an error.
            const auto tool = folder.getChildFile ("copy-tools/cp");
            expect (tool.getParentDirectory().createDirectory().wasOk());
            expect (tool.replaceWithText ("#!/bin/sh\nmkdir \"$3\" || exit 1\nexec >/dev/null 2>&1\nsleep 0.1\nexit 7\n",
                                          false, false, "\n"));
            expect (tool.setExecutePermission (true));
            const auto path = setEnvironment ("PATH", tool.getParentDirectory().getFullPathName() + ":/bin:/usr/bin");
            const juce::ScopeGuard restore { [&] { setEnvironment ("PATH", path); } };
            const auto destination = folder.getChildFile ("partial/Probe.vst3");
            try
            {
                dawbox::copyBundle (juce::File (DAWBOX_PROBE_A), destination);
                expect (false, "a failed copy must throw");
            }
            catch (const dawbox::Failure&)
            {
                expect (! destination.exists() && ! destination.getParentDirectory().containsSubDirectories());
            }
        }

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

        beginTest ("Live: a new loop supplies a render duration without losing a custom start or tail");
        {
            dawbox::Controller controller;
            controller.handle (opening ("range.json", R"({ "render": { "from": 0.25, "tail": 0.125 },
                "tracks": [ { "clips": [ { "file": "noise.wav" } ] } ] })"));
            const auto save = [&]
            {
                controller.handle (command (R"({ "do": "save" })"));
                return dawbox::Scenario::load (controller.getFile());
            };

            controller.handle (command (R"({ "do": "setLoop", "start": 0.5, "end": 1 })"));
            const auto saved = save();
            expectEquals (saved.renderFrom, 0.25);
            expectEquals (saved.tailSeconds, 0.125);
            expectEquals (saved.renderBeats.value_or (-1.0), 0.5);
            const auto result = dawbox::render (saved);
            expectEquals (result.playedSamples, beat / 2);
            expectSamples (result.audio, 0, 0, beat / 2, [&] (int k) { return noise.getSample (0, k + beat / 4); }, 0, "from the custom start");

            // The saved range is explicit on reopening. Keep it until
            // the user asks to follow the resized loop.
            controller.handle (command (R"({ "do": "reload" })"));
            controller.handle (command (R"({ "do": "setLoop", "start": 0.5, "end": 0.75 })"));
            const auto range = controller.getState()["render"];
            expectEquals (static_cast<double> (range["from"]), 0.25);
            expectEquals (static_cast<double> (range["beats"]), 0.5);
            controller.handle (command (R"({ "do": "renderOneLoop" })"));
            const auto loop = controller.getState()["render"];
            expectEquals (static_cast<double> (loop["from"]), 0.5);
            expectEquals (static_cast<double> (loop["beats"]), 0.25);
            expectEquals (static_cast<double> (loop["tail"]), 0.125);
            const auto resized = dawbox::render (save());
            expectEquals (resized.playedSamples, beat / 4);
            expectEquals (resized.tailSamples, 6000);
            expectSamples (resized.audio, 0, 0, beat / 4, [&] (int k) { return noise.getSample (0, k + beat / 2); }, 0, "the resized loop");

            controller.handle (command (R"({ "do": "setLoop", "start": 0.25, "end": 1 })"));
            expectEquals (save().renderBeats.value_or (-1.0), 0.75, "the inferred duration follows the loop");
            controller.handle (command (R"({ "do": "setLoop", "on": false })"));
            expectCommandFails (controller, R"({ "do": "renderOneLoop" })", "loop");
            expect (! save().renderBeats, "without a loop the source still determines the duration");

            controller.handle (opening ("explicit.json", R"({ "render": { "beats": 2 } })"));
            controller.handle (command (R"({ "do": "setLoop", "start": 1, "end": 4 })"));
            const auto explicitRange = save();
            expectEquals (explicitRange.renderFrom, 0.0);
            expectEquals (explicitRange.renderBeats.value_or (-1.0), 2.0);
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

        beginTest ("Live: a knob turned in the plugin stays unsaved across a rebuild, automation stays clean");
        {
            dawbox::Controller controller;
            controller.handle (opening ("knob.json", R"({ "tracks": [ { "clips": [ { "file": "noise.wav" } ],
                "plugins": [ { "path": "PROBE", "params": { "gain": 1 } } ] } ] })"));
            const auto expectEdited = [&] (bool edited)
            {
                expect (controller.hasUnsavedChanges() == edited);
                expect (static_cast<bool> (controller.getState()["unsaved"]) == edited);
            };
            expectEdited (false);
            controller.getPlugin (0, 0)->getParameters()[0]->setValueNotifyingHost (0.25f);
            expectEdited (true);
            controller.handle (command (R"({ "do": "reloadPlugins" })"));
            expectEdited (true);
            controller.handle (command (R"({ "do": "save" })"));
            expectEdited (false);
            const auto saved = dawbox::render (dawbox::Scenario::load (controller.getFile()));
            expectNoise (saved.audio, 0, beat, 0.25f, 1.0f, 0, "the saved knob setting");

            controller.handle (opening ("automated.json", R"({ "tracks": [ { "plugins": [ { "path": "PROBE",
                "params": { "report": "gain" }, "automation": { "gain": [[0, 0], [1, 1]] } } ] } ] })"));
            controller.handle (command (R"({ "do": "play" })"));
            expectSamples (pump (controller, beat, 480), 1, 0, beat, [] (int k) { return (k / 480) / 50.0; }, 1.0e-6f, "the automated knob");
            expectEdited (false);
        }

        beginTest ("Live: a failed second state file leaves the previous scenario and first state intact");
        {
            dawbox::Controller controller;
            controller.handle (opening ("two.json", R"({ "tracks": [ { "plugins": [ { "path": "PROBE" }, { "path": "PROBE_B" } ] } ] })"));
            controller.handle (command (R"({ "do": "setGain", "track": 0, "gain": -3 })"));
            const auto destination = folder.getChildFile ("failed/copy.json");
            const auto first = destination.getSiblingFile ("copy-1-1.state");
            const auto second = destination.getSiblingFile ("copy-1-2.state");
            expect (second.createDirectory().wasOk());
            expect (first.replaceWithText ("previous state"));
            expect (destination.replaceWithText ("{}"));
            expectCommandFails (controller, R"({ "do": "saveAs", "path": "FOLDER/failed/copy.json" })", "copy-1-2.state");
            expectEquals (first.loadFileAsString(), juce::String ("previous state"));
            expectEquals (destination.loadFileAsString(), juce::String ("{}"));
            expect (second.isDirectory());
            expectEquals (destination.getParentDirectory().getNumberOfChildFiles (juce::File::findFilesAndDirectories), 3, "no staging files left");
            expect (controller.getFile() == folder.getChildFile ("two.json") && controller.hasUnsavedChanges());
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

    void audition()
    {
        beginTest ("Solo and mute affect the mix while the sidechain still receives the pre-fader signal");
        {
            const auto result = play (R"({ "tracks": [
                { "name": "key", "mute": true, "clips": [ { "file": "noise.wav" } ] },
                { "name": "test", "solo": true, "plugins": [ { "path": "PROBE", "sidechain": "key",
                    "params": { "report": "sidechainLeft" } } ] },
                { "clips": [ { "file": "noise.wav" } ] }
            ] })");
            expectSamples (result.audio, 0, 0, beat, [] (int) { return 0.0f; }, 0.0f, "only the soloed track");
            expectSamples (result.audio, 1, 0, beat, [&] (int k) { return noise.getSample (0, k); }, 0.0f, "the silent key");
            expectFailure (R"({ "tracks": [ { "mute": "yes" } ] })", "tracks[0].mute");
            expectFailure (R"({ "tracks": [ { "solo": 1 } ] })", "tracks[0].solo");
            expectFailure (R"({ "master": { "plugins": [ { "path": "PROBE", "bypass": 0 } ] } })", "master.plugins[0].bypass");
        }

        beginTest ("Solo only clears all prior solos and unmutes the chosen track");
        {
            dawbox::Controller live;
            live.handle (opening ("solo.json", R"({ "tracks": [
                { "solo": true, "clips": [ { "file": "noise.wav" } ] },
                { "mute": true, "pan": -1, "clips": [ { "file": "noise.wav" } ] },
                { "solo": true, "clips": [ { "file": "noise.wav" } ] } ] })"));
            live.handle (command (R"({ "do": "soloOnly", "track": 1 })"));
            const auto tracks = live.getState()["tracks"];
            expect (! static_cast<bool> (tracks[0]["solo"]) && ! static_cast<bool> (tracks[2]["solo"]));
            expect (static_cast<bool> (tracks[1]["solo"]) && ! static_cast<bool> (tracks[1]["mute"]));
            pump (live, 512);  // let the faders settle
            live.handle (command (R"({ "do": "play" })"));
            expectNoise (pump (live, 512), 0, 512, 1, 0, 0, "only the chosen track, panned left");
            expectCommandFails (live, R"({ "do": "soloOnly", "track": "master" })", "master");
        }

        beginTest ("A bypassed master preserves stereo samples and latency exactly");
        {
            const auto result = play (R"({ "tracks": [ { "clips": [ { "file": "noise.wav" } ] } ],
                "master": { "plugins": [ { "path": "PROBE", "bypass": true, "params": { "gain": 0, "delay": "111" } } ] } })");
            expectEquals (result.latencySamples, 111);
            expect (result.plugins[0].bypass);
            expectNoise (result.audio, 0, beat, 1, 1, 0, "dry");
        }

        beginTest ("Audition in place, keep the editor, then render the saved loop with the same switches");
        {
            dawbox::Controller live;
            live.handle (opening ("audition.json", R"({ "loop": [0, 1], "tracks": [
                { "clips": [ { "file": "noise.wav" } ], "plugins": [ { "path": "PROBE", "params": { "gain": 0, "delay": "37" } } ] },
                { "clips": [ { "file": "noise.wav" } ] } ] })"));
            const auto clip = live.getState()["tracks"][0]["clips"][0];
            expectEquals (clip["wave"].toString().length(), 1024);
            expectEquals (static_cast<double> (clip["sourceLength"]), 1.0);
            auto* plugin = live.getPlugin (0, 0);
            expect (live.usesPlugin (juce::File (DAWBOX_PROBE_A)));
            live.handle (command (R"({ "do": "setSolo", "track": 0, "on": true })"));
            live.handle (command (R"({ "do": "play" })"));
            pump (live, 512);
            expectSamples (pump (live, 512), 0, 0, 512, [] (int) { return 0.0f; }, 0, "processed signal");
            live.handle (command (R"({ "do": "setBypass", "track": 0, "slot": 0, "on": true })"));
            pump (live, 512);
            const auto dry = pump (live, 512);
            for (int ch = 0; ch < 2; ++ch)
                expectSamples (dry, ch, 0, 512, [&] (int k) { return noise.getSample (ch, 1536 + k - 37); }, 0, "dry signal, aligned");

            live.handle (command (R"({ "do": "setMute", "track": 0, "on": true })"));
            pump (live, 512);
            expectSilence (pump (live, 512), 0, 512, "mute wins");
            expect (live.getPlugin (0, 0) == plugin, "no rebuild");
            expectCommandFails (live, R"({ "do": "setMute", "track": "master", "on": true })", "master");
            expectCommandFails (live, R"({ "do": "setSolo", "track": 0, "on": 1 })", "true or false");
            expectCommandFails (live, R"({ "do": "setBypass", "track": 0, "slot": 1, "on": true })", "slot");
            live.handle (command (R"({ "do": "save" })"));
            const auto saved = dawbox::Scenario::load (folder.getChildFile ("audition.json"));
            expect (saved.tracks[0].solo && saved.tracks[0].mute && saved.tracks[0].plugins[0].bypass);
            expectSilence (dawbox::render (saved).audio, 0, beat, "one saved loop");
            live.handle (command (R"({ "do": "refreshPlugins" })"));
            expect (! live.hasUnsavedChanges());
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

            // Reinstall a byte-identical build to guarantee the size and
            // modification time match even on a fast local file system.
            controller.handle (opening ("installed.json", R"({ "tracks": [ { "plugins": [ { "path": "Plugins/Probe.vst3" } ] } ] })"));
            expect (! controller.havePluginsChangedOnDisk());
            dawbox::installPlugin (juce::File (DAWBOX_PROBE_A), {});
            expect (dawbox::buildStampOf (everyday) != installed[0].build, "a replacement has its own identity");
            expect (! controller.havePluginsChangedOnDisk(), "the replacement must settle first");
            expect (controller.havePluginsChangedOnDisk(), "the window sees a reinstall even with the same size and date");

            // What kind each is, from what the build says of itself.
            const auto synth = dawbox::installPlugin (juce::File (DAWBOX_PROBE_SYNTH), {});
            const auto kinds = dawbox::listInstalledPlugins();
            expect (kinds[2].name == "ProbeSynth" && kinds[2].mayBeInstrument, "the synth is an instrument");
            expect (! kinds[0].mayBeInstrument && ! static_cast<bool> (controller.getState()["available"][0]["mayBeInstrument"]), "and the others are not");
            synth.getChildFile ("Contents/Resources/moduleinfo.json").deleteFile();
            expect (dawbox::listInstalledPlugins()[2].mayBeInstrument, "one that doesn't say might be");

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

        beginTest ("A linked system plugin folder remains outside dawbox's private library");
        {
            const auto home = folder.getChildFile ("linked-home");
            const auto shared = folder.getChildFile ("other-drive/VST3");
            expect (home.createDirectory().wasOk() && shared.createDirectory().wasOk());
            expect (shared.createSymbolicLink (home.getChildFile (".vst3"), false));
            const auto usualHome = setEnvironment ("HOME", home.getFullPathName());
            const auto usualPlugins = setEnvironment ("DAWBOX_PLUGINS", shared.getChildFile ("private").getFullPathName());
            try
            {
                dawbox::checkedPluginFolder();
                expect (false, "a child of the linked collection is still a system location");
            }
            catch (const dawbox::Failure& failure)
            {
                expect (juce::String (failure.what()).contains ("system plugin folders"));
            }
            setEnvironment ("DAWBOX_PLUGINS", usualPlugins);
            setEnvironment ("HOME", usualHome);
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
