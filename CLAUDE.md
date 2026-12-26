@README.md

# Working in this repo

## Who does what

The user is a producer, mixer and sound designer, not a programmer. They use
dawbox to listen; agents use it to test plugins and are its main users. Claude
owns the engine, the architecture and correctness.

- Explain in audio terms, not code terms.
- Claude cannot hear. A render proves what a plugin did, never that it sounds
  good: when it matters, say which file to listen to and what to listen for.

## What dawbox must stay

- **Agents first.** Everything is reachable from the command line and the
  scenario file before it is reachable from the window. The window drives the
  same engine and is allowed to show less than agents can do. It stays bare.
- **Small.** It is a test host, not a DAW. A feature earns its place by making
  a plugin testable in a way it wasn't; "a DAW has it" is not a reason.
- **Apart from the user's music setup.** Never read from, write to or scan
  `~/Library/Audio/Plug-Ins` or `/Library/Audio/Plug-Ins` unless a scenario
  names a file there. The same goes for `~/.vst3`, `/usr/lib/vst3` and
  `/usr/local/lib/vst3` on Linux. The only folder dawbox installs into is its
  own.
- **Repeatable.** The same scenario gives the same audio. Nothing in a render
  may depend on the clock, on thread timing or on what ran before.
- **Loud about mistakes.** A scenario that is wrong fails with a message naming
  the setting (`tracks[0].clips[1].at`). Never guess, never quietly ignore.

## Verifying work

- Anything in `src/` changed: `cmake --build --preset dev`, then
  `ctest --preset dev`. Both, every time.
- Every behaviour of the engine gets a test in `tests/EngineTests.cpp` in the
  same change. Tests go through the probe plugin and check the rendered audio
  sample by sample: the engine is tested from inside a real VST3, not by
  inspecting its own state. If the probe can't report what a test needs, teach
  it (`tests/probe/Probe.cpp`).
- The scenario format changed: update the tables in `README.md` in the same
  change. The README is the format's only documentation.
- Before saying a change works with a real plugin, render one and read the
  report.
- The page (`src/app/ui/`) changed: start the `dawbox-ui` preview from
  `.claude/launch.json` and look at it in the browser pane. It runs on
  `mock.js`, a stand-in for the Controller. When the Controller's state or
  commands change, change `mock.js` to match in the same change, or the
  preview drifts from the real window.
- Anything in `src/app/` or `src/engine/Controller.cpp` changed: check the real
  window with its self-test, which opens it for a moment, prints what the page
  drew, and quits:
  `DAWBOX_SELFTEST=1 build/dev/app.noindex/dawbox.app/Contents/MacOS/dawbox <scenario.json>`.
  `DAWBOX_SELFTEST=audio` also opens the audio output, silently, and reports
  on it. `DAWBOX_SELFTEST=editor` also opens the first plugin's editor
  and presses Space in its window.
  `DAWBOX_SELFTEST=reload` opens that editor, then gives the plugin's file a
  new date, as a rebuild would, and reports whether dawbox switched to it and
  put the editor back. Run that one on a scratch copy of a plugin in `out/`.
  `DAWBOX_SELFTEST=notes` opens the first clip of notes in the page, adds a
  note to it, and reports whether the session has it.
  On either platform use `build/dev/dawbox gui <scenario.json>`. Configure
  with `-DDAWBOX_TEST_WINDOW=ON` to check the native window, editor,
  rebuild and note input using disposable copies in CTest. On headless
  Linux run `xvfb-run -a ctest --preset dev`.
- Never start playback in the real window from an agent session unless the
  user asks: it comes out of their speakers. The self-tests never play.

## The user's copy

For the Homebrew installation, use `dawbox gui [scenario.json]` on both
platforms. Release and uninstall behavior is in `docs/releasing.md`.
The separate source install in `/Applications` on the user's Mac changes
only when `cmake --build --preset release --target install-app` is run. Both
commands here are the Mac's: from Linux, say what is ready to be installed or
opened and leave it for a session on the Mac.

- When a change they should have is finished and verified, run it, and tell
  them to quit and reopen dawbox to get it.
- To give them a session to listen to, write the scenario and offer them the
  command `open -a /Applications/dawbox.app <scenario.json>`. Offer it instead
  of running it, unless they ask: it brings a window up over whatever they are
  doing. Nothing plays until they press Space.

## Code

- The engine (`src/engine/`) is compiled twice: into a library on JUCE's
  headless modules, for the tool and the tests, and into the app on JUCE's GUI
  modules, which can open plugin editors. Its code must build both ways, and
  must not include GUI modules itself (`PluginLoader.cpp` shows the one place
  that differs).
- The live side goes through the Controller's three calls: `handle (command)`,
  `getState()`, `getMeters()`, all plain JSON. Anything the window can do is a
  command listed at the top of `Controller.cpp` and tested in
  `EngineTests.cpp` by sending that command. The page decides nothing.
- The page is plain HTML, CSS and JavaScript, embedded as it is. No bundler,
  no framework, no build step: keep it that way.
- A session's tracks, clips and plugins are fixed. A change to any of them
  builds a new session from the changed scenario and swaps it in, carrying
  each plugin's state across. The exception is the notes in a clip, which are
  changed in the session that is playing (`Session::setNotes`), so that
  writing them never interrupts it.
- All positions are whole samples inside the engine. Beats are converted once,
  by `Timing` in `Session.cpp`, so every part agrees where a beat falls.
- Errors the user can fix are thrown as `dawbox::Failure` with the full
  explanation as the message.
- dawbox is built and tested on the Mac and on Linux, and a change has to work
  on both. Where they differ, the Linux way is behind `#if JUCE_LINUX` (in
  CMake, the Mac's is behind `if(APPLE)`), beside the Mac's lines and not in
  place of them. Only one of the two can be tested from where you are: leave
  the other's lines as they are, and say what should be checked there.

## JUCE

- JUCE 9.0.5 is in `external/JUCE`, the same version the plugins are built
  with. Read its headers and `BREAKING_CHANGES.md` there instead of relying on
  memory of older versions; the hosting APIs changed in 8 and 9.
- Never edit anything under `external/`.
