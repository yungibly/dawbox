// A stand-in for dawbox itself, used when this page is opened in a browser.
//
// It reports the same state and takes the same commands as the Controller, so
// the page can be worked on with nothing built and no audio running. Inside
// dawbox this file does nothing.
//
// When the Controller's state or commands change, change this to match, or
// the browser preview drifts from the real window.

'use strict';

if (typeof window.__JUCE__ === 'undefined') {
  const listeners = new Map();
  const emit = (event, payload) => (listeners.get(event) ?? []).forEach((listener) => listener(payload));

  // Ducker stands for a plugin with a sidechain input; the others have none.
  // Synth stands for an instrument, which takes notes.
  const plugin = (name, label = '', sidechain = '') => ({
    name,
    label,
    version: '0.1.0',
    latency: 0,
    path: `/Users/me/Library/Application Support/dawbox/Plugins/${label ? `${label}/` : ''}${name}.vst3`,
    sidechainInput: name === 'Ducker',
    sidechain,
    takesMidi: name === 'Synth',
    mayBeInstrument: name === 'Synth',
    bypass: false,
    kind: name === 'Synth' ? 'instrument' : 'effect',
    status: 'present',
    managed: true,
    build: '1',
  });

  // Stand-in for the peaks the engine measures when it loads an audio file.
  const clip = (name, at, length, loop = false) => {
    const sourceLength = length ?? 4;
    const wave = Array.from({ length: 512 }, (_, i) => {
      const phase = (i * sourceLength / 512) % 1;
      const envelope = name === 'keys.wav' ? 0.14 + 0.45 * (1 - phase) : Math.exp(-8 * phase) + 0.26 * Math.exp(-13 * (phase % 0.25));
      return Math.round(190 * envelope * (0.7 + 0.3 * Math.sin(i * 39))).toString(16).padStart(2, '0');
    }).join('');
    return { name, at, length, loop, sourceLength, wave };
  };

  // A clip of notes is named after how many it holds. It goes round every
  // `round` beats, if it has that, and without a length ends with its last note.
  const note = (number, at, length, velocity = 100) => ({ note: number, at, length, velocity });

  const notesClip = (at, notes, { length = null, round = null } = {}) => ({
    name: notes.length === 0 ? 'no notes' : `${notes.length} note${notes.length === 1 ? '' : 's'}`,
    at,
    length: length ?? (round ? null : Math.max(0, ...notes.map((each) => each.at + each.length))),
    loop: Boolean(round),
    notes,
    room: round ? Math.min(round, length ?? round) : length,
    made: { length, round }, // to make it again with other notes; the real state has no such thing
  });

  const lead = [
    note(57, 0, 0.5), note(60, 0.5, 0.5, 70), note(64, 1, 0.5), note(69, 1.5, 0.5, 120),
    note(67, 2, 0.75), note(64, 2.75, 0.25, 50), note(60, 3, 0.5), note(62, 3.5, 0.5, 80),
  ];

  const state = {
    file: '/Users/me/scenarios/four-bars.json',
    name: 'four-bars',
    unsaved: false,
    noteRevision: 0,
    sampleRate: 48000,
    tempo: 120,
    timeSignature: [4, 4],
    beatsPerBar: 4,
    length: 16,
    loop: { on: true, start: 0, end: 16 },
    render: { from: 0, beats: 16, tail: 2 },
    tracks: [
      { name: 'Keys', gain: -3, pan: 0, clips: [clip('keys.wav', 0, 16)], plugins: [plugin('REM'), plugin('Ducker', '', 'Drums')] },
      { name: 'Drums', gain: 0, pan: 0.2, clips: [clip('drums.wav', 0, null, true)], plugins: [] },
      { name: 'Lead', gain: -9, pan: 0, clips: [notesClip(0, lead, { round: 4, length: 12 }), notesClip(12, [note(57, 0, 4)])], plugins: [plugin('Synth')] },
      { name: 'Fill', gain: -6, pan: -0.4, clips: [clip('fill.wav', 12, 4)], plugins: [plugin('REM', 'softer-reverb'), plugin('Starter')] },
    ],
    master: { gain: 0, plugins: [] },
    pluginFolder: '/Users/me/Library/Application Support/dawbox/Plugins',
    available: [plugin('REM'), plugin('REM', 'softer-reverb'), plugin('Starter'), plugin('Ducker'), plugin('Synth')],
    warnings: [],
  };

  for (const track of state.tracks) Object.assign(track, { mute: false, solo: false });
  let playing = false;
  let beat = 0;
  let added = 0;

  const trackFor = (command) => (command.track === 'master' ? state.master : state.tracks[command.track]);
  const histories = new Map(); // by a track's clips and the place among them: its notes before each change, and each undo

  function historyOf(command) {
    const { clips } = trackFor(command);
    if (!clips[command.clip]?.notes) throw new Error(`That track has no clip ${command.clip} of notes`);
    if (!histories.has(clips)) histories.set(clips, new Map());
    if (!histories.get(clips).has(command.clip)) histories.get(clips).set(command.clip, { done: [], undone: [] });
    return histories.get(clips).get(command.clip);
  }

  function putNotes(command, notes) {
    const { clips } = trackFor(command);
    clips[command.clip] = notesClip(clips[command.clip].at, notes, clips[command.clip].made);
    setLength();
  }

  function step(command, from, to) {
    if (from.length === 0) return;
    to.push(trackFor(command).clips[command.clip].notes);
    putNotes(command, from.pop());
  }

  /** What an instrument starts with: middle C for the length of the loop. */
  const heldNote = () => notesClip(state.loop.start, [note(60, 0, state.loop.end - state.loop.start)]);

  /** How much there is to show: everything that plays, to the next bar. */
  function setLength() {
    const ends = state.tracks.flatMap((track) => track.clips.map((each) => each.at + (each.length ?? 0)));
    state.length = Math.ceil(Math.max(state.loop.end, ...ends) / 4) * 4;
  }

  const everyPlugin = () => [...state.tracks, state.master].flatMap((track) => track.plugins);

  const commands = {
    play: () => (playing = true),
    toggle: () => (playing = !playing),
    stop: () => (playing ? (playing = false) : (beat = state.loop.on ? state.loop.start : 0)),
    locate: (command) => (beat = command.beat),
    setTempo: (command) => (state.tempo = command.tempo),
    setGain: (command) => (trackFor(command).gain = command.gain),
    setPan: (command) => (trackFor(command).pan = command.pan),
    setMute: (command) => (trackFor(command).mute = command.on),
    setSolo: (command) => (trackFor(command).solo = command.on),
    soloOnly(command) {
      state.tracks.forEach((track, i) => (track.solo = i === command.track));
      trackFor(command).mute = false;
    },
    setBypass: (command) => (trackFor(command).plugins[command.slot].bypass = command.on),
    new() {
      histories.clear();
      playing = false;
      beat = 0;
      Object.assign(state, { file: '', name: 'Untitled', unsaved: false, tempo: 120, length: 4,
        loop: { on: false, start: 0, end: 16 }, render: { from: 0, beats: null, tail: 0 },
        tracks: [], master: { gain: 0, plugins: [] } });
    },
    refreshPlugins() {},
    reloadPlugins() {
      for (const item of everyPlugin()) delete item.diskStatus;
    },
    renderOneLoop() {
      if (!state.loop.on) throw new Error('Turn on a loop before using it for the render.');
      state.render.from = 0;
      state.render.beats = null;
    },
    chooseInstall(command) {
      const chosen = plugin('New build', command.label);
      state.available = state.available.filter((each) => each.path !== chosen.path);
      state.available.push(chosen);
    },
    removeInstalled(command) {
      state.available = state.available.filter((item) => item.name !== command.name || item.label !== command.label);
    },
    removePlugin: (command) => trackFor(command).plugins.splice(command.slot, 1),

    // A sidechain names the track that feeds it, so it follows a rename and
    // goes when the track does.
    renameTrack(command) {
      const previous = trackFor(command).name;
      trackFor(command).name = command.name;
      everyPlugin().forEach((each) => each.sidechain === previous && (each.sidechain = command.name));
    },

    removeTrack(command) {
      const [removed] = state.tracks.splice(command.track, 1);
      everyPlugin().forEach((each) => each.sidechain === removed.name && (each.sidechain = ''));
    },

    setSidechain(command) {
      const chosen = trackFor(command).plugins[command.slot];
      const source = command.from === undefined ? null : state.tracks[command.from];

      if (!chosen.sidechainInput) throw new Error(`${chosen.name} has no sidechain input`);
      if (source && source === trackFor(command)) throw new Error(`"${source.name}" is the track the plugin is on. A plugin can't be fed from its own track`);

      chosen.sidechain = source ? source.name : '';
    },
    save: () => (state.unsaved = false),
    reload: () => (state.unsaved = false),

    setLoop(command) {
      if (command.on !== undefined) state.loop.on = command.on;

      if (command.start !== undefined) {
        if (command.end <= command.start) throw new Error(`The loop ends at beat ${command.end}, which is not after its start at beat ${command.start}`);
        state.loop = { on: true, start: command.start, end: command.end };
      }

      setLength();
    },

    addTrack(command) {
      const chosen = state.available.find((available) => available.path === command.plugin);
      if (state.tracks.length === 0) state.loop = { on: true, start: 0, end: 32 };
      state.tracks.push({ name: chosen.name, mute: false, solo: false, gain: 0, pan: 0, clips: [heldNote()], plugins: [{ ...chosen }] });
      setLength();
    },

    addNotes: (command) => trackFor(command).clips.push(heldNote()),

    setNotes(command) {
      const history = historyOf(command);
      if (command.revision !== undefined) state.noteRevision = command.revision;
      const before = trackFor(command).clips[command.clip].notes;
      if (JSON.stringify(before) === JSON.stringify(command.notes)) return;

      history.undone = [];
      history.done.push(before);
      putNotes(command, JSON.parse(JSON.stringify(command.notes)));
    },

    undo: (command) => step(command, historyOf(command).done, historyOf(command).undone),
    redo: (command) => step(command, historyOf(command).undone, historyOf(command).done),
    holdKey: () => {},

    addPlugin(command) {
      const chosen = state.available.find((available) => available.path === command.path);
      trackFor(command).plugins.push({ ...chosen });
    },

    // What the app would do after its dialogs.
    chooseAudio() {
      if (!state.tracks.length && !state.loop.on) state.loop = { on: true, start: 0, end: 8 };
      state.tracks.push({ name: `loop ${++added}`, gain: 0, pan: 0, mute: false, solo: false,
        clips: [clip(`loop ${added}.wav`, 0, 8)], plugins: [] });
      setLength();
    },
    chooseInstrument: () => commands.addTrack({ plugin: plugin('Synth').path }),
    choosePlugin: (command) => trackFor(command).plugins.push(plugin('Chosen')),
    chooseSaveAs: () => (state.unsaved = false),
    chooseOpen: () => {},
    openEditor: () => {},
    showPluginFolder: () => {},
  };

  const quiet = new Set(['new', 'chooseInstall', 'removeInstalled', 'refreshPlugins', 'reloadPlugins', 'play', 'stop', 'toggle', 'locate', 'save', 'reload', 'chooseSaveAs', 'chooseOpen', 'openEditor', 'showPluginFolder', 'holdKey']);

  function run(command) {
    let problem = '';

    try {
      if (!commands[command.do]) throw new Error(`dawbox has no command called "${command.do}"`);

      commands[command.do](command);
      if (!quiet.has(command.do)) state.unsaved = true;
    } catch (error) {
      problem = error.message;
    }

    // The answer comes a moment later, and what went wrong after it, as from the real one.
    const answer = JSON.parse(JSON.stringify(state));
    if (answer.loop.on && answer.render.beats === null) {
      answer.render.from = answer.loop.start;
      answer.render.beats = answer.loop.end - answer.loop.start;
    }

    setTimeout(() => {
      emit('state', answer);
      if (problem) emit('problem', problem);
    }, 5);
  }

  window.dawboxMock = {
    addEventListener(event, listener) {
      listeners.set(event, [...(listeners.get(event) ?? []), listener]);
    },

    emitEvent(event, payload) {
      if (event === 'command') run(payload);
      if (event === 'ready') emit('state', JSON.parse(JSON.stringify(state)));
      if (event === 'log') console.log(payload);
    },
  };

  // The transport and the meters, thirty times a second like the real thing.
  setInterval(() => {
    if (playing) {
      // Seeking to the end or beyond it plays straight through. Only a
      // transport that crosses the end of the loop wraps around.
      const { on, start, end } = state.loop;
      const wraps = on && beat < end;
      beat += (state.tempo / 60) * (1 / 30);
      if (wraps && beat >= end) beat = start + (beat - end) % (end - start);
    }

    const soloing = state.tracks.some((track) => track.solo);
    const level = (track) => (playing && !track.mute && (!soloing || track.solo) ? 10 ** (track.gain / 20) * (0.25 + 0.25 * Math.abs(Math.sin(beat * Math.PI))) : 0);

    emit('meters', {
      playing,
      beat,
      peaks: state.tracks.map(level),
      master: playing ? 10 ** (state.master.gain / 20) * 0.5 : 0,
    });
  }, 33);
}
