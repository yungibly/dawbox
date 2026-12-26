// The Controller owns the scenario. The window draws the state it reports,
// sends plain commands, and receives the meters on a separate, faster path.
// A browser preview uses mock.js instead. The piano roll is in notes.js.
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
const shortcut = /Mac/.test(navigator.platform) ? '⌘' : 'Ctrl+';

function el(tag, properties = {}, ...children) {
  const node = Object.assign(document.createElement(tag), properties);
  node.append(...children);
  return node;
}

function button(className, title, action, ...children) {
  const node = el('button', { className, title }, ...children);
  node.setAttribute('aria-label', title);
  node.addEventListener('click', (event) => action(node, event));
  return node;
}

function icon(name) {
  const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
  svg.setAttribute('viewBox', '0 0 24 24');
  svg.setAttribute('aria-hidden', 'true');
  svg.append($(name + '-icon').cloneNode());
  svg.firstChild.removeAttribute('id');
  return svg;
}

function pressed(node, on) {
  const value = String(Boolean(on));
  if (node.getAttribute('aria-pressed') !== value) node.setAttribute('aria-pressed', value);
}

let state = null;
let strips = [];
let masterStrip = null;
let activeTrack = null;
const quietest = -60;
const gainText = (gain) => gain <= -120 ? 'Off' : `${gain > 0 ? '+' : ''}${gain.toFixed(1)} dB`;
const panText = (pan) => Math.abs(pan) < 0.005 ? 'C' : `${pan < 0 ? 'L' : 'R'}${Math.round(Math.abs(pan) * 100)}`;
const trackFor = (index) => index === 'master' ? state.master : state.tracks[index];

function positionText(beat) {
  // Positions in scenarios are quarter notes. In 6/8 the counter counts eighths.
  const ticks = Math.floor((beat * state.timeSignature[1]) / 4 + 1e-6);
  const perBar = state.timeSignature[0];
  return `${Math.floor(ticks / perBar) + 1}.${(ticks % perBar) + 1}`;
}

function show(input, value) {
  if (document.activeElement !== input && input.value !== String(value)) input.value = value;
}

//==============================================================================
// A mixer strip. Keep controls alive through state updates so a drag isn't
// interrupted. Coalesce the many input events from a pointer into one per frame.

function fader(label, min, max, step, toText, whenMoved, middle = 0, value = el('span', { className: 'value' })) {
  const slider = el('input', { type: 'range', min, max, step, title: label + ' • Double-click to reset' });
  slider.setAttribute('aria-label', label);
  const set = (number) => {
    if (slider.valueAsNumber !== clamp(number, min, max)) slider.value = number;
    const text = toText(number);
    if (value.textContent === text) return;
    value.textContent = text;
    slider.setAttribute('aria-valuetext', text);
  };
  slider.addEventListener('input', () => {
    set(slider.valueAsNumber);
    whenMoved(slider.valueAsNumber);
  });
  slider.addEventListener('dblclick', () => {
    slider.value = middle;
    slider.dispatchEvent(new Event('input'));
    slider.dispatchEvent(new Event('change'));
  });
  return { nodes: [el('span', { textContent: label }), slider, value], slider, set };
}

function mixerFader(index, isPan) {
  let frame = 0;
  const push = () => {
    cancelAnimationFrame(frame);
    frame = 0;
    if (!slider.isConnected) return;
    const number = slider.valueAsNumber;
    if (isPan) send('setPan', { track: index, pan: number });
    else send('setGain', { track: index, gain: number <= quietest ? -120 : number });
  };
  const schedule = () => { if (!frame) frame = requestAnimationFrame(push); };
  // The precision fields also reach the wider gain range that a scenario can set.
  const label = isPan ? 'Pan in percent (−100 left to 100 right)' : 'Gain in dB (−120 to 24)';
  const value = button('value', label, (node) => {
    const track = trackFor(index);
    const box = el('input', {
      type: 'number', className: 'value', value: isPan ? tidy(track.pan * 100) : track.gain,
      min: isPan ? -100 : -120, max: isPan ? 100 : 24, step: 'any', title: label,
    });
    editField(node, box, label, () => {
      if (isPan) send('setPan', { track: index, pan: box.valueAsNumber / 100 });
      else send('setGain', { track: index, gain: box.valueAsNumber });
    });
  });
  const { nodes, slider, set } = isPan
    ? fader('Pan', -1, 1, 0.01, panText, schedule, 0, value)
    : fader('Gain', quietest, 6, 0.1, gainText, schedule, 0, value);

  // Push before the user can switch scenarios.
  slider.addEventListener('change', () => { if (frame) push(); });
  return {
    nodes,
    update(number) {
      if (!frame && !slider.matches(':active')) set(number);
    },
  };
}

function pluginList(track, plugins) {
  const list = el('div', { className: 'plugins' });

  plugins.forEach((plugin, slot) => {
    const target = { track, slot };
    const power = button('power', 'Bypass ' + plugin.name, () =>
      send('setBypass', { ...target, on: !trackFor(track).plugins[slot].bypass }), icon('power'));

    const open = button('editor', `Open ${plugin.name}\n${plugin.path}`, () => send('openEditor', target),
      el('span', { textContent: plugin.name }));
    if (plugin.label) open.append(el('small', { textContent: plugin.label }));

    const disk = button('disk', 'Retry loading plugins', () => send('reloadPlugins'), icon('reload'), el('span'));
    disk.hidden = true;
    const chip = el('div', { className: 'plugin' }, power, open, disk);
    if (plugin.sidechainInput) {
      const feed = button('sidechain', 'Sidechain input', (node) => openSidechainMenu(node, track, slot),
        `sc: ${plugin.sidechain || 'none'}`);
      feed.classList.toggle('fed', Boolean(plugin.sidechain));
      chip.append(feed);
    }

    chip.append(button('icon', plugin.name + ' details and removal', (node) => openMenu(node, [
      el('strong', { textContent: [plugin.name, plugin.label].filter(Boolean).join(' · ') }),
      el('p', { textContent: [plugin.version, `${plugin.latency} samples of latency`].filter(Boolean).join(' · ') }),
      el('p', { className: 'path', textContent: plugin.path }),
      el('hr'),
      menuItem('Remove from ' + (track === 'master' ? 'master' : 'track'), '', () => send('removePlugin', target), 'danger'),
    ]), icon('arrow')));
    list.append(chip);
  });

  list.append(button('add-plugin', 'Add a plugin', (node) => openLibrary(node, track), plugins.length ? '+' : '+ Plugin'));
  return list;
}

function soloTrack(track, exclusive) {
  if (exclusive) send('soloOnly', { track });
  else send('setSolo', { track, on: !trackFor(track).solo });
}

// A rebuild can fail or disappear while the previous build keeps playing.
// Keep its warning on the slot until the host reports that it matches again.
function updateDiskStatus(disk, slot) {
  const missing = slot.diskStatus === 'missing';
  const label = missing ? 'Missing' : slot.diskStatus === 'changed' ? 'Changed' : '';
  if (disk.lastChild.textContent === label) return;
  disk.hidden = !label;
  disk.lastChild.textContent = label;
  if (!label) return;
  disk.classList.toggle('missing', missing);
  const action = missing ? 'Restore the file, then click to reload all plugins.' : 'Click to reload all plugins.';
  disk.title = `${slot.name} is ${slot.diskStatus} on disk. The previous build is loaded. ${action}`;
  disk.setAttribute('aria-label', disk.title);
}

function buildStrip(index) {
  const master = index === 'master';
  const track = trackFor(index);
  const name = el('span', { className: 'track-name', id: 'track-' + index, textContent: master ? 'Master' : track.name });
  const title = el('div', { className: 'title' }, name);
  const gain = mixerFader(index, false);
  const faders = el('div', { className: 'faders' }, ...gain.nodes);
  const pan = master ? null : mixerFader(index, true);
  let mute, solo;

  if (!master) {
    title.prepend(el('span', { className: 'number', textContent: String(index + 1).padStart(2, '0') }));
    name.title = 'Double-click to rename';
    name.addEventListener('dblclick', () => rename(name, index));
    mute = button('mute', 'Mute (M)', () => send('setMute', { track: index, on: !trackFor(index).mute }), 'M');
    solo = button('solo', 'Solo (S) • Shift-click for this track only', (_, event) => soloTrack(index, event.shiftKey), 'S');
    title.append(mute, solo, button('icon', 'Track actions', (node) => openMenu(node, [
      menuItem('Rename track', '', () => rename(name, index)),
      el('hr'),
      menuItem('Remove track', '', () => send('removeTrack', { track: index }), 'danger'),
    ]), icon('more')));
    faders.append(...pan.nodes);
  }

  const meter = makeMeter();
  const plugins = pluginList(index, track.plugins);
  const strip = el('div', { className: 'strip' }, title, faders);
  if (!master) strip.append(meter.node, plugins);

  return {
    node: strip, meter, plugins,
    update(latest, soloing) {
      if (!master) {
        if (name.textContent !== latest.name) name.textContent = latest.name;
        pressed(mute, latest.mute);
        pressed(solo, latest.solo);
        strip.parentNode.classList.toggle('silent', latest.mute || (soloing && !latest.solo));
        pan.update(latest.pan);
      }
      gain.update(latest.gain);
      latest.plugins.forEach((slot, i) => {
        const chip = plugins.children[i];
        chip.classList.toggle('bypassed', Boolean(slot.bypass));
        pressed(chip.firstChild, slot.bypass);
        updateDiskStatus(chip.querySelector('.disk'), slot);
      });
    },
  };
}

function rename(name, index) {
  const box = el('input', { type: 'text', className: 'track-name', value: name.textContent });
  editField(name, box, 'Track name', (chosen) => send('renameTrack', { track: index, name: chosen }));
}

function editField(display, box, label, commit) {
  box.setAttribute('aria-label', label);
  const original = box.value;
  let finished = false;
  const finish = (keep) => {
    // Replacing a focused input can itself synchronously fire blur.
    if (finished || !box.isConnected) return;
    finished = true;
    const chosen = box.value.trim();
    box.replaceWith(display);
    if (keep && chosen && chosen !== original) commit(chosen);
  };
  box.addEventListener('blur', () => finish(true));
  box.addEventListener('keydown', (event) => {
    if (event.key === 'Enter') finish(true);
    if (event.key === 'Escape') finish(false);
    event.stopPropagation();
  });
  display.replaceWith(box);
  box.focus();
  box.select();
}

//==============================================================================
// The arrangement. Each thumbnail is drawn once, from the actual source peaks
// or MIDI notes. Only redraw when a clip changes, never on a meter tick.

function drawClip(canvas, clip, length) {
  const ctx = canvas.getContext('2d');
  const { width, height } = canvas;
  const cycle = clip.notes ? clip.room || length : clip.sourceLength;
  if (!length || !cycle) return;

  ctx.fillStyle = 'white';
  const scale = width / length;
  if (clip.notes) {
    if (!clip.notes.length) return;
    let low = 127, high = 0;
    for (const { note } of clip.notes) {
      low = Math.min(low, note);
      high = Math.max(high, note);
    }
    const repeats = clip.loop ? Math.min(width, Math.ceil(length / cycle)) : 1;
    for (let repeat = 0; repeat < repeats; ++repeat) {
      const at = repeat * cycle;
      ctx.globalAlpha = at === 0 ? 1 : 0.6;
      for (const note of clip.notes) {
        const duration = Math.min(note.length, cycle - note.at, length - at - note.at);
        if (duration <= 0) continue;
        const y = 0.5 + ((high + low) / 2 - note.note) / Math.max(8, high - low + 2);
        ctx.fillRect((at + note.at) * scale, y * height - 4, Math.max(1, duration * scale - 2), 8);
      }
    }
  } else if (clip.wave) {
    const peaks = clip.wave.match(/../g).map((hex) => parseInt(hex, 16));
    const span = peaks.length / (cycle * scale);
    for (let x = 0; x < width; ++x) {
      if (!clip.loop && x >= cycle * scale) break;
      let peak = 0;
      // Keep transients even if several peak bins share a pixel.
      const start = Math.floor(x * span);
      const end = Math.min(Math.ceil((x + 1) * span), (clip.loop ? start : 0) + peaks.length);
      for (let i = start; i < end; ++i) peak = Math.max(peak, peaks[i % peaks.length]);
      const size = Math.max(1, Math.sqrt(peak / 255) * height);
      ctx.fillRect(x, (height - size) / 2, 1, size);
    }
  }
}

function clipNode(clip, index, place) {
  const length = clip.length ?? state.length - clip.at;
  const action = clip.notes ? () => openNotes(index, place) : () => send('setLoop', { start: clip.at, end: clip.at + length });
  const caption = el('span', { textContent: clip.name });
  if (clip.loop) caption.prepend(icon('loop'));
  const box = button('clip', `${clip.name} • ${clip.notes ? 'Edit notes' : 'Loop this clip'}`, action, caption);
  box.style.left = share(clip.at);
  box.style.width = share(length);
  box.classList.toggle('notes', Boolean(clip.notes));
  box.dataset.place = `${index} ${place}`;

  if (length > 0 && (clip.notes || clip.wave)) {
    const canvas = el('canvas', { width: clamp(Math.round((length / state.length) * 1600), 64, 1600), height: 96 });
    box.append(canvas);
    drawClip(canvas, clip, length);
  }
  return box;
}

function drawLane(lane, track, index) {
  lane.replaceChildren();
  // Simultaneous clips on one track share the space vertically. Keep each
  // note clip reachable, including clips under an indefinite audio loop.
  const ends = [];
  const clips = track.clips.map((clip, place) => ({ clip, node: clipNode(clip, index, place) }));
  for (const item of clips.sort((a, b) => a.clip.at - b.clip.at)) {
    const free = ends.findIndex((end) => end <= item.clip.at + 1e-9);
    item.row = free < 0 ? ends.length : free;
    ends[item.row] = item.clip.length === null ? state.length : item.clip.at + item.clip.length;
  }
  lane.style.minHeight = ends.length > 1 ? ends.length * 53 + 'px' : '';
  for (const { node, row } of clips) {
    if (ends.length > 1) {
      node.style.top = `calc(${row * 100 / ends.length}% + 3px)`;
      node.style.bottom = `calc(${(ends.length - row - 1) * 100 / ends.length}% + 3px)`;
    }
    lane.append(node);
  }
  if (!track.clips.length && track.plugins.some((plugin) => plugin.takesMidi))
    lane.append(button('add-notes', 'Add notes', () => send('addNotes', { track: index }), '+ Add notes'));
}

function buildRows() {
  closeMenu();
  const tracks = $('tracks');
  tracks.replaceChildren();
  strips = state.tracks.map((track, index) => {
    const strip = buildStrip(index);
    const lane = el('div', { className: 'lane' });
    drawLane(lane, track, index);
    strip.lane = lane;
    const row = el('div', { className: 'row track' }, strip.node, lane);
    row.dataset.track = index;
    row.classList.toggle('active', activeTrack === index);
    row.setAttribute('role', 'group');
    row.setAttribute('aria-labelledby', 'track-' + index);
    tracks.append(row);
    return strip;
  });

  masterStrip = buildStrip('master');
  $('master').replaceChildren(masterStrip.node, masterStrip.meter.node, masterStrip.plugins);
  $('empty').hidden = state.tracks.length !== 0;
  $('content').hidden = !$('empty').hidden;
  if ($('empty').hidden) $('ruler-row').prepend($('add'));
  else $('openEmpty').before($('add'));
}

function drawRuler() {
  if (!state || $('content').hidden || !$('ruler').clientWidth) return;
  const bars = state.length / state.beatsPerBar;
  const spacing = $('ruler').clientWidth / bars;
  const every = Math.max(1, Math.ceil(36 / spacing));
  const labels = $('bars');
  labels.replaceChildren();
  for (let bar = 0; bar < bars; bar += every)
    labels.append(el('span', { textContent: bar + 1, style: `left: ${(bar / bars) * 100}%` }));
  $('content').style.setProperty('--bar', share(every * state.beatsPerBar));
  $('content').style.setProperty('--beat', spacing / state.timeSignature[0] > 12 ? share(4 / state.timeSignature[1]) : '100%');
}

function drawLoop({ on, start, end }) {
  for (const node of [$('loop-shade'), $('brace')]) {
    node.hidden = !on;
    node.style.left = share(start);
    node.style.width = share(end - start);
  }
}

function showTransport() {
  show($('tempo'), Number(state.tempo.toFixed(2)));
  $('signature').textContent = state.timeSignature.join('/');
  pressed($('loopOn'), state.loop.on);
  show($('loopFrom'), Number((state.loop.start / state.beatsPerBar + 1).toFixed(4)));
  show($('loopBars'), Number(((state.loop.end - state.loop.start) / state.beatsPerBar).toFixed(4)));

  const { render, loop } = state;
  const differs = loop.on && render?.beats != null &&
    (Math.abs(render.from - loop.start) > 1e-6 || Math.abs(render.beats - (loop.end - loop.start)) > 1e-6);
  $('renderRange').hidden = !differs;
  if (differs) $('renderRange').textContent = 'Render · ' + rangeText(render.from, render.beats);
}

function sameChain(a, b) {
  return a.length === b.length && a.every((plugin, index) => {
    const other = b[index];
    return plugin.path === other.path && plugin.name === other.name && plugin.label === other.label
      && plugin.version === other.version && plugin.latency === other.latency && plugin.sidechain === other.sidechain
      && plugin.takesMidi === other.takesMidi && plugin.sidechainInput === other.sidechainInput;
  });
}

function sameClips(left, right) {
  return left.length === right.length && left.every((clip, j) => {
    const other = right[j];
    return clip.at === other.at && clip.length === other.length && clip.name === other.name && clip.loop === other.loop
      && clip.wave === other.wave && clip.sourceLength === other.sourceLength && clip.room === other.room
      && sameNotes(clip.notes, other.notes);
  });
}

function onState(latest) {
  const previous = state;
  if (previous && latest.noteRevision < previous.noteRevision) return;
  state = latest;
  if (state.name !== previous?.name || state.unsaved !== previous?.unsaved || state.file !== previous?.file) {
    document.title = `dawbox: ${state.name}`;
    $('name').textContent = state.name;
    $('name').classList.toggle('unsaved', state.unsaved);
    $('file').title = state.file || 'Scenario menu';
    $('file').setAttribute('aria-label', `${state.name}${state.unsaved ? ', edited' : ''} • Scenario menu`);
  }
  $('reload').disabled = !state.file;
  $('installed').textContent = state.available.length;
  $('sampleRate').textContent = `${state.sampleRate / 1000} kHz`;
  showTransport();

  const rebuild = !previous || previous.file !== state.file || previous.tracks.length !== state.tracks.length
    || !sameChain(previous.master.plugins, state.master.plugins)
    || state.tracks.some((track, i) => !sameChain(previous.tracks[i].plugins, track.plugins));
  if (rebuild) {
    if (!previous || previous.file !== state.file || previous.tracks.length > state.tracks.length) activeTrack = null;
    buildRows();
  }

  const soloing = state.tracks.some((track) => track.solo);
  state.tracks.forEach((track, index) => {
    if (!rebuild && (previous.length !== state.length || !sameClips(previous.tracks[index].clips, track.clips)))
      drawLane(strips[index].lane, track, index);
    strips[index].update(track, soloing);
  });
  masterStrip.update(state.master);

  if (rebuild || state.length !== previous.length || state.beatsPerBar !== previous.beatsPerBar) {
    drawRuler();
    movePlayheads();
  }
  drawLoop(state.loop);
  updateNotesEditor(previous || latest);
  if (rebuild && editing) markOpenClip();
  if (previous && previous.file === state.file && previous.tracks.length < state.tracks.length)
    $('tracks').lastElementChild.scrollIntoView({ block: 'nearest' });
  if (menuRefresh && JSON.stringify(state.available) !== JSON.stringify(previous.available)) menuRefresh();
  showStatus();
}

//==============================================================================
// Meters. The full width of each meter represents -60 to +6 dB. Translate the
// mask over a fixed scale. Neither meters nor playheads need layout reads.

function makeMeter() {
  let level = quietest;
  let held = -Infinity;
  const mask = el('i');
  const peak = button('peak', 'Reset peak hold', () => {
    held = -Infinity;
    peak.textContent = '−∞';
    peak.classList.remove('over');
  }, '−∞');

  return {
    node: el('div', { className: 'meter' }, el('div', { className: 'scale' }, mask), peak),
    update(value) {
      if (value <= 0 && level === quietest) return;
      const db = value > 0 ? 20 * Math.log10(value) : -Infinity;
      if (db > held && db > quietest) {
        held = db;
        peak.textContent = db.toFixed(1);
        peak.classList.toggle('over', db > 0);
      }
      const next = clamp(Math.max(db, level - 1.5), quietest, 6);
      if (level === next) return;
      level = next;
      mask.style.transform = `translateX(${((level - quietest) / (6 - quietest)) * 100}%)`;
    },
  };
}

// Keep each moving layer one pixel wide, even for tall sessions. Observe the
// lanes, including zoom in the piano roll, instead of measuring on every tick.
let lastBeat = 0;
let laneWidth = 0;
let rollWidth = 0;

function movePlayheads() {
  if (!state) return;
  const at = Math.min(1, lastBeat / state.length);
  $('playhead').style.transform = `translateX(${at * laneWidth}px)`;
  if (editing) $('roll-playhead').style.transform = `translateX(${at * rollWidth}px)`;
}

const sizes = new ResizeObserver((entries) => {
  for (const { target, contentRect } of entries) {
    if (target === $('overlay')) laneWidth = contentRect.width;
    else rollWidth = contentRect.width;
  }
  movePlayheads();
});
sizes.observe($('overlay'));
sizes.observe($('roll'));

function onMeters(meters) {
  if (!state) return;
  const play = $('play');
  if (play.classList.contains('playing') !== meters.playing) {
    play.classList.toggle('playing', meters.playing);
    const action = meters.playing ? 'Stop' : 'Play';
    play.title = action + ' (Space)';
    play.setAttribute('aria-label', action);
  }
  const position = positionText(meters.beat);
  if ($('position').textContent !== position) $('position').textContent = position;
  if (lastBeat !== meters.beat) {
    lastBeat = meters.beat;
    movePlayheads();
  }

  meters.peaks.forEach((peak, index) => strips[index]?.meter.update(peak));
  masterStrip.meter.update(meters.master);
}

//==============================================================================
// Status and warnings. Click to read or copy a longer message.

let messageTimer = 0;

function showStatus(message = '', type = '') {
  if (!message && messageTimer) return;
  const status = $('status');
  const warnings = state?.warnings || [];
  const hint = state?.tracks.length ? 'Click the ruler to seek. Drag to set the loop.' : 'Press P to manage plugins.';
  const text = message || warnings.join(' • ') || state?.file || hint;
  status.className = type || (warnings.length ? 'warning' : '');
  if (status.textContent !== text) status.textContent = status.title = text;
  if (message) {
    clearTimeout(messageTimer);
    messageTimer = setTimeout(() => {
      messageTimer = 0;
      showStatus();
    }, type === 'problem' ? 12000 : 6000);
  }
}

function onProblem(problem) {
  forgetSentNotes();
  showStatus(problem, 'problem');
}

//==============================================================================
// Popovers share focus, keyboard navigation and dismissal.

let menuOwner = null;
let menuRefresh = null;
const menu = $('menu');

function closeMenu() {
  if (!menuOwner) return;
  menu.hidden = true;
  menuOwner.setAttribute('aria-expanded', 'false');
  if (menu.contains(document.activeElement)) menuOwner.focus({ preventScroll: true });
  menuOwner = menuRefresh = null;
  menu.replaceChildren();
}

function menuItem(label, detail, whenChosen, style = '') {
  const row = button(style, label, () => {
    closeMenu();
    whenChosen();
  }, el('span', { textContent: label }));
  if (detail) row.append(el('small', { textContent: detail }));
  return row;
}

function positionMenu() {
  const place = menuOwner.getBoundingClientRect();
  const left = Math.max(6, Math.min(place.left, window.innerWidth - menu.offsetWidth - 6));
  const above = place.top - menu.offsetHeight - 4;
  const below = place.bottom + 4;
  const bottom = window.innerHeight - menu.offsetHeight - 6;
  menu.style.left = `${left}px`;
  menu.style.top = `${below <= bottom ? below : above >= 6 ? above : bottom}px`;
}

function openMenu(owner, rows, style = '') {
  const previous = menuOwner;
  closeMenu();
  if (owner === previous) return false;
  menuOwner = owner;
  owner.setAttribute('aria-expanded', 'true');
  menu.className = style;
  menu.setAttribute('aria-label', owner.title || owner.textContent);
  menu.replaceChildren(...rows);
  menu.hidden = false;
  menu.scrollTop = 0;
  positionMenu();
  menu.tabIndex = -1;
  const focus = menu.querySelector('input') || menu.querySelector('button:enabled') || menu;
  focus.focus({ preventScroll: true });
  return true;
}

function openSidechainMenu(node, track, slot) {
  const plugin = trackFor(track).plugins[slot];
  const rows = [el('strong', { textContent: 'Sidechain from' })];
  state.tracks.forEach((other, index) => {
    if (index !== track)
      rows.push(menuItem(other.name, other.name === plugin.sidechain ? '✓' : '', () => send('setSidechain', { track, slot, from: index })));
  });
  rows.push(el('hr'), menuItem('None', plugin.sidechain ? '' : '✓', () => send('setSidechain', { track, slot })));
  openMenu(node, rows);
}

// The picker and manager show the same private builds. Opening either asks
// the app to reread its folder without instantiating any plugin.
function openLibrary(owner, target) {
  const manage = target === undefined;
  const instrument = target === 'instrument';
  const title = manage ? 'Plugin library' : instrument ? 'Add instrument' : 'Add plugin';
  const search = el('input', { type: 'search', placeholder: 'Search names and labels' });
  search.setAttribute('aria-label', 'Search plugins');
  const list = el('div', { className: 'results' });
  const rows = [
    el('div', { className: 'heading' }, el('strong', { textContent: title }),
      button('icon', 'Refresh library', () => send('refreshPlugins'), icon('reload')),
      button('icon', 'Show plugin folder', () => send('showPluginFolder'), icon('open'))),
    search, list,
  ];

  if (manage) {
    const label = el('input', { type: 'text', placeholder: 'Build label (optional)', title: 'Use a label to keep another build alongside the default' });
    label.setAttribute('aria-label', 'Build label');
    rows.push(el('div', { className: 'install' }, label, button('', 'Install VST3', () =>
      send('chooseInstall', { label: label.value.trim() }), 'Install VST3…')));
  } else {
    rows.push(menuItem('Choose a VST3 file…', '', () => instrument ? send('chooseInstrument') : send('choosePlugin', { track: target })));
  }

  const render = () => {
    const term = search.value.trim().toLowerCase();
    const available = state.available.filter((item) =>
      (!instrument || item.mayBeInstrument) && `${item.name} ${item.label}`.toLowerCase().includes(term));
    const inUse = new Map();
    for (const track of [...state.tracks, state.master]) {
      for (const { path } of track.plugins) {
        if (!inUse.has(path)) inUse.set(path, new Set());
        inUse.get(path).add(track.name || 'Master');
      }
    }
    list.replaceChildren();

    for (const item of available) {
      const missing = item.status === 'missingBinary';
      const active = inUse.get(item.path);
      const usage = active && (manage ? 'On ' + [...active].join(', ') : 'In use');
      const info = [item.kind, item.version, usage, manage && !item.managed && 'Manual', missing && 'Missing binary'].filter(Boolean).join(' · ');
      const name = el('span', { className: 'build-name' }, item.name);
      if (item.label) name.append(el('em', { textContent: item.label }));
      const title = [item.path, item.build && 'Build ' + item.build, !item.managed && 'Move this manual copy aside before installing another build here.'].filter(Boolean).join('\n');
      const detail = el('div', { className: 'detail', title }, name, el('small', { textContent: info }));
      if (manage) {
        const row = el('div', { className: 'build' }, detail);
        if (item.managed && !active)
          row.append(button('remove', 'Remove installed copy of ' + item.name, () =>
            send('removeInstalled', { name: item.name, label: item.label }), 'Remove…'));
        list.append(row);
      } else {
        const row = button('build', [item.name, item.label].filter(Boolean).join(' '), () => {
          closeMenu();
          if (instrument) send('addTrack', { plugin: item.path });
          else send('addPlugin', { track: target, path: item.path });
        }, detail);
        row.disabled = missing;
        list.append(row);
      }
      list.lastChild.classList.toggle('missing', missing);
    }
    if (!available.length)
      list.append(el('p', { textContent: term ? 'No matching builds.' : instrument ? 'No instruments installed.' : 'No plugins installed.' }));
    positionMenu();
  };

  if (!openMenu(owner, rows, 'library')) return;
  search.addEventListener('input', render);
  search.addEventListener('keydown', (event) => {
    if (event.key === 'Enter') list.querySelector('button.build:enabled')?.click();
    if (event.key === 'ArrowDown') {
      event.preventDefault();
      list.querySelector('button:enabled')?.focus();
    }
  });
  menuRefresh = render;
  render();
  send('refreshPlugins');
}

menu.addEventListener('keydown', (event) => {
  if (event.defaultPrevented) return;
  const backwards = event.key === 'ArrowUp' || (event.key === 'Tab' && event.shiftKey);
  if (!backwards && event.key !== 'ArrowDown' && event.key !== 'Tab') return;
  const items = [...menu.querySelectorAll('input, button:enabled')];
  if (!items.length) {
    if (event.key === 'Tab') closeMenu();
    return;
  }
  const next = items.indexOf(event.target) + (backwards ? -1 : 1);
  items[(next + items.length) % items.length]?.focus();
  event.preventDefault();
});

function selectTrack(event) {
  const row = event.target.closest('.track, #master');
  if (!row) return;
  $('tracks').children[activeTrack]?.classList.remove('active');
  activeTrack = row.id === 'master' ? null : Number(row.dataset.track);
  if (activeTrack !== null) row.classList.add('active');
}

document.addEventListener('focusin', selectTrack);
document.addEventListener('pointerdown', (event) => {
  if (!menu.contains(event.target) && !menuOwner?.contains(event.target)) closeMenu();
  selectTrack(event);
});

window.addEventListener('resize', () => {
  drawRuler();
  if (menuOwner) positionMenu();
});
$('session').addEventListener('scroll', () => {
  // Only the rows move. The library, header, ruler and master stay put.
  if ($('tracks').contains(menuOwner)) closeMenu();
});

//==============================================================================
// File actions and transport.

const files = [
  ['New scenario', 'N', 'new'], ['Open…', 'O', 'chooseOpen'], ['Save', 'S', 'save'],
  ['Save as…', 'Shift+S', 'chooseSaveAs'], ['Reload from disk', 'R', 'reload'],
];

function rangeText(from, beats) {
  const bars = tidy(beats / state.beatsPerBar);
  return `${bars} ${bars === 1 ? 'bar' : 'bars'} from bar ${tidy(from / state.beatsPerBar + 1)}`;
}

// Setting the range changes the scenario. It doesn't overwrite any files.
function renderOptions() {
  const { loop, render } = state;
  return [
    el('strong', { textContent: 'Render range' }),
    el('p', { textContent: rangeText(render.from, render.beats) + (render.tail ? ` + ${tidy(render.tail)} s tail` : '') }),
    menuItem('Use loop for render', rangeText(loop.start, loop.end - loop.start), () => send('renderOneLoop')),
  ];
}

$('renderRange').addEventListener('click', () => openMenu($('renderRange'), renderOptions()));
$('file').addEventListener('click', () => {
  const rows = files.map(([name, key, action]) => {
    const item = menuItem(name, shortcut + key, () => send(action));
    item.disabled = action === 'reload' && !state.file;
    return item;
  });
  if (!$('renderRange').hidden) rows.push(el('hr'), ...renderOptions());
  rows.push(el('hr'), menuItem('About Dawbox', 'AGPLv3', showAbout));
  openMenu($('file'), rows);
});

function showAbout() {
  const version = native ? window.__JUCE__.initialisationData.version[0] : 'preview';
  openMenu($('file'), [
    el('strong', { textContent: 'Dawbox ' + version }),
    el('p', { textContent: '© 2026 Dawbox contributors' }),
    el('p', { textContent: 'You may modify and redistribute Dawbox under the GNU AGPL version 3. Dawbox comes without warranty.' }),
    el('hr'),
    menuItem('Read the licence', '↗', () => backend.emitEvent('licence', {})),
    menuItem('Source and release notes', '↗', () => backend.emitEvent('release', {})),
  ], 'help');
}

$('help').addEventListener('click', () => {
  const shortcuts = [
    ['Play / stop', 'Space'], ['Back to start', 'Home'], ['Loop on / off', 'L'], ['Plugin library', 'P'],
    ['Set loop', 'Drag ruler'], ['Loop an audio clip', 'Click clip'], ['Reset a fader', 'Double-click'],
    ['Mute / solo active track', 'M / S'], ['Solo just this track', 'Shift + S'],
    ['Set gain or pan', 'Click value'], ['Bypass a plugin', 'Power button'], ['Reset peak hold', 'Click peak'],
    ['Move selected notes', 'Arrows'], ['Transpose an octave', 'Shift + ↑ / ↓'],
    ['Zoom piano roll', shortcut + 'scroll'], ['Undo note edit', shortcut + 'Z'], ['Close', 'Esc'],
  ];
  const rows = shortcuts.map(([action, key]) => el('div', { className: 'hint' }, action, el('kbd', { textContent: key })));
  rows.push(el('hr'),
    el('p', { textContent: 'Put two builds on separate tracks. Shift-click S to switch between them.' }),
    el('p', { textContent: 'Click Missing or Changed on a plugin to retry loading from disk.' }),
    el('p', { textContent: 'If the render differs from the loop, click its range below to match them before saving.' }));
  openMenu($('help'), rows, 'help');
});

$('status').addEventListener('click', () => openMenu($('status'), [el('p', { className: 'path', textContent: $('status').textContent })]));
$('library').addEventListener('click', () => openLibrary($('library')));
$('play').addEventListener('click', () => send('toggle'));
$('rewind').addEventListener('click', () => send('locate', { beat: state.loop.on ? state.loop.start : 0 }));
$('open').addEventListener('click', () => send('chooseOpen'));
$('openEmpty').addEventListener('click', () => send('chooseOpen'));
$('reload').addEventListener('click', () => send('reload'));
$('save').addEventListener('click', () => send('save'));
$('addAudio').addEventListener('click', () => send('chooseAudio'));
$('addInstrument').addEventListener('click', () => openLibrary($('addInstrument'), 'instrument'));
$('loopOn').addEventListener('click', () => send('setLoop', { on: !state.loop.on }));

for (const field of document.querySelectorAll('#bar input')) {
  field.addEventListener('change', () => {
    if (!Number.isFinite(field.valueAsNumber)) {
      field.value = field.defaultValue;
      field.blur();
      showTransport();
    } else if (field === $('tempo')) {
      send('setTempo', { tempo: field.valueAsNumber });
    } else {
      // Preserve the exact unedited value of a loop set by a file's duration.
      const start = field === $('loopFrom') ? (field.valueAsNumber - 1) * state.beatsPerBar : state.loop.start;
      const length = field === $('loopBars') ? field.valueAsNumber * state.beatsPerBar : state.loop.end - state.loop.start;
      send('setLoop', { start, end: start + length });
    }
  });
}

function rulerBeat(ruler, event) {
  const place = ruler.getBoundingClientRect();
  const unit = 4 / state.timeSignature[1];
  return clamp(Math.round(((event.clientX - place.left) / place.width) * state.length / unit) * unit, 0, state.length);
}

function locateAt(ruler, event) {
  send('locate', { beat: rulerBeat(ruler, event) });
}

const ruler = $('ruler');
let anchor = null;
ruler.addEventListener('pointerdown', (event) => {
  if (event.button !== 0 || anchor !== null) return;
  ruler.setPointerCapture(event.pointerId);
  anchor = rulerBeat(ruler, event);
});
ruler.addEventListener('pointermove', (event) => {
  if (anchor === null) return;
  const beat = rulerBeat(ruler, event);
  drawLoop(beat === anchor ? state.loop : { on: true, start: Math.min(anchor, beat), end: Math.max(anchor, beat) });
});
ruler.addEventListener('pointerup', (event) => {
  if (anchor === null) return;
  const beat = rulerBeat(ruler, event);
  if (beat === anchor) send('locate', { beat });
  else send('setLoop', { start: Math.min(anchor, beat), end: Math.max(anchor, beat) });
  anchor = null;
});
ruler.addEventListener('lostpointercapture', () => {
  if (anchor !== null) drawLoop(state.loop);
  anchor = null;
});

window.addEventListener('keydown', (event) => {
  if (event.defaultPrevented || event.isComposing || !state) return;
  const key = event.key.toLowerCase();
  const command = event.metaKey || event.ctrlKey;
  const file = command && files.find(([, hotkey]) => hotkey === (event.shiftKey ? 'Shift+' : '') + key.toUpperCase());
  if (key === 'escape' && menuOwner) {
    closeMenu();
  } else if (key === 'r' && command && event.shiftKey) {
    location.reload();
  } else if (event.target instanceof HTMLInputElement && event.target.type !== 'range') {
    if (key === 'enter') event.target.blur();
    return;
  } else if (event.code === 'Space' && !command && !menuOwner) {
    if (!event.repeat) send('toggle');
  } else if (file) {
    closeMenu();
    if (file[2] !== 'reload' || state.file) send(file[2]);
  } else if (menuOwner) {
    return;
  } else if (!command && (key === 'm' || key === 's')) {
    if (activeTrack === null) showStatus('Choose a track first.', 'notice');
    else if (!event.repeat && key === 's') soloTrack(activeTrack, event.shiftKey);
    else if (!event.repeat) strips[activeTrack].node.querySelector('.mute').click();
  } else if (!command && key === 'p') {
    $('library').click();
  } else if (!command && key === 'l') {
    $('loopOn').click();
  } else if (!command && key === 'home' && !(event.target instanceof HTMLInputElement)) {
    $('rewind').click();
  } else if (key === '?') {
    $('help').click();
  } else if (!notesKey(event)) {
    return;
  }
  event.preventDefault();
});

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
  if (!state) return requestAnimationFrame(window.dawboxSelfTestAddNote);
  document.querySelector('.clip.notes').click();
  addNote({ at: 0, note: Math.max(59, ...editing.notes.map(({ note }) => note)) + 1 });
};

setUpNotesEditor();

backend.addEventListener('state', onState);
backend.addEventListener('meters', onMeters);
backend.addEventListener('problem', onProblem);
backend.addEventListener('notice', (notice) => showStatus(notice, 'notice'));
backend.emitEvent('ready', {});
