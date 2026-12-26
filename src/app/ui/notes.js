// Writing notes: the piano roll that opens under the tracks when a clip of
// notes is clicked.
//
// It keeps to the rule of app.js. The Controller holds the notes. This draws
// them, moves its own copy about while the pointer is down, and when it comes
// up sends all the clip's notes back in one setNotes: one step to undo.
//
// Notes are as the state gives them: { note, at, length, velocity }, `at` in
// beats from the start of the clip. The roll shows the same stretch of time as
// the lanes above it, so everything is placed as a share of state.length.

'use strict';

const rowHeight = 12; // of one key, in pixels; the style sheet's --row
const noteNames = ['C', 'C#', 'D', 'D#', 'E', 'F', 'F#', 'G', 'G#', 'A', 'A#', 'B'];

// The grids notes keep to, coarsest first: what each is called, and its size in beats.
const grids = [
  ['Bar', () => state.beatsPerBar],
  ['1/4', () => 1],
  ['1/8', () => 0.5],
  ['1/16', () => 0.25],
  ['1/32', () => 0.125],
  ['Off', () => 0],
];

// The clip that is open: { track, clip, notes, selected, known, pending }.
// `selected` holds places in `notes`. `known` is the last host snapshot.
// `pending` is the latest revision still waiting for the host.
let editing = null;
let lastNoteRevision = 0;
let drag = null; // what the pointer is doing, from when it goes down
let grid = grids[1];
let gridWasChosen = false; // by hand: until then it follows what is in the clip
let nextLength = 1; // for the next note: as long, and as hard, as the last one touched
let nextVelocity = 100;
let zoom = 1; // 1 is in line with the tracks
let shownRange = ''; // the stretch of time the view was last set to
let addedAt = 0; // when a note was last added, to tell a double-click on nothing from one on a note
let velocityFader = null;

/** A note's name, with middle C (60) as C3, as scenarios write it. */
const noteName = (number) => `${noteNames[number % 12]}${Math.floor(number / 12) - 2}`;

const copyOf = ({ note, at, length, velocity }) => ({ note, at, length, velocity });
const clamp = (value, lowest, highest) => Math.max(lowest, Math.min(highest, value));
const share = (beats) => `${(beats / state.length) * 100}%`;
const tidy = (beats) => Math.round(beats * 1e6) / 1e6;
const isWhole = (number) => Math.abs(number - Math.round(number)) < 1e-6;

const openClip = () => state.tracks[editing.track]?.clips[editing.clip];

/** Where notes in the open clip have to end, in beats from its start: where it
    goes round or is cut off, or else the end of what is shown. */
const roomIn = (clip) => clip.room ?? state.length - clip.at;

/** The place on the grid nearest to one in the clip. The grid is the song's. */
function snap(at, clip, round = Math.round) {
  const size = grid[1]();
  return size === 0 ? at : round((clip.at + at) / size) * size - clip.at;
}

//==============================================================================
// Hearing a note as it is written: its key is held down on the track's plugin
// for as long as the pointer is, and long enough to be heard after a click.

let heard = null; // { track, note, since }
let heardTimer = 0;

function hear(note, velocity) {
  clearTimeout(heardTimer);
  if (heard && heard.note === note && heard.track === editing.track) return;

  heard = { track: editing.track, note, since: performance.now() };
  send('holdKey', { track: heard.track, note, velocity });
}

function stopHearing() {
  if (!heard) return;
  clearTimeout(heardTimer);

  heardTimer = setTimeout(
    () => {
      if (heard.track < state.tracks.length) send('holdKey', { track: heard.track });
      heard = null;
    },
    Math.max(0, 350 - (performance.now() - heard.since)),
  );
}

//==============================================================================
// Opening and closing.

// Avoid serialising every clip to compare notes on each mixer adjustment.
function sameNotes(left, right) {
  if (left === right) return true;
  if (!left || !right || left.length !== right.length) return false;
  for (let i = 0; i < left.length; ++i) {
    const a = left[i], b = right[i];
    if (a.note !== b.note || a.at !== b.at || a.length !== b.length || a.velocity !== b.velocity) return false;
  }
  return true;
}

/** Takes up the notes the state has, unless they are from before what was sent. */
function takeUpNotes() {
  const known = openClip().notes;
  if (editing.pending > state.noteRevision) return;

  if (known.length !== editing.notes.length) editing.selected.clear();
  editing.notes = known.map(copyOf);
  editing.known = known;
  editing.pending = 0;
}

function openNotes(track, clip) {
  editing = { track, clip, notes: [], selected: new Set(), known: null, pending: 0 };
  takeUpNotes();
  drag = null;
  shownRange = '';

  const { notes } = editing;
  const last = notes[notes.length - 1];

  // The coarsest grid that everything in the clip is on already.
  if (!gridWasChosen) {
    const start = openClip().at;
    const suits = ([, size]) => size() > 0 && notes.every(({ at, length }) => isWhole((start + at) / size()) && isWhole(length / size()));
    grid = notes.length === 0 ? grids[1] : grids.find(suits) || grids[3];
  }

  nextLength = last ? last.length : grid[1]() || 1;
  nextVelocity = last ? last.velocity : 100;

  $('notes').hidden = false;
  drawNotesEditor();

  // With what is in the clip in the middle, or middle C.
  const numbers = notes.length > 0 ? notes.map(({ note }) => note) : [60];
  const middle = (Math.min(...numbers) + Math.max(...numbers)) / 2;
  $('notes').scrollTop = (127.5 - middle) * rowHeight - ($('notes').clientHeight - $('roll-ruler').offsetHeight) / 2;

  revealEditedTrack();
}

function revealEditedTrack() {
  const row = $('tracks').children[editing.track];
  const available = $('session').clientHeight - $('ruler-row').offsetHeight;
  row.scrollIntoView({ block: row.offsetHeight > available ? 'start' : 'nearest' });
}

function closeNotes() {
  stopHearing();
  editing = null;
  drag = null;
  $('notes').hidden = true;
  markOpenClip();
}

/** For each new state: takes up what has become of the clip. */
function updateNotesEditor(previous) {
  if (!editing) return;

  // When a track has gone, the one that is open may have, or have moved. And
  // in another session it is another clip. (Saving elsewhere changes the file
  // too, but not the tracks.)
  const isAnother = state.file !== previous.file && JSON.stringify(state.tracks) !== JSON.stringify(previous.tracks);

  if (!openClip()?.notes || state.tracks.length < previous.tracks.length || isAnother) {
    closeNotes();
    return;
  }

  if (drag) return; // until it ends

  // Holding a key and dragging a fader can return the same state many times.
  const before = previous.tracks[editing.track]?.clips[editing.clip];
  const clip = openClip();
  if (previous !== state && !editing.pending && before && before.at === clip.at && before.room === clip.room
      && before.length === clip.length && before.loop === clip.loop && sameNotes(editing.known, clip.notes)
      && previous.tracks[editing.track].name === state.tracks[editing.track].name
      && state.length === previous.length && state.beatsPerBar === previous.beatsPerBar
      && state.loop.on === previous.loop.on && state.loop.start === previous.loop.start && state.loop.end === previous.loop.end) return;

  takeUpNotes();
  drawNotesEditor();
}

/** When something was refused, it may have been the notes: back to those there are. */
function forgetSentNotes() {
  if (!editing) return;
  editing.pending = 0;
  updateNotesEditor(state);
}

/** Sends the notes as they are here now. */
function sendNotes() {
  // Replies to earlier edits may arrive between two more keystrokes.
  lastNoteRevision = Math.max(lastNoteRevision, state.noteRevision) + 1;
  editing.pending = lastNoteRevision;
  send('setNotes', { track: editing.track, clip: editing.clip, notes: editing.notes, revision: editing.pending });
}

function deleteSelected() {
  if (editing.selected.size === 0) return;
  editing.notes = editing.notes.filter((_, index) => !editing.selected.has(index));
  editing.selected.clear();
  sendNotes();
}

function addNote(place) {
  const clip = openClip();
  const room = roomIn(clip);

  // Before the clip, or where it has gone round or been cut off, a note would not be played.
  if (place.at < 0 || place.at >= room) return;

  const at = tidy(Math.max(0, snap(place.at, clip, Math.floor)));
  editing.notes.push({ note: place.note, at, length: tidy(Math.min(nextLength, room - at)), velocity: nextVelocity });
  editing.selected = new Set([editing.notes.length - 1]);
  addedAt = performance.now();
  sendNotes();

  // After it is sent: if it is under the playhead it is being played by now.
  hear(place.note, nextVelocity);
  stopHearing();
}

//==============================================================================
// Drawing.

function markOpenClip() {
  document.querySelectorAll('.clip.notes').forEach((node) =>
    node.classList.toggle('open', editing !== null && node.dataset.place === `${editing.track} ${editing.clip}`),
  );
}

function drawNotesEditor() {
  const clip = openClip();

  $('notes-name').textContent = state.tracks[editing.track].name;
  $('notes-count').textContent = clip.name;
  $('fit').textContent = state.loop.on ? 'Fit loop' : 'Fit all';
  [...$('grid').children].forEach((button, index) => pressed(button, grids[index] === grid));
  markOpenClip();

  followLoop(clip);
  drawLines();
  drawNotes();
}

/** Shows the loop from side to side, whenever it or the song's length changes.
    With the loop round everything there is, that is in line with the tracks. */
function followLoop(clip) {
  const { on, start, end } = state.loop;
  const clipEnd = clip.length === null ? state.length : clip.at + clip.length;
  const range = on && clip.at < end && clipEnd >= start ? [start, end] : [0, state.length];
  const key = JSON.stringify([range, state.length]);

  if (key === shownRange) return;
  shownRange = key;
  setZoom(state.length / (range[1] - range[0]));
  $('notes').scrollLeft = (range[0] / state.length) * $('roll').clientWidth;
}

function setZoom(wanted) {
  const viewWidth = $('notes').clientWidth - $('notes-side').offsetWidth;
  zoom = clamp(wanted, 1, Math.max(1, (240 * state.length) / viewWidth)); // at most 240 pixels to a beat
  $('notes-content').style.setProperty('--zoom', zoom);
}

/** Zooms, keeping what is under the pointer where it is. */
function zoomAround(wanted, clientX) {
  const before = $('roll').getBoundingClientRect();
  const along = clamp((clientX - before.left) / before.width, 0, 1);

  setZoom(wanted);
  const after = $('roll').getBoundingClientRect();
  $('notes').scrollLeft += after.left + along * after.width - clientX;
  drawLines();
}

function drawLines() {
  const beatWidth = $('roll').clientWidth / state.length;
  const bar = state.beatsPerBar;

  // The finest lines that don't crowd: the grid's if they fit, or beats, or bars.
  const sizes = [grid[1](), 1, bar].filter((size) => size > 0).sort((a, b) => a - b);
  // Keep the grid bounded for long scenarios and very high zoom levels.
  const size = sizes.find((candidate) => candidate * beatWidth >= 5) || bar * Math.ceil(5 / (bar * beatWidth));
  const step = size * Math.max(1, Math.ceil(state.length / size / 4096));
  const lines = [];
  const numbers = [];

  for (let i = 0; i * step < state.length - 1e-6; ++i) {
    const kind = isWhole((i * step) / bar) ? 'bar' : isWhole(i * step) ? 'beat' : '';
    lines.push(el('i', { className: kind, style: `left: ${share(i * step)}` }));
  }

  const every = Math.max(1, Math.ceil(28 / (bar * beatWidth)), Math.ceil(state.length / bar / 512)); // number every bar until they would crowd
  for (let i = 0; i * bar < state.length - 1e-6; i += every)
    numbers.push(el('span', { textContent: i + 1, style: `left: ${share(i * bar)}` }));

  $('roll-lines').replaceChildren(...lines);
  $('roll-ruler').replaceChildren(...numbers);
}

function drawNotes() {
  const clip = openClip();
  const room = roomIn(clip);
  const nodes = [];

  const clipEnd = clip.length === null ? state.length : clip.at + clip.length;

  const draw = (note, index, start, isEcho) => {
    // What is past the room there is, is not played. A note that starts there
    // is kept, and shown to be one of those.
    const played = Math.min(note.length, room - note.at, isEcho ? clipEnd - start - note.at : Infinity);
    const isSelected = !isEcho && editing.selected.has(index);

    const node = el('div', {
      className: `note${isEcho || played <= 0 ? ' echo' : ''}${isSelected ? ' selected' : ''}`,
      textContent: noteName(note.note),
      style: `left: ${share(start + note.at)}; width: ${share(played > 0 ? played : note.length)}; top: ${(127 - note.note) * rowHeight}px`,
    });

    node.style.setProperty('--velocity', note.velocity / 127);
    nodes.push(node);
  };

  editing.notes.forEach((note, index) => draw(note, index, clip.at, false));

  // The other times round of a looped clip, to see and not to touch.
  if (clip.loop && editing.notes.length && clip.room > 0) {
    for (let repeat = 1; repeat < 1000 && nodes.length < 1000; ++repeat) {
      const start = clip.at + repeat * clip.room;
      if (start >= clipEnd) break;
      editing.notes.forEach((note, index) => start + note.at < clipEnd && draw(note, index, start, true));
    }
  }

  $('roll-notes').replaceChildren(...nodes);

  // Where nothing can be written is darker.
  $('roll-before').style.width = share(clip.at);
  $('roll-after').style.left = share(clip.at + room);

  const shade = $('roll-loop');
  shade.classList.toggle('off', !state.loop.on);
  shade.style.left = share(state.loop.start);
  shade.style.width = share(state.loop.end - state.loop.start);

  // The velocity is that of what is selected, or else what the next note will have.
  const [first] = editing.selected;
  velocityFader.set(first === undefined ? nextVelocity : editing.notes[first].velocity);
}

//==============================================================================
// The pointer. On a note it moves it, or by its end makes it longer; on nothing
// a click adds a note, and a drag selects those in a box.

function placeOf(event) {
  const area = $('roll-area').getBoundingClientRect();

  return {
    x: event.clientX - area.left,
    y: event.clientY - area.top,
    at: ((event.clientX - area.left) / area.width) * state.length - openClip().at,
    note: clamp(127 - Math.floor((event.clientY - area.top) / rowHeight), 0, 127),
  };
}

/** Where a note stops being played, in beats from the start of the clip. */
const endIn = (room, { at, length }) => (at < room ? Math.min(at + length, room) : at + length);

/** The note at a place, and whether it is held by its end. */
function noteAt(place) {
  const beatWidth = $('roll').clientWidth / state.length;
  const room = roomIn(openClip());
  let found = null;

  editing.notes.forEach((note, index) => {
    const width = Math.max(3, (endIn(room, note) - note.at) * beatWidth);
    const into = (place.at - note.at) * beatWidth;

    // A little past the end is still the end. Of several in one place it is
    // the one that is selected, or the last.
    if (note.note === place.note && into >= 0 && into < width + 3 && !(found && editing.selected.has(found.index)))
      found = { index, isEnd: into > width - Math.min(7, width / 3) };
  });

  return found;
}

function pointerDown(event) {
  if (event.button !== 0 || (event.ctrlKey && shortcut === '⌘') || drag) return;

  const place = placeOf(event);
  const hit = noteAt(place);
  const { notes, selected } = editing;
  const adds = event.shiftKey || event.metaKey || event.ctrlKey;

  if (hit && adds && selected.has(hit.index)) {
    selected.delete(hit.index);
    drawNotes();
    return;
  }

  $('roll-area').setPointerCapture(event.pointerId);
  drag = { kind: 'box', from: place, moved: false, before: notes.map(copyOf), selectedBefore: new Set(adds ? selected : []) };

  if (!hit) return;

  drag.kind = hit.isEnd ? 'end' : 'move';
  drag.held = hit.index;
  drag.wasSelected = selected.has(hit.index);

  if (!adds && !drag.wasSelected) selected.clear();
  selected.add(hit.index);
  nextLength = notes[hit.index].length;
  nextVelocity = notes[hit.index].velocity;
  if (drag.kind === 'move') hear(notes[hit.index].note, nextVelocity);
  drawNotes();
}

function pointerMove(event) {
  const place = placeOf(event);

  if (!drag) {
    const hit = noteAt(place);
    const isOutside = place.at < 0 || place.at >= roomIn(openClip());
    $('roll-area').style.cursor = hit ? (hit.isEnd ? 'ew-resize' : 'default') : isOutside ? 'not-allowed' : 'crosshair';
    return;
  }

  // Until it has gone somewhere it is a click and not a drag.
  if (!drag.moved && Math.hypot(place.x - drag.from.x, place.y - drag.from.y) < 4) return;
  drag.moved = true;

  if (drag.kind === 'move') dragNotes(place);
  else if (drag.kind === 'end') dragEnds(place);
  else dragBox(place);

  drawNotes();
  scrollTowards(event);
}

function dragNotes(place) {
  const { before, held, from } = drag;
  const clip = openClip();
  const chosen = [...editing.selected].map((index) => before[index]);

  const keys = clamp(
    Math.round((from.y - place.y) / rowHeight),
    -Math.min(...chosen.map(({ note }) => note)),
    127 - Math.max(...chosen.map(({ note }) => note)),
  );

  // By as much time as puts the note that is held on the grid. One that isn't
  // on it stays as it is until it is moved in time and not just up or down.
  const by = place.at - from.at;
  const goes = Math.abs(place.x - from.x) >= 4 && Math.abs(by) >= grid[1]() / 2;

  // All of them stay in the clip, or no further out of it than they were.
  const time = clamp(
    goes ? snap(before[held].at + by, clip) - before[held].at : 0,
    -Math.min(...chosen.map(({ at }) => at)),
    Math.max(0, roomIn(clip) - Math.max(...chosen.map(({ at, length }) => at + length))),
  );

  for (const index of editing.selected)
    editing.notes[index] = { ...before[index], note: before[index].note + keys, at: time === 0 ? before[index].at : tidy(before[index].at + time) };

  hear(editing.notes[held].note, editing.notes[held].velocity);
}

function dragEnds(place) {
  const { before, held, from } = drag;
  const clip = openClip();
  const room = roomIn(clip);

  const end = endIn(room, before[held]);
  const by = place.at - from.at;
  const time = Math.abs(by) >= grid[1]() / 2 ? snap(end + by, clip) - end : 0;

  for (const index of editing.selected) {
    const note = before[index];
    const shortest = Math.min(note.length, grid[1]() || 1 / 32);
    const length = clamp(endIn(room, note) + time - note.at, shortest, Math.max(shortest, room - note.at));
    editing.notes[index] = { ...note, length: time === 0 ? note.length : tidy(length) };
  }

  nextLength = editing.notes[held].length;
}

function dragBox(place) {
  const { from, selectedBefore } = drag;
  const [left, right] = [Math.min(from.x, place.x), Math.max(from.x, place.x)];
  const [top, bottom] = [Math.min(from.y, place.y), Math.max(from.y, place.y)];
  const [start, end] = [Math.min(from.at, place.at), Math.max(from.at, place.at)];

  editing.selected = new Set(selectedBefore);
  editing.notes.forEach(({ note, at, length }, index) => {
    const y = (127 - note) * rowHeight;
    if (at < end && at + length > start && y < bottom && y + rowHeight > top) editing.selected.add(index);
  });

  $('roll-box').hidden = false;
  $('roll-box').style.cssText = `left: ${left}px; top: ${top}px; width: ${right - left}px; height: ${bottom - top}px`;
}

/** Dragged past an edge of what is shown, the roll comes along. */
function scrollTowards({ clientX, clientY }) {
  const view = $('notes').getBoundingClientRect();
  const past = (value, low, high) => (value < low ? value - low : value > high ? value - high : 0) / 4;

  $('notes').scrollLeft += past(clientX, view.left + $('notes-side').offsetWidth, view.right);
  $('notes').scrollTop += past(clientY, view.top + $('roll-ruler').offsetHeight, view.bottom);
}

/** `keep` is false for a drag that was broken off: nothing has happened then. */
function endDrag(keep) {
  if (!drag) return;
  const { kind, moved, before, held, wasSelected, from } = drag;
  drag = null;
  $('roll-box').hidden = true;

  if (!keep) editing.notes = before;
  else if (moved && kind !== 'box') sendNotes();
  else if (!moved && kind === 'box') addNote(from);
  else if (!moved && wasSelected) editing.selected = new Set([held]); // a click on one of several leaves that one

  stopHearing();
  updateNotesEditor(state); // for anything that has changed meanwhile
}

//==============================================================================

function historyStep(redo) {
  send(redo ? 'redo' : 'undo', { track: editing.track, clip: editing.clip });
}

/** Move the selection together. Never shorten a note just to fit a nudge. */
function nudge(key, octave) {
  const vertical = key === 'arrowup' || key === 'arrowdown';
  const direction = key === 'arrowup' || key === 'arrowright' ? 1 : -1;
  const pitch = vertical ? direction * (octave ? 12 : 1) : 0;
  const time = vertical ? 0 : direction * (grid[1]() || 1 / 32);
  const room = roomIn(openClip());
  const notes = [...editing.selected].map((index) => editing.notes[index]);
  if (notes.some(({ note, at, length }) => note + pitch < 0 || note + pitch > 127
      || at + time < 0 || (time > 0 && at + time + length > room + 1e-6))) return;
  for (const each of notes) {
    each.note += pitch;
    if (time) each.at = tidy(each.at + time);
  }
  sendNotes();
  drawNotes();
  if (vertical) {
    hear(notes[0].note, notes[0].velocity);
    stopHearing();
    $('roll-notes').querySelector('.selected')?.scrollIntoView({ block: 'nearest', inline: 'nearest' });
  }
}

/** The keys that are the editor's while it is open. True if this was one. */
function notesKey(event) {
  if (!editing) return false;

  const command = event.metaKey || event.ctrlKey;
  const key = event.key.toLowerCase();

  if (drag) {
    if (key !== 'escape') return false;
    endDrag(false);
  } else if (key === 'backspace' || key === 'delete') {
    deleteSelected();
  } else if (command && key === 'z') {
    historyStep(event.shiftKey);
  } else if (!command && key.startsWith('arrow') && editing.selected.size && !(event.target instanceof HTMLInputElement)) {
    nudge(key, event.shiftKey);
  } else if (command && key === 'a') {
    editing.selected = new Set(editing.notes.keys());
    drawNotes();
  } else if (key === 'escape' && editing.selected.size > 0) {
    editing.selected.clear();
    drawNotes();
  } else if (key === 'escape') {
    closeNotes();
  } else {
    return false;
  }

  return true;
}

function setUpNotesEditor() {
  for (const each of grids) {
    const button = el('button', { textContent: each[0], title: 'What notes keep to' });

    // Someone who picks sixteenths wants to write some.
    button.addEventListener('click', () => {
      grid = each;
      gridWasChosen = true;
      nextLength = grid[1]() || nextLength;
      drawNotesEditor();
    });

    $('grid').append(button);
  }

  // It sets the velocity of what is selected, and of the next note. That is
  // sent when it is let go, so that it is one step to undo.
  const setVelocity = (value) => {
    nextVelocity = value;
    for (const index of editing.selected) editing.notes[index].velocity = value;
    drawNotes();
  };

  velocityFader = fader('Velocity', 1, 127, 1, String, setVelocity, 100);
  velocityFader.slider.addEventListener('change', () => editing.selected.size > 0 && sendNotes());
  $('velocity').append(...velocityFader.nodes);

  for (let number = 0; number < 128; number += 12)
    $('keys').append(el('span', { textContent: noteName(number), style: `top: ${(127 - number) * rowHeight}px` }));

  const area = $('roll-area');
  area.addEventListener('pointerdown', pointerDown);
  area.addEventListener('pointermove', pointerMove);
  area.addEventListener('pointerup', () => endDrag(true));
  area.addEventListener('pointercancel', () => endDrag(false));
  area.addEventListener('lostpointercapture', () => endDrag(false));

  area.addEventListener('dblclick', (event) => {
    const hit = noteAt(placeOf(event));
    if (!hit || performance.now() - addedAt < 600) return;
    editing.selected = new Set([hit.index]);
    deleteSelected();
  });

  // The keys beside the roll can be tried too.
  $('keys').addEventListener('pointerdown', (event) => {
    $('keys').setPointerCapture(event.pointerId);
    hear(placeOf(event).note, nextVelocity);
  });

  $('keys').addEventListener('lostpointercapture', stopHearing);

  $('roll-ruler').addEventListener('click', (event) => locateAt($('roll-ruler'), event));
  $('notes-close').addEventListener('click', closeNotes);
  $('undo').addEventListener('click', () => historyStep(false));
  $('redo').addEventListener('click', () => historyStep(true));
  $('fit').addEventListener('click', () => {
    shownRange = '';
    drawNotesEditor();
  });

  // Zooming: Cmd and the scroll wheel, or a pinch, which Safari's engine has
  // events of its own for.
  let zoomAtStart = 1;

  const zoomEvents = {
    wheel(event) {
      if (!event.metaKey && !event.ctrlKey) return;
      event.preventDefault();
      zoomAround(zoom * Math.exp(-event.deltaY * 0.01), event.clientX);
    },
    gesturestart(event) {
      event.preventDefault();
      zoomAtStart = zoom;
    },
    gesturechange(event) {
      event.preventDefault();
      zoomAround(zoomAtStart * event.scale, event.clientX);
    },
  };

  for (const [name, listener] of Object.entries(zoomEvents)) $('notes').addEventListener(name, listener, { passive: false });

  window.addEventListener('resize', () => {
    if (!editing) return;
    drawLines();
    revealEditedTrack();
  });
}
