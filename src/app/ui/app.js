// dawbox's window.
//
// This page decides nothing. The Controller (src/engine/Controller.cpp) holds
// the session; the page draws the state it reports and sends back the same
// plain commands anything else could send: { do: "play" }, { do: "setGain", ... }.
// A few commands are for the app around the page, because they need a dialog
// or a window: chooseOpen, chooseSaveAs, chooseAudio, chooseInstrument,
// choosePlugin, openEditor, showPluginFolder.
//
// The piano roll that opens on a clip of notes is in notes.js.
//
// Opened in a browser instead of inside dawbox, it talks to a stand-in
// (mock.js), which is how to work on how it looks without building anything.

'use strict';

const native = typeof window.__JUCE__ !== 'undefined';
const backend = native ? window.__JUCE__.backend : window.dawboxMock;
const send = (what, fields = {}) => backend.emitEvent('command', { do: what, ...fields });

const errors = [];

window.addEventListener('error', (event) => {
  errors.push(event.message);
  backend.emitEvent('log', `error: ${event.message} (${event.filename}:${event.lineno})`);
});

const $ = (id) => document.getElementById(id);

function el(tag, properties = {}, ...children) {
  const node = Object.assign(document.createElement(tag), properties);
  node.append(...children);
  return node;
}

let state = null; // what the Controller last reported
let shape = ''; // the tracks, clips and plugins the rows were last built for
let strips = []; // the controls of each track's strip, to update without rebuilding
let masterStrip = null;
let meterLevels = new Map(); // what each meter is showing, in decibels
let problemTimer = 0;

//==============================================================================
// Numbers as they are shown.

const quietest = -60; // the bottom of a fader, which means off

function gainText(gain) {
  return gain <= quietest ? 'off' : `${gain > 0 ? '+' : ''}${gain.toFixed(1)} dB`;
}

function panText(pan) {
  const amount = Math.round(Math.abs(pan) * 100);
  return amount === 0 ? 'C' : `${pan < 0 ? 'L' : 'R'}${amount}`;
}

function positionText(beat) {
  const perBar = state ? state.beatsPerBar : 4;
  return `${Math.floor(beat / perBar + 1e-9) + 1}.${Math.floor((beat % perBar) + 1e-9) + 1}`;
}

/** Sets a box's value unless it is being typed in. */
function show(input, value) {
  if (document.activeElement !== input) input.value = value;
}

//==============================================================================
// A strip: a name, a gain fader, a pan (not on the master), a meter, plugins.

/** `middle` is where a double-click puts it back to: 0 dB, or centre. */
function fader(label, min, max, step, toText, whenMoved, middle = 0) {
  const slider = el('input', { type: 'range', min, max, step });
  const value = el('span', { className: 'value' });

  slider.addEventListener('pointerdown', () => (slider.held = true));
  slider.addEventListener('pointerup', () => (slider.held = false));
  slider.addEventListener('pointercancel', () => (slider.held = false));

  slider.addEventListener('input', () => {
    value.textContent = toText(Number(slider.value));
    whenMoved(Number(slider.value));
  });

  slider.addEventListener('dblclick', () => {
    slider.value = middle;
    slider.dispatchEvent(new Event('input'));
    slider.dispatchEvent(new Event('change'));
  });

  const set = (number) => {
    value.textContent = toText(number);

    // A fader being dragged is ahead of what the Controller last reported.
    if (!slider.held) slider.value = number;
  };

  return { nodes: [el('span', { textContent: label }), slider, value], slider, set };
}

function pluginList(track, plugins) {
  const list = el('div', { className: 'plugins' });

  plugins.forEach((plugin, slot) => {
    const remove = el('button', { className: 'x', textContent: '×', title: 'Remove this plugin' });

    remove.addEventListener('click', (event) => {
      event.stopPropagation();
      send('removePlugin', { track, slot });
    });

    const chip = el(
      'span',
      { className: 'plugin', title: `${plugin.path}\nClick to open its window` },
      el('span', { textContent: plugin.name }),
    );

    if (plugin.label) chip.append(el('small', { textContent: plugin.label }));

    // For a plugin with a sidechain input: the track that feeds it.
    if (plugin.sidechainInput) {
      const feed = el('button', {
        className: plugin.sidechain ? 'sidechain fed' : 'sidechain',
        textContent: `sc: ${plugin.sidechain || 'none'}`,
        title: "Sidechain: the track that feeds this plugin's sidechain input",
      });

      feed.addEventListener('click', (event) => {
        event.stopPropagation();
        openSidechainMenu(event.currentTarget, track, slot);
      });

      chip.append(feed);
    }

    chip.append(remove);
    chip.addEventListener('click', () => send('openEditor', { track, slot }));
    list.append(chip);
  });

  const add = el('button', { className: 'add-plugin', textContent: '+', title: 'Add a plugin' });
  add.addEventListener('click', (event) => openPluginMenu(event.currentTarget, track));
  list.append(add);

  return list;
}

function buildStrip(track, index) {
  const isMaster = index === 'master';
  const name = el('span', { className: 'track-name', textContent: isMaster ? 'Master' : track.name });
  const title = el('div', { className: 'title' }, name);

  if (!isMaster) {
    name.title = 'Double-click to rename';
    name.addEventListener('dblclick', () => rename(name, index));

    const remove = el('button', { className: 'x', textContent: '×', title: 'Remove this track' });
    remove.addEventListener('click', () => send('removeTrack', { track: index }));
    title.append(remove);
  }

  const gain = fader('Gain', quietest, 6, 0.1, gainText, (value) =>
    send('setGain', { track: index, gain: value <= quietest ? -120 : value }),
  );

  const faders = el('div', { className: 'faders' }, ...gain.nodes);
  let pan = null;

  if (!isMaster) {
    pan = fader('Pan', -1, 1, 0.01, panText, (value) => send('setPan', { track: index, pan: value }));
    faders.append(...pan.nodes);
  }

  const level = el('i');
  faders.append(el('div', { className: 'meter' }, level));

  const strip = el('div', { className: 'strip' }, title, faders, pluginList(index, track.plugins));

  return {
    node: strip,
    level,
    update(latest) {
      if (!isMaster && !name.isContentEditable && name.tagName === 'SPAN') name.textContent = latest.name;
      gain.set(Math.max(quietest, latest.gain));
      if (pan) pan.set(latest.pan);
    },
  };
}

function rename(name, index) {
  const box = el('input', { type: 'text', className: 'track-name', value: name.textContent });
  let finished = false;

  const finish = (keep) => {
    if (finished) return;
    finished = true;

    const chosen = box.value.trim();
    box.replaceWith(name);

    if (keep && chosen && chosen !== name.textContent) send('renameTrack', { track: index, name: chosen });
  };

  box.addEventListener('blur', () => finish(true));
  box.addEventListener('keydown', (event) => {
    if (event.key === 'Enter') finish(true);
    if (event.key === 'Escape') finish(false);
    event.stopPropagation();
  });

  name.replaceWith(box);
  box.select();
}

//==============================================================================
// The rows: built again only when the tracks, clips or plugins have changed.
// Faders and names are updated in place, so a drag is never interrupted.

function buildRows() {
  const tracks = $('tracks');
  tracks.replaceChildren();
  strips = [];

  state.tracks.forEach((track, index) => {
    const strip = buildStrip(track, index);
    const lane = el('div', { className: 'lane' });

    track.clips.forEach((clip, place) => {
      // A looped clip with no length of its own plays to the end of what is shown.
      const length = clip.length ?? state.length - clip.at;

      const box = el('div', {
        className: `clip${clip.loop ? ' looped' : ''}${clip.notes ? ' notes' : ''}`,
        textContent: clip.loop ? `↻ ${clip.name}` : clip.name,
        title: clip.notes ? `${clip.name}\nClick to write in it` : clip.name,
        style: `left: ${(clip.at / state.length) * 100}%; width: ${(length / state.length) * 100}%`,
      });

      if (clip.notes) {
        box.dataset.place = `${index} ${place}`;
        box.addEventListener('click', () => openNotes(index, place));
      }

      lane.append(box);
    });

    // An instrument with nothing to play yet.
    if (track.clips.length === 0 && track.plugins.some((plugin) => plugin.takesMidi)) {
      const add = el('button', { className: 'add-notes', textContent: '+ Add notes' });
      add.addEventListener('click', () => send('addNotes', { track: index }));
      lane.append(add);
    }

    strips.push(strip);
    tracks.append(el('div', { className: 'row track' }, strip.node, lane));
  });

  masterStrip = buildStrip(state.master, 'master');
  $('master').replaceChildren(masterStrip.node, el('div', { className: 'lane' }));

  $('empty-hint').textContent =
    state.tracks.length === 0
      ? 'Add a loop, or any audio file: the first one sets the loop to its own length. Or an instrument, which comes with a note to play.'
      : '';

  meterLevels = new Map();
}

function drawRuler() {
  const bars = state.length / state.beatsPerBar;
  const every = Math.max(1, Math.ceil(bars / 32)); // number every bar until they would crowd
  const ruler = $('ruler');

  ruler.replaceChildren();

  for (let bar = 0; bar < bars; bar += every)
    ruler.append(el('span', { textContent: bar + 1, style: `left: ${(bar / bars) * 100}%` }));

  $('content').style.setProperty('--bar', `${(state.beatsPerBar / state.length) * 100}%`);

  const shade = $('loop-shade');
  shade.classList.toggle('off', !state.loop.on);
  shade.style.left = `${(state.loop.start / state.length) * 100}%`;
  shade.style.width = `${((state.loop.end - state.loop.start) / state.length) * 100}%`;
}

function onState(latest) {
  const previous = state || latest;
  state = latest;

  document.title = `dawbox: ${state.name}`;
  $('name').textContent = state.name;
  $('name').title = state.file || 'Not saved yet';
  $('name').classList.toggle('unsaved', state.unsaved);
  $('reload').disabled = !state.file;

  show($('tempo'), Number(state.tempo.toFixed(2)));
  $('loopOn').checked = state.loop.on;
  show($('loopFrom'), Number((state.loop.start / state.beatsPerBar + 1).toFixed(3)));
  show($('loopBars'), Number(((state.loop.end - state.loop.start) / state.beatsPerBar).toFixed(3)));

  const latestShape = JSON.stringify([
    state.length,
    state.beatsPerBar,
    state.tracks.map((track) => [track.clips.map((clip) => ({ ...clip, notes: Boolean(clip.notes) })), track.plugins]),
    state.master.plugins,
  ]);

  if (latestShape !== shape) {
    buildRows();
    shape = latestShape;
  }

  state.tracks.forEach((track, index) => strips[index].update(track));
  masterStrip.update(state.master);
  drawRuler();
  updateNotesEditor(previous);
  showStatus();
}

//==============================================================================
// The moving parts: the playhead, the position, the meters.

function showLevel(key, bar, peak) {
  const now = peak > 1e-6 ? 20 * Math.log10(peak) : -200;

  // Up at once, down at an even pace, so a short peak can be seen.
  const shown = Math.max(now, (meterLevels.get(key) ?? -200) - 1.5);
  meterLevels.set(key, shown);

  bar.style.width = `${Math.min(100, Math.max(0, ((shown - quietest) / (6 - quietest)) * 100))}%`;
}

function onMeters(meters) {
  if (!state) return;

  $('play').classList.toggle('playing', meters.playing);
  $('position').textContent = positionText(meters.beat);

  const width = $('overlay').clientWidth;
  $('playhead').style.transform = `translateX(${Math.min(1, meters.beat / state.length) * width}px)`;

  moveNotesPlayhead(meters.beat);

  meters.peaks.forEach((peak, index) => strips[index] && showLevel(index, strips[index].level, peak));
  if (masterStrip) showLevel('master', masterStrip.level, meters.master);
}

//==============================================================================
// The line at the bottom: what went wrong, or what to know.

function showStatus(problem) {
  const status = $('status');

  if (problem) {
    status.textContent = problem;
    status.title = problem;
    status.className = 'problem';
    clearTimeout(problemTimer);
    problemTimer = setTimeout(() => {
      status.className = '';
      showStatus();
    }, 12000);
    return;
  }

  if (status.className !== '' && problemTimer) return; // leave a message up until its time is over

  status.className = '';
  status.textContent = state.warnings.length > 0 ? state.warnings.join('  •  ') : state.file || '';
  status.title = status.textContent;
}

function onProblem(problem) {
  forgetSentNotes();
  problemTimer = 0;
  showStatus(problem);
}

/** Something worth knowing that is not a problem: shown for a few seconds. */
function onNotice(notice) {
  const status = $('status');
  status.className = 'notice';
  status.textContent = notice;
  clearTimeout(problemTimer);
  problemTimer = setTimeout(() => {
    status.className = '';
    showStatus();
  }, 6000);
}

//==============================================================================
// The list that opens under a button: from a plugin "+" or "Add instrument",
// what is in dawbox's own plugin folder; from a plugin's "sc", the tracks that
// can feed it.

function closeMenu() {
  $('menu').hidden = true;
}

function menuItem(label, detail, whenChosen) {
  const row = el('button', { textContent: label });
  if (detail) row.append(el('small', { textContent: detail }));

  row.addEventListener('click', () => {
    closeMenu();
    whenChosen();
  });

  return row;
}

function openMenu(button, rows) {
  const menu = $('menu');
  menu.replaceChildren(...rows);

  const place = button.getBoundingClientRect();
  menu.hidden = false;
  menu.style.left = `${Math.min(place.left, window.innerWidth - menu.offsetWidth - 8)}px`;
  menu.style.top = `${Math.min(place.bottom + 4, window.innerHeight - menu.offsetHeight - 8)}px`;
}

function openPluginMenu(button, track) {
  const rows = [];

  if (state.available.length === 0) rows.push(el('p', { textContent: "dawbox's plugin folder is empty." }));

  for (const plugin of state.available)
    rows.push(menuItem(plugin.name, plugin.label, () => send('addPlugin', { track, path: plugin.path })));

  rows.push(
    el('hr'),
    menuItem('Choose a file…', '', () => send('choosePlugin', { track })),
    menuItem('Show the plugin folder', '', () => send('showPluginFolder')),
  );

  openMenu(button, rows);
}

function openInstrumentMenu(button) {
  const rows = state.available
    .filter((plugin) => plugin.mayBeInstrument)
    .map((plugin) => menuItem(plugin.name, plugin.label, () => send('addTrack', { plugin: plugin.path })));

  if (rows.length === 0) rows.push(el('p', { textContent: "There is no instrument in dawbox's plugin folder." }));

  rows.push(
    el('hr'),
    menuItem('Choose a file…', '', () => send('chooseInstrument')),
    menuItem('Show the plugin folder', '', () => send('showPluginFolder')),
  );

  openMenu(button, rows);
}

function openSidechainMenu(button, track, slot) {
  const plugin = (track === 'master' ? state.master : state.tracks[track]).plugins[slot];
  const rows = [el('p', { textContent: 'Sidechain from' })];

  // Every track but the plugin's own. The Controller refuses a choice that
  // would have tracks feeding each other in a circle, and says why.
  state.tracks.forEach((other, index) => {
    if (index !== track)
      rows.push(menuItem(other.name, other.name === plugin.sidechain ? '✓' : '', () => send('setSidechain', { track, slot, from: index })));
  });

  rows.push(el('hr'), menuItem('Nothing', plugin.sidechain ? '' : '✓', () => send('setSidechain', { track, slot })));
  openMenu(button, rows);
}

document.addEventListener('pointerdown', (event) => {
  if (!event.target.closest('#menu, .add-plugin, .sidechain, #addInstrument')) closeMenu();
});

//==============================================================================
// The top bar.

$('play').addEventListener('click', () => send('toggle'));
$('rewind').addEventListener('click', () => send('locate', { beat: state.loop.on ? state.loop.start : 0 }));
$('open').addEventListener('click', () => send('chooseOpen'));
$('reload').addEventListener('click', () => send('reload'));
$('save').addEventListener('click', () => send('save'));
$('saveAs').addEventListener('click', () => send('chooseSaveAs'));
$('addAudio').addEventListener('click', () => send('chooseAudio'));
$('addInstrument').addEventListener('click', (event) => openInstrumentMenu(event.currentTarget));

$('tempo').addEventListener('change', (event) => send('setTempo', { tempo: Number(event.target.value) }));
$('loopOn').addEventListener('change', (event) => send('setLoop', { on: event.target.checked }));

function sendLoop() {
  const start = (Number($('loopFrom').value) - 1) * state.beatsPerBar;
  send('setLoop', { start, end: start + Number($('loopBars').value) * state.beatsPerBar });
}

$('loopFrom').addEventListener('change', sendLoop);
$('loopBars').addEventListener('change', sendLoop);

/** A click on a ruler moves the playhead to the nearest beat. */
function locateAt(ruler, event) {
  const place = ruler.getBoundingClientRect();
  send('locate', { beat: Math.max(0, Math.round(((event.clientX - place.left) / place.width) * state.length)) });
}

$('ruler').addEventListener('click', (event) => locateAt($('ruler'), event));

window.addEventListener('keydown', (event) => {
  const typing = event.target instanceof HTMLInputElement && (event.target.type === 'number' || event.target.type === 'text');

  if (event.code === 'Space' && !typing) {
    event.preventDefault();
    send('toggle');
  } else if (event.metaKey && event.key.toLowerCase() === 's') {
    event.preventDefault();
    send(event.shiftKey ? 'chooseSaveAs' : 'save');
  } else if (event.metaKey && event.key.toLowerCase() === 'o') {
    event.preventDefault();
    send('chooseOpen');
  } else if (event.metaKey && event.key.toLowerCase() === 'r') {
    event.preventDefault();
    location.reload();
  } else if (event.key === 'Enter' && typing) {
    event.target.blur();
  } else if (event.key === 'Escape' && !$('menu').hidden) {
    closeMenu();
  } else if (!typing && notesKey(event)) {
    event.preventDefault();
  }
});

// A button that keeps the focus would be pressed again by the next Space.
document.addEventListener('click', (event) => event.target.closest('button')?.blur());

//==============================================================================
/** What is on screen, for dawbox's self-test to read back. */
window.dawboxSelfTest = () => ({
  native,
  name: $('name').textContent,
  tracks: document.querySelectorAll('.track').length,
  clips: document.querySelectorAll('.clip').length,
  plugins: document.querySelectorAll('.plugin').length,
  notes: editing && document.querySelectorAll('.note:not(.echo)').length, // in the clip that is open, if one is
  sidechains: [...document.querySelectorAll('.sidechain')].map((button) => button.textContent),
  available: state ? state.available.length : null,
  position: $('position').textContent,
  status: $('status').textContent,
  errors,
});

/** For DAWBOX_SELFTEST=notes: opens the first clip of notes and adds one at its
    start, above all the others, as clicking there would. */
window.dawboxSelfTestAddNote = () => {
  document.querySelector('.clip.notes').click();
  addNote({ at: 0, note: Math.max(59, ...editing.notes.map(({ note }) => note)) + 1 });
};

setUpNotesEditor();

backend.addEventListener('state', onState);
backend.addEventListener('meters', onMeters);
backend.addEventListener('problem', onProblem);
backend.addEventListener('notice', onNotice);
backend.emitEvent('ready', {});
