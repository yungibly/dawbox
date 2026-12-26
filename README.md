# dawbox

Dawbox is a small VST3 host for listening to a plugin while you build it and
testing the same setup from a script. A **scenario** is a JSON file with a
tempo, tracks of audio or notes, plugins, routing and automation. The window
and the command line use the same engine.

Load an exact build straight from disk. You can put two versions with the same
plugin ID on different tracks. Dawbox never scans your DAW's plugin folders
or installs into them. It uses VST3 on both platforms because an Audio Unit
can resolve to a different, system-registered copy.

## Get started

Homebrew installs a [prebuilt window and CLI](https://github.com/yungibly/dawbox/releases/latest)
for Apple Silicon and Intel Macs, or Arm64 and x86-64 Linux. Use a current
Homebrew. On Linux the window needs a desktop with X11 or XWayland, WebKitGTK
4.1, GTK 3 and ALSA. On Ubuntu 24.04 run
`sudo apt install libwebkit2gtk-4.1-0 libasound2t64`. The CLI runs headlessly.

```sh
brew install yungibly/tap/dawbox
dawbox gui
dawbox gui session.json
```

If you installed the source candidate, quit Dawbox and run `brew update`
and `brew upgrade dawbox`. The upgrade keeps your private plugin copies.
For a [manual build](#setting-up-on-a-new-machine), use `build/release/dawbox`.

Choose **Add audio**, select a loop, then use **+ Plugin** on the track to pick
a VST3. For an instrument, **Add instrument** creates a track with a held C3.
Space starts and stops playback. Click the scenario name to save.

**To remove Dawbox**, quit the app and run `brew uninstall dawbox`. This
also removes the private plugin copies inside the installation. Keep your
originals, saved scenarios and renders elsewhere. A library you explicitly
choose with `DAWBOX_PLUGINS` survives an uninstall.

## Commands

| Command | Result |
| --- | --- |
| `dawbox params build/Filter.vst3` | Show parameter IDs, ranges, choices, channels and MIDI support. |
| `dawbox validate session.json` | Load the exact files and plugins, check routing and plan the render. |
| `dawbox render session.json out.wav` | Stream the stereo master to a 32-bit float WAV and report levels and timing. |
| `dawbox test session.json --min-peak-db -80 --max-peak-db 0` | Check for signal, invalid samples and excess level without writing audio. |
| `dawbox test session.json --reference out.wav` | Compare every sample. Add `--tolerance-db -100` to allow a small difference. |
| `dawbox plugins` | List private builds and their exact paths without loading them. |
| `dawbox plugins --check` | Try each private build in a separate process. |
| `dawbox install build/Filter.vst3 --as candidate` | Keep a named copy in the private library. |
| `dawbox remove Filter --as candidate` | Remove only that managed copy. |

Use `-` as the scenario path to read stdin. Put `--json` before the command
for a single compact report on stdout, including for errors. Exit codes are
**0** for success, **1** for a bad request or load failure, and **2** for a
completed check that found a problem. See the [automation guide](docs/automation.md)
for examples, thresholds and interpreting a regression. Only load trusted
plugins and scenarios. A plugin runs native code.

## The window

- **Navigate** with Space to play or stop, Home to rewind and L to toggle
  looping. Click the ruler to seek, drag across it to set a loop, or click an
  audio clip to loop it. The first audio file sets the initial loop length.
  Set the tempo to match the file. An instrument starts with eight bars.
- **Compare** two builds on separate tracks. Shift-click S or press Shift-S
  on the selected track to listen to just that one. S by itself lets you solo
  several tracks. M mutes a track. Click a plugin's power button to bypass it
  with the dry signal time-aligned. Sidechains still hear a muted track.
  Click a plugin name to open its editor.
- **Adjust** gain or pan on a track. Double-click a fader to reset it or a
  track name to rename it. Click a meter's held peak to clear it. Click a
  plugin's sidechain control to pick a source.
- **Write notes** by clicking a note clip. A MIDI-capable track without
  clips offers **Add notes**. See [Writing notes](#writing-notes).
- **Save and reopen** from the scenario menu. Each plugin's state goes beside
  the JSON as `<name>-<track>-<slot>.state`. A new loop saves with one pass
  ready to render. If the saved render differs from the loop, click the
  range in the status bar and choose **Use loop for render** to match them.
  The tail stays the same.
- **Reload** a file an agent edited. Dawbox asks before abandoning unsaved
  changes. When a plugin is rebuilt, the window picks up the new build and
  restores the editor and settings. **Missing** or **Changed** means the
  running build differs from the one on disk. Click the badge to retry.
- **Press P** to search the private library and **?** to see shortcuts. Use
  Command on macOS and Ctrl on Linux for file and editing shortcuts.

Use the JSON to place and trim clips or draw automation and MIDI controllers.
The window plays the notes in the scenario. It does not record a keyboard.

### Writing notes

Clicking a clip of notes opens a piano roll under the tracks. It shows the loop
from side to side, and follows it when it is changed.

| To | Do |
| --- | --- |
| Add a note | Click where there is none. It starts at the grid line before the click, and is as long and as hard as the last note touched. |
| Move a note | Drag it. |
| Make it longer or shorter | Drag its end. |
| Remove it | Double-click it, or click it and press Delete. |
| Select several | Drag a box over empty space, or Shift-click or Cmd-click each. Cmd-A selects all. Moving, lengthening, removing and the velocity then go for all of them. |
| Set how hard it is played | Select it and move **Velocity**. With nothing selected that is for the next note. A brighter note is a harder one. |
| Change the grid | **Bar** to **1/32**, or **Off**. Picking one also sets how long the next note is. |
| Undo, redo | Cmd-Z, Shift-Cmd-Z. This is for the notes only, in the clip that is open, since the session was opened. |
| Hear a key | Click the keys beside the roll. A note is also heard when it is added or moved, playing or stopped. |
| Zoom | Pinch, or hold Cmd and scroll. |
| Close it | Esc, or the ×. |

A change is heard at once, without stopping. In a clip that repeats (`loop`),
the first time round is the one to write in, and the others are shown dimmed.
Notes can't be put where the clip would not play them. Ones a scenario has there
are shown dimmed too, and kept. To write further on than what is shown, make the
loop longer. A clip left with no notes at all is not saved.

## dawbox's plugin folder

Press **P** or open **Plugins** to find builds by name or label, see which
ones are in use and add or remove a private copy. The [library guide](docs/plugins.md)
covers side-by-side builds, health checks and safe replacement.

Homebrew installs use `$(brew --prefix)/opt/dawbox/libexec/Plugins`.
In a manual build the folder is `~/Library/Application Support/dawbox/Plugins`
on macOS and `~/.config/dawbox/Plugins` on Linux. Set `DAWBOX_PLUGINS` to
choose another private folder. Check the exact location with `dawbox plugins`.

### The copies plugins are loaded from

`dawbox render` loads each plugin from the file the scenario names. The
window loads it from a copy, a new one for every build, which is how it can
switch to a rebuilt plugin without being restarted. The tests do the same.

Homebrew builds discard these temporary copies on exit. Manual builds keep
copies in dawbox's temporary folder on the Mac. On Linux they are
in `~/.cache/dawbox/loaded` (or `$XDG_CACHE_HOME/dawbox/loaded`, if that is
set), which is on disk: `/tmp` there is often kept in memory, and is small.
The environment variable `DAWBOX_LOADED` moves the folder, which the tests
use.

## Writing a scenario

A scenario is one JSON file. Paths in it are relative to the file itself.

```json
{
  "tempo": 120,
  "loop": [0, 16],
  "render": { "beats": 48, "tail": 4 },
  "tracks": [
    {
      "name": "Keys",
      "gain": -3,
      "pan": 0,
      "clips": [ { "file": "keys.wav", "at": 0 } ],
      "plugins": [
        {
          "path": "../audio-plugins/build/release/plugins/rem/Rem_artefacts/Release/VST3/REM.vst3",
          "state": "faded-tundra.state",
          "params": { "mix": "80", "output": 0.5 },
          "automation": { "mix": [[0, "100"], [8, "100"], [16, "40"]] }
        }
      ]
    }
  ],
  "master": { "gain": 0, "plugins": [] }
}
```

**Every position is in beats** (quarter notes) counted from 0. In 4/4, bar 1 is
beat 0, bar 2 is beat 4, bar 3 is beat 8.

Only what differs from the defaults needs writing. A setting dawbox doesn't
know is an error, not something it quietly ignores.

### The session

| Setting | Default | |
| --- | --- | --- |
| `sampleRate` | 48000 | |
| `blockSize` | 512 | The most samples a plugin is handed at once. |
| `tempo` | 120 | One tempo for the whole scenario. Clips are not stretched to it. |
| `timeSignature` | `[4, 4]` | |
| `loop` | none | `[start, end]`. When playback reaches the end it jumps back to the start. |
| `render.from` | 0 | Where playback starts. |
| `render.beats` | to the end of the last clip, of audio or of notes | How long the transport runs. Required with a loop, or with a looped clip that has no length. |
| `render.tail` | 0 | Seconds. After playing, the transport stops and this much more is rendered, to hear what rings on. |

### Tracks and the master

| Setting | Default | |
| --- | --- | --- |
| `name` | Track 1, Track 2... | Used in reports. |
| `gain` | 0 | Decibels. |
| `pan` | 0 | -1 is left, 1 is right. A balance control: in the centre both sides are untouched. |
| `mute` | false | Silence this track in the mix, keeping its sidechain sends active. |
| `solo` | false | If any track is soloed, mix only soloed tracks. Mute takes precedence. |
| `clips` | none | Audio, notes, or some of each. |
| `controllers` | none | MIDI controllers for the plugin that plays the track's notes. |
| `plugins` | none | In the order the sound passes through them. |

`master` takes `gain` and `plugins` only.

### Clips of audio

| Setting | Default | |
| --- | --- | --- |
| `file` | required | WAV, AIFF, FLAC, or anything else macOS can read. On Linux: WAV, AIFF, FLAC, Ogg, Opus or MP3, but not M4A or CAF. |
| `at` | 0 | Where it starts. |
| `length` | the file's length | In beats. Shorter than the file cuts it off. |
| `loop` | false | Repeats the file end to end for the whole `length`, or for ever without one. |

A mono file plays on both sides. A file at another sample rate is converted and
the report says so; set `sampleRate` to match the file to play it untouched.

### Clips of notes

A clip with `notes` in place of `file` is played by a plugin: an instrument, or
anything else that takes MIDI.

```json
{
  "tempo": 100,
  "render": { "beats": 16, "tail": 2 },
  "tracks": [
    {
      "name": "Synth",
      "clips": [
        { "loop": 4, "notes": [
          { "note": "C2", "length": 0.5 },
          { "note": "G2", "at": 1.5, "length": 0.5, "velocity": 80 },
          { "note": "Bb2", "at": 3 } ] },
        { "at": 8, "notes": [ { "note": "C3", "length": 8 }, { "note": "Eb3", "length": 8 } ] }
      ],
      "controllers": { "1": [[0, 0], [16, 127]], "pitchBend": [[15, 0], [16, 1]] },
      "plugins": [ { "path": "Synth.vst3" } ]
    }
  ]
}
```

| Setting | Default | |
| --- | --- | --- |
| `notes` | required | A list of notes. |
| `at` | 0 | Where the clip starts. |
| `length` | to the end of its last note | In beats. Notes that reach past it are cut off there. |
| `loop` | none | A number of beats: that much of the clip repeats, for the whole `length`, or for ever without one. Notes that reach past it are cut off there. |

And each note:

| Setting | Default | |
| --- | --- | --- |
| `note` | required | Its name and octave, with `#` or `b` if it has one (`"C3"`, `"F#2"`, `"Bb-1"`), or its MIDI number. Middle C, number 60, is `"C3"`, as in Logic and Ableton Live. They go from `"C-2"` (0) to `"G8"` (127). |
| `at` | 0 | Where it starts, in beats from the start of its clip. |
| `length` | 1 | In beats. |
| `velocity` | 100 | 1 to 127. |

- A track's notes, all of them, go to the first plugin on the track that takes
  MIDI. If none does, that is an error. The report marks the one that got them
  (`playsMidi`). All of it is sent on channel 1.
- Notes start and end on the exact sample, whatever the block size.
- A note that starts while the same one is still held ends it, as pressing a
  key again would. Notes that end on a sample are let go before others start
  there.
- Whatever is still held is let go where the loop jumps back to its start, and
  where the transport stops.
- A note that is under way where playback starts is played from there to its
  end, as in Logic and Ableton Live. That goes for `render.from`, for wherever
  the playhead is moved to in the window, and for the start of the loop each
  time playback jumps back to it.
- An instrument with no audio input replaces whatever sound comes before it on
  its track. The report's `warnings` say so if there is any.

### Controllers

`controllers` draws a MIDI controller over time, as a list of `[beat, value]`
points for each. The beats are the song's, not a clip's.

| Name | Values | |
| --- | --- | --- |
| `"0"` to `"119"` | 0 to 127, whole numbers | The controller with that MIDI number. The mod wheel is `"1"`, expression is `"11"`, the sustain pedal is `"64"`. |
| `"pressure"` | 0 to 127, whole numbers | Channel pressure, or aftertouch. |
| `"pitchBend"` | -1 to 1 | All the way down to all the way up. How many semitones that is, is up to the plugin. |

- They follow the same rules as automation, below: a straight line between
  points, a jump where two are on one beat. But where automation moves once per
  block, a controller reaches each point on its exact sample, and is sent every
  64 samples on the way, if its value has changed.
- Pedals and switches, `"64"` to `"69"`, are only ever down (64 and over) or
  up, so there is no line between their points: they jump at each one. They
  are sent one sample late, so that a pedal going down catches the notes that
  start there and not the ones that end there. They come up when the transport
  stops.
- Wherever playback starts, or jumps to, the plugin is told where each
  controller stands there.
- Over VST3 a plugin has to say which controllers it takes, and never sees the
  others. One built with JUCE that takes MIDI takes them all.

### Plugins

| Setting | |
| --- | --- |
| `path` | The `.vst3` to load. Required. |
| `state` | A file holding what the plugin itself writes when a host asks it to save (for a JUCE plugin, the bytes `getStateInformation` produces). This is how to load something that isn't a parameter, like a REM patch. The window writes these when it saves. |
| `params` | Parameter settings, applied once, after the state. |
| `automation` | Parameters drawn over time: a list of `[beat, value]` points for each. |
| `bypass` | Set to `true` to pass the dry stereo signal through with the plugin's latency. The plugin is still loaded and checked. |
| `sidechain` | The name of the track that feeds the plugin's sidechain input: `"sidechain": "Kick"`. Without it nothing is connected there. |

**Naming a parameter**: use the ID it has in the plugin's source code (`"mix"`),
which never changes. Its displayed name works too (`"Mix"`).
`dawbox params <plugin>` lists the names. Naming the same parameter twice
within `params` or within `automation` is an error, even through aliases.
You can set a knob once and automate it. Automation takes precedence.

**Giving a value**: a number is the normalised value, 0 to 1. Text is the value
as the plugin displays it: `"-3"` for -3 dB, `"80"` for 80 %. The report shows
what the plugin made of each one.

**Automation** moves in a straight line between points, and holds before the
first and after the last. Two points on the same beat make a jump. It follows
the song position, so it repeats each time round a loop. A plugin is told the
new value once per block, as in most hosts: use a smaller `blockSize` for finer
steps.

**A sidechain** is what a ducker or a compressor listens to while it works on
something else: the kick, for a plugin on the bass.

```json
"tracks": [
  { "name": "Kick", "clips": [ { "file": "kick.wav", "loop": true } ] },
  { "name": "Bass", "clips": [ { "file": "bass.wav", "loop": true } ],
    "plugins": [ { "path": "Ducker.vst3", "sidechain": "Kick" } ] }
]
```

- It names a track by its `name`. A track with no name of its own is
  `"Track 1"`, `"Track 2"`, by its place in the list. Two tracks with the same
  name can't be told apart, so neither can feed a sidechain.
- What is sent is the track's sound after its own plugins and before its fader
  and pan. Pulling the kick's fader all the way down leaves the bass ducking.
- Any track can feed any other, whichever is written first, and one track can
  feed several plugins. A plugin on the master can be fed from any track. What
  can't be: a plugin fed from its own track, from the master, or tracks that
  feed each other in a circle.
- The sidechain arrives lined up with the plugin's own input, whatever latency
  the plugins before either of them have.
- The sidechain input is the plugin's first input after its main one. An
  instrument often has no main input: if its first input is off until a host
  asks for it, that is its sidechain. It is fed in stereo, or summed to mono
  for a plugin that takes nothing else there (the report's `warnings` say so).
  A plugin with no such input is an error. `dawbox params <plugin>` says
  whether it has one (`sidechainInput`).

## What a render is

- The transport plays from `render.from` for `render.beats`, going round the
  loop if there is one. Then it stops, and the tail is rendered with plugins
  still running and no clips playing. Notes still held are let go at the stop.
- A block never straddles the end of the loop. It ends there, and the next one
  starts at the loop's beginning, so plugins see shorter blocks now and then.
- A plugin that reports latency is compensated for: other tracks wait for it,
  and the delay is cut from the start of the file. A sound sits in the result
  where it sits in the scenario.
- A track is played before any track whose plugins it feeds through a
  sidechain. When the track that feeds a plugin is later than the plugin's own
  input, the input waits for it, which counts as latency like any other.
- Plugins start cold: created, given their state and settings, and played from
  the first sample.
- The file is 32-bit float, so levels over full scale arrive as they are.

The window plays the same engine with three differences. It runs at the audio
device's sample rate and buffer size, not the scenario's, converting files as
needed. `render.from`, `render.beats` and `render.tail` are not used: it plays
from wherever the playhead is until stopped. And plugin latency is not cut
from the output, only evened out between tracks.

## The report

```json
{
  "output": "/Users/me/out/rem.wav",
  "sampleRate": 48000.0,
  "seconds": 28.0,
  "samples": 1344000,
  "playedSamples": 1152000,
  "tailSamples": 192000,
  "blockSize": 512,
  "latencySamples": 96,
  "channels": [
    { "peakDb": -5.73, "rmsDb": -22.07, "overFullScale": 0, "nanOrInf": 0 },
    { "peakDb": -3.65, "rmsDb": -21.62, "overFullScale": 0, "nanOrInf": 0 }
  ],
  "plugins": [
    { "track": "Keys", "name": "REM", "version": "0.1.0", "path": "...", "latencySamples": 96, "params": { "mix": "80.0 %" } }
  ],
  "warnings": []
}
```

`nanOrInf` counts broken samples, which should always be 0. `warnings` lists
anything that was done for you and might matter, like converting a file's
sample rate. A plugin whose sidechain is fed has `"sidechain"` in its entry,
with the name of the track that feeds it. One that is sent its track's notes
and controllers has `"playsMidi": true`.

For a closer look at a rendered file (spectrum, spectrogram, stats), use
`pnpm audiotool` in the audio-plugins repo.

## From the plugins repo

In audio-plugins, `pnpm scenario <plugin> <scenario.json>` builds that plugin's
VST3 and runs `dawbox render` on the scenario, so the render is always of the
code as it stands. It expects dawbox's release build at
`~/Code/dawbox/build/release/dawbox`, or wherever `DAWBOX` points.

## Layout

```
src/engine/       everything that plays a scenario, shared by the tool, the
                  window and the tests
  Scenario        the scenario format: reading, checking and writing the JSON
  Session         a scenario loaded and playable: transport, clips, notes,
                  mixer, automation, latency
  Engine          the offline render, on top of a session
  Controller      the open scenario playing live, driven by plain commands
  PluginLoader    loading a .vst3 from its path, parameters, saved state
  PluginFolder    dawbox's own plugin folder
  AudioFile       reading audio for a session, writing WAV
src/cli/          the dawbox command
src/app/          the window: audio output, dialogs, plugin editor windows
  icon/           the app's icon, in Apple's layered format: three plain shapes
                  and a gradient. Xcode's Icon Composer opens it
  ui/             the page the window shows: plain HTML, CSS and JavaScript
                  (notes.js is the piano roll), with a stand-in (mock.js) for
                  previewing it in a browser
tests/            EngineTests.cpp, and probe/: a plugin that reports what its
                  host tells it and feeds it, as an effect and as an
                  instrument, which the tests play through
external/         JUCE, pinned as a git submodule
build/, out/      generated; not committed
```

## Setting up on a new machine

These steps are for building from source. Use a recursive Git checkout or
the **dawbox-source.tar.gz** asset from the [release](https://github.com/yungibly/dawbox/releases).
It includes JUCE, so skip the submodule command when using that archive.
Source builds need Python 3 for tests. On a Mac, install Xcode plus the following tools.

```bash
brew install cmake ninja
```

On Linux (Ubuntu or Debian) it needs the compiler, the build tools and the
libraries JUCE is built on:

```bash
sudo apt install build-essential pkg-config clang cmake ninja-build libasound2-dev libjack-jackd2-dev libfreetype-dev libfontconfig-dev libx11-dev libxcomposite-dev libxcursor-dev libxext-dev libxinerama-dev libxrandr-dev libxrender-dev libgl-dev libgtk-3-dev libwebkit2gtk-4.1-dev
```

It is built with clang there, as on the Mac, unless `CXX` names another
compiler.

Then, on either:

```bash
git submodule update --init --depth 1
cmake --preset release
cmake --build --preset release --parallel 3
ctest --preset release
build/release/dawbox gui
```

Use `dev` instead of `release` for debug assertions. Configure with
`-DDAWBOX_TEST_WINDOW=ON` to include native editor, Space, hot reload and
note tests. Run `xvfb-run -a ctest --preset dev` on a headless Linux machine.
The optional Mac target `cmake --build --preset release --target install-app`
puts a separate copy in `/Applications`.

## Licence

Copyright © 2026 Dawbox contributors. You may modify and redistribute
Dawbox under the [GNU Affero General Public License version 3 only](LICENSE)
(`AGPL-3.0-only`). Dawbox comes without warranty.

We use [JUCE](https://github.com/juce-framework/JUCE) under AGPLv3. The
[release workflow](docs/releasing.md) packages the complete corresponding
source alongside the binaries. Each binary archive includes the licence and
the bundled libraries’ notices in `docs/THIRD-PARTY.txt`. In Homebrew, find
these files under `$(brew --prefix dawbox)/share/doc/dawbox`.
