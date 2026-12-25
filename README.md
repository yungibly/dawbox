# dawbox

A small host for testing plugins, built for agents first. It plays a
*scenario* (a tempo, a loop, tracks of audio and MIDI notes with plugins on
them, automation) through plugins, effects and instruments alike, loaded
straight from their build folders.

It is not a DAW and does not want to be one. It exists so that plugins in
development can be played in a real musical setting without going anywhere near
the system plugin folders or the DAW that music is made in.

- **Plugins are loaded from the exact file a scenario names.** Nothing is
  scanned. Two builds of one plugin, same name and same ID, can sit on two
  tracks of one scenario.
- **VST3 only.** An Audio Unit can't be loaded from a chosen file: macOS hands
  back whichever copy is installed system-wide. Logic can't see VST3 at all, so
  nothing dawbox touches ever shows up there.
- **Plugins get a real transport**: position, tempo, time signature, playing or
  stopped, and a loop that jumps back the way a DAW's cycle does.
- **The same scenario always renders the same audio**, as long as its plugins do.

It comes in two parts that run the same engine:

- **`dawbox`, the command line tool**, renders a scenario to a file and reports
  on it. This is what agents use.
- **dawbox, the window**, plays a scenario live, with a transport, a fader and
  pan for each track, and each plugin's own editor. This is for listening.

dawbox is made on a Mac and also runs on Linux. Linux is for the command line
tool and the tests. The window is built there too and passes its self-test,
but nobody has listened through it there, and the commands marked *Mac only*
below don't apply.

## Commands

Run these from the repo root.

| Command | What it does |
| --- | --- |
| `cmake --preset release` | Sets up the build. Once, and again after adding files. |
| `cmake --build --preset release` | Builds the tool, the window, the probe plugin and the tests. |
| `cmake --build --preset release --target install-app` | *Mac only.* Puts the window in `/Applications` as dawbox, replacing the copy there. A dawbox that is open carries on as it was until it is quit and reopened. |
| `ctest --preset release` | Runs the tests. Takes a couple of seconds. |
| `build/release/dawbox render <scenario.json> <out.wav>` | Plays a scenario and writes what comes out of the master. |
| `build/release/dawbox params <plugin.vst3>` | Lists a plugin's parameters, and says what it takes: how many channels (`inputs`), a sidechain (`sidechainInput`), MIDI (`takesMidi`), and whether it is an `instrument`. |
| `build/release/dawbox plugins` | Lists what is in dawbox's own plugin folder, and where the folder is. |
| `build/release/dawbox install <plugin.vst3> [--as <label>]` | Copies a build into that folder, for the window to offer. |
| `open -a /Applications/dawbox.app [scenario.json]` | *Mac only.* Opens the window, on that scenario if one is given. A dawbox that is already open switches to it. |

`dev` in place of `release` gives a debug build with JUCE's assertions on: the
one to use while changing dawbox itself.

The app as built is at `build/<preset>/app.noindex/dawbox.app`. The folder's
name keeps Spotlight from listing the build copies beside the installed one.
On Linux the same folder holds a plain program, `dawbox`, and no app.

The tool's commands print a JSON report on standard output. Anything wrong is
explained on standard error, naming the setting or file at fault, and the exit
code is 1.

## The window

This section is about the Mac, the only place the window has been used.

Open dawbox from Applications, the Dock or Spotlight, add a loop with
**+ Add audio** or an instrument with **+ Add instrument**, and press Space.

- **Transport**: play and stop (Space, also from a plugin's window), back to
  the start, the loop on or off and where it runs, the tempo. Click the ruler
  to move the playhead.
- **Each track**: a gain fader, a pan, a level meter, its clips on the
  timeline, and its plugins. Double-click a fader to put it back to the
  middle, or a name to change it.
- **Plugins**: a track's **+** lists what is in dawbox's plugin folder, or
  takes any `.vst3` file. Click a plugin's name to open its own window.
- **Instruments**: **+ Add instrument** lists those in dawbox's plugin folder,
  or takes any `.vst3` file. The new track has a clip with one note in it, C3,
  held for the length of the loop. A track that has a plugin which takes notes
  but no clips offers **+ Add notes**, which adds the same clip.
- **Notes**: click a clip of notes to open it under the tracks, and write in
  it. See [Writing notes](#writing-notes).
- **Sidechains**: a plugin that has a sidechain input shows **sc:** and the
  track that feeds it. Click it to choose another track, or nothing.
- **Open, Save, Save As**: a session is a scenario file, the same kind the
  command line tool renders. Saving writes each plugin's state into a file
  beside it (`<name>-<track>-<slot>.state`) and brings any `params` the
  scenario sets up to where they now stand.
- **Reload** reads the open file again as it is on disk, for when something
  else (an agent, say) has edited it.
- **A scenario can be handed to it from outside**:
  `open -a /Applications/dawbox.app <scenario.json>` opens it in the window,
  whether dawbox is running or not. Like Open, it asks first if that would
  lose unsaved changes.

The first audio added to an empty session sets the loop to its own length.
Clips are not stretched, so set the tempo to the loop's. An instrument added to
an empty session sets the loop to 8 bars.

**A rebuilt plugin is picked up by itself.** When the file of a plugin in the
session changes on disk, dawbox loads the new build within a second or two,
keeps the plugin's state, and puts its window back where it was.

It plays through the Mac's current output, at whatever rate that is already
running at, alongside everything else. It takes nothing over.

What the window does not do yet: move or trim clips, or draw automation and
controllers. Those are done by editing the scenario file, then pressing Reload.
It plays the notes a scenario holds, not a MIDI keyboard.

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

`~/Library/Application Support/dawbox/Plugins` is the only place dawbox looks
for plugins by itself, and nowhere a DAW looks. It can be as messy as
development needs. On Linux it is `~/.config/dawbox/Plugins`.

```
Plugins/REM.vst3                   the everyday build
Plugins/softer-reverb/REM.vst3     another build, labelled "softer-reverb"
```

`dawbox install <plugin.vst3>` copies a build in, replacing the everyday one.
With `--as <label>` it goes in a subfolder of that name instead, beside the
others, so several versions of one plugin can be loaded at once. From the
audio-plugins repo, `pnpm dawbox <plugin> [label]` builds and installs in one go.

To remove a build, delete it from the folder. The environment variable
`DAWBOX_PLUGINS` moves the folder, which the tests use.

### The copies plugins are loaded from

`dawbox render` loads each plugin from the file the scenario names. The
window loads it from a copy, a new one for every build, which is how it can
switch to a rebuilt plugin without being restarted. The tests do the same.

The copies are kept in dawbox's temporary folder on the Mac. On Linux they are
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
| `sidechain` | The name of the track that feeds the plugin's sidechain input: `"sidechain": "Kick"`. Without it nothing is connected there. |

**Naming a parameter**: use the ID it has in the plugin's source code (`"mix"`),
which never changes. Its displayed name works too (`"Mix"`).
`dawbox params <plugin>` lists the names.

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

On a Mac it needs Xcode, plus:

```bash
brew install cmake ninja
```

On Linux (Ubuntu or Debian) it needs the compiler, the build tools and the
libraries JUCE is built on:

```bash
sudo apt install clang cmake ninja-build libasound2-dev libjack-jackd2-dev libfreetype-dev libfontconfig1-dev libx11-dev libxcomposite-dev libxcursor-dev libxext-dev libxinerama-dev libxrandr-dev libxrender-dev libgl1-mesa-dev libgtk-3-dev libwebkit2gtk-4.1-dev
```

It is built with clang there, as on the Mac, unless `CXX` names another
compiler.

Then, on either:

```bash
git submodule update --init --depth 1
```

JUCE is dual-licensed: AGPLv3, or the commercial
[JUCE 9 licence](https://juce.com/legal/juce-9-licence/). dawbox is a private
tool and is not distributed.
