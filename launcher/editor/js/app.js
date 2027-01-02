// The editor itself: start screen, menus, tool options, panels, undo, saving. The 3D view is in view.js.
import { Game, ask, get, THEME_NAMES } from './game.js';
import { makeGL, matrix } from './gl.js';
import { daylight } from './real.js';
import { TestKarts } from './testkarts.js';
import { Scene, Shots } from './scene.js';
import { makeView } from './view.js';
import * as M from './doc.js';
import * as K from './track.js';
import * as U from './actions.js';
import { LAUNCHER, sky } from './world.js';
import { fullScreen } from './full.js';

/** What a finished track may come with that a new one may not have: the game took it as it was. */
const CAME = ['Too many props', 'The start line is on a slope'];

export const $ = s => document.querySelector(s), esc = s => String(s ?? '').replace(/[&<>"']/g, c => '&#' + c.charCodeAt(0) + ';'), icon = n => `<svg class="i"><use href="#i-${n}"/></svg>`;
const { abs, max, min, round } = Math, clamp = M.clamp, mod = M.mod, RAD = M.RAD, W = M.W;

/** The tool strip, top to bottom. */
export const TOOLS = [['sel', 'V', 'sel', 'Select', 'Click a prop to select it, drag to move it. Shift adds, Alt drags a copy.'], ['marq', 'M', 'marq', 'Marquee', 'Drag a box around props or road points.'], ['lasso', 'L', 'lasso', 'Lasso', 'Draw around props or road points.'], ['pts', 'A', 'edit', 'Road points', 'Move, raise, widen and bank the road. Double-click the road to add a point.'], 0,
  ['pen', 'P', 'draw', 'Road pen', 'Draw the road. On a finished loop, draw from road to road to replace a part.'], ['surf', 'R', 'surf', 'Road style', 'Click or drag along the road to change its surface, fences, bridges and tunnels.'],
  ['branch', 'N', 'branch', 'Branch', 'Draw a second way: from the road out and back to the road. Or click it out, starting and ending on the road.'], ['crumb', 'C', 'crumb', 'Breadcrumbs', 'Draw a trail beside the road, from road to road, where karts may drive too. Or click it out.'], 0,
  ['sculpt', 'S', 'sculpt', 'Shape ground', 'Hold or drag to raise the ground. Alt lowers it.'], ['paint', 'B', 'paint', 'Paint ground', 'Paint the ground with the surfaces of the theme.'], ['cover', 'G', 'grass', 'Ground cover', 'Grow grass and small plants.'], ['strokes', 'D', 'strokes', 'Brush strokes', 'Click a stroke to select it, click again for the one below. Drag moves it, Alt drags a copy, a box selects several.'], 0,
  ['place', 'T', 'props', 'Place prop', 'Click to put down the prop chosen in the library.'], ['row', 'Y', 'row', 'Row along the road', 'Drag along the road for an even row of props.'], ['spray', 'U', 'brush', 'Spray props', 'Drag to scatter props.'], ['erase', 'E', 'erase', 'Erase props', 'Drag over props to delete them.'], 0,
  ['pip', 'I', 'pip', 'Eyedropper', 'Click a prop, a road piece or painted ground to use the same.'], ['meas', 'K', 'meas', 'Measure', 'Drag from one place to another.'], ['pic', 'J', 'pic', 'Picture', 'Lay a map or a sketch under the track to trace it.'], ['hand', 'H', 'hand', 'Hand', 'Drag to move the view.']];
export { LAUNCHER };

export const A = {
  D: null, g: null, land: null, view: '3d', tool: 'sel', sel: new Set(), selP: new Set(), selS: new Set(), selB: new Set(), PIC: null, C: {}, accent: [1, .4, 0], matrix, panel1: 'props', panel2: 'library', dirty: new Set(), undo: [], redo: [], lane: 'h',
  set: { mouse: 1, fly: 1, invert: false, grid: true, sharp: 1.5, calm: false, colours: '', prof: true, cover: true, motion: false, live: true, karts: 0, kclass: 2, kskill: 1, kstart: 'grid', kdrift: true, kboost: true, kitems: true, knames: true, kfold: false, auto: 2, snap: false, step: 5, gx: 0, gz: 0, gturn: 0, gopen: false, turnStep: 15, sizeStep: .1, handles: 'all' },
  opt: { width: 20, bwidth: 18, cwidth: 16, reach: 60, pick: 'props', size: 1, strength: 5, shape: 'raise', brush: 0, level: 0, slope: 0, follow: false, fside: 'both', fdist: 20, bkind: 'all', flow: true, turn: 0, psize: .5, pbrush: 0, pturn: true, csize: .5, cover: 0, kind: null, rot: 0, scale: 1, lift: 0, tx: 0, tz: 0, along: true, vary: false, lean: false, gap: 20, side: 'both', dist: 3, reach2: 15, many: 4, onlyKind: false, surfPaint: false, surf: {}, cat: '', find: '', look: '' }
};
export const api = ask;
A.title = 'Track editor';
/** In the ModSpot editor (the same page, opened with ?hub=1): what is different there, see hub/page.js. Null in the track editor. */
A.hub = null;

// ---- colours ----
A.colours = name => { const t = LAUNCHER.find(t => t[0] === name) || LAUNCHER[0], v = t[2].split(' '), r = document.documentElement.style; 'bg panel hi line text sub acc on acc2'.split(' ').forEach((k, i) => { r.setProperty('--' + k, v[i]); A.C[k] = v[i]; }); Object.assign(A.C, t[1] ? { good: '#2e8b57', warn: '#b7791f', bad: '#c23b2c' } : { good: '#4cc38a', warn: '#f0b429', bad: '#ef6a5b' }); for (const k of ['good', 'warn', 'bad']) r.setProperty('--' + k, A.C[k]); r.colorScheme = t[1] ? 'light' : 'dark'; A.accent = [1, 3, 5].map(i => (parseInt(v[6].slice(i, i + 2), 16) / 255) ** 2); A.V?.paint(); };
let tt = 0; A.toast = s => { const t = $('#toast'); t.textContent = s; t.style.opacity = 1; clearTimeout(tt); tt = setTimeout(() => t.style.opacity = 0, 2800); };

// ---- undo ----
const snap = () => { const D = A.D; return { pts: D.pts.map(p => ({ ...p, s: { ...p.s } })), props: D.props.map(p => ({ ...p, values: { ...p.values }, links: p.links.map(l => ({ ...l })) })), strokes: D.strokes.slice(), closed: D.closed, world: { ...D.world }, theme: D.theme, themes: D.themes.slice(), name: D.name, about: D.about, pic: D.pic && { ...D.pic }, paths: D.paths, alts: D.alts, ways: W.copyWays(D.ways), size: D.size, hub: D.hub, author: D.author }; };
const put = s => { const c = A.D.size; Object.assign(A.D, s, { pts: s.pts.map(p => ({ ...p, s: { ...p.s } })), props: s.props.map(p => ({ ...p, values: { ...p.values }, links: p.links.map(l => ({ ...l })) })), strokes: s.strokes.slice(), world: { ...s.world }, themes: s.themes.slice(), ways: W.copyWays(s.ways), pic: s.pic && { ...s.pic } }); if (c !== A.D.size) { A.land = new M.Land(A.D, A.game.brushes); A.gl.noCuts(); } const have = new Set(A.D.props.map(p => p.uid)); A.sel = new Set([...A.sel].filter(u => have.has(u))); A.selP = new Set([...A.selP].filter(i => A.at(i).p)); A.selS = new Set([...A.selS].filter(i => A.at(i).p)); if (A.selB.size) { const l = new Set(A.D.strokes.map(s => s.uid)); A.selB = new Set([...A.selB].filter(u => l.has(u))); } A.touch('road', 'ground', 'props', 'world', 'quiet'); };
let before = null;
A.begin = () => { if (!before) before = snap(); };
A.commit = name => { if (!before) return; A.undo.push({ name, s: before }); if (A.undo.length > 120) A.undo.shift(); before = null; A.redo = []; A.changed = true; A.checks = null; A.update(); A.ui(); };
A.revert = () => { if (before) { put(before); before = null; A.update(); A.ui(); } };
A.edit = (name, fn) => { A.begin(); const r = fn(); if (r === false) { A.revert(); return; } A.touch('road', 'ground', 'props'); A.commit(name); };
A.back = (n = 1) => { while (n-- && A.undo.length) { const u = A.undo.pop(); A.redo.push({ name: u.name, s: snap() }); put(u.s); } A.changed = true; A.checks = null; A.update(); A.ui(); };
A.forth = (n = 1) => { while (n-- && A.redo.length) { const u = A.redo.pop(); A.undo.push({ name: u.name, s: snap() }); put(u.s); } A.changed = true; A.checks = null; A.update(); A.ui(); };
A.selected = () => A.sel.size ? A.D.props.filter(p => A.sel.has(p.uid)) : [];

// ---- keeping everything up to date ----
A.touch = (...w) => { for (const k of w) A.dirty.add(k); A.V?.paint(); };
/** Height of the ground, or of the road where there is one, under a prop. */
/** Whether a prop, or a new one of a kind, levels the ground it stands on. */
A.levels = (k, p) => !!k && k.pieces.some(q => q.pin && q.pad) && (!p?.r || K.pinned(p.r));
const pads = () => { const l = [], m = new Float32Array(12); for (const p of A.D.props) { const k = A.game.kind(p.type); if (!A.levels(k, p)) continue; for (const q of k.pieces) { const b = q.pin && q.pad && A.game.brushes.get(M.hashU(q.pin)); if (!b) continue; matrix(m, 0, p, p.y, k.group ? q : null); l.push({ b, x: m[3], y: -m[11], z: m[7], size: q.pad * Math.hypot(m[0], m[4], m[8]), turn: Math.atan2(-m[8], m[0]) }); } } return l; };
A.base = p => { const k = A.game.kind(p.type), y = A.V.floor(p.x, p.z, true, A.levels(k, p)); return k?.part.a.WaterProp ? max(y, A.D.world.water) : y; };
/** Lays the ground anew if a prop that levels it was moved, added or taken away. */
A.relevel = () => { if (!A.land.level(pads())) return; A.land.road(A.D, A.g, A.pcs, A.game.pieces); A.padded = true; };
/** Props stay as high above the ground as they were when it changes. */
/** Trails lie on the ground and go up and down with it. (Their ends lie on the road.) */
const trails = quiet => { const D = A.D; A.g.ways.forEach((y, j) => { if (y.branch) return; let moved = false; const P = D.ways[j].pts; P.forEach((p, i) => { const b = A.V.floor(p.x, p.z); if (!quiet && i && i < P.length - 1 && p._b !== undefined && abs(b - p._b) > .01) { p.h += b - p._b; moved = true; } p._b = b; }); if (moved) M.rebuild(D, A.g, j); }); };
const follow = l => { for (const p of l) { const b = A.base(p); if (p._b !== undefined && abs(b - p._b) > 1e-4 && !p.free) p.y += b - p._b; p._b = b; } };
A.update = () => {
  const d = A.dirty; if (!d.size) return; const D = A.D, quiet = d.has('quiet'); if (A.hub?.stale()) d.add('ground');
  if (d.has('road') || d.has('ground')) {
    if (d.has('road') || !A.g) A.g = M.compute(D); A.pcs = M.pieces(D, A.g, A.game.pieces, m => A.warned = m); const height = D.strokes.filter(s => A.game.brushes.get(s.brush)); A.land.strokes(height); A.hub?.ground(); A.land.road(D, A.g, A.pcs, A.game.pieces); if (!quiet) follow(D.props.filter(p => A.levels(A.game.kind(p.type), p))); A.relevel(); const cut = A.land.holes(D, A.g, A.pcs, A.game.pieces); if (cut) A.gl.cuts(A.land.cuts, cut); A.gl.land(A.land.g.H, A.land.g.w, A.land.half, A.land.g.cell); A.scene.relay(A.land); if (d.has('road')) A.scene.bends(D, A.g, A.pcs); if (d.has('ground')) A.scene.paint(D); trails(quiet); A.coverDirty = true;
    A.padded = false; if (!quiet) follow(D.props); else for (const p of D.props) p._b = A.base(p); d.add('props'); A.profDirty = true;
  } else if (d.has('props')) { A.relevel(); if (A.padded) { A.padded = false; A.gl.land(A.land.g.H, A.land.g.w, A.land.half, A.land.g.cell); A.scene.relay(A.land); follow(D.props.filter(p => !A.sel.has(p.uid))); A.coverDirty = true; A.profDirty = true; } }
  if (d.has('props')) { for (const p of D.props) if (p._b === undefined) p._b = A.base(p); const gate = M.placeGate(D, A.g), l = D.props.filter(p => !A.sel.has(p.uid)); if (gate) l.push(gate); A.scene.props('p_', l); A.scene.props('s_', A.selected(), null, { pick: true }); A.hub?.scenery(); }
  if (d.has('world')) A.scene.theme(D.theme, D.size); if (A.coverDirty || d.has('world') || A.scene.again) { A.scene.again = A.coverDirty = false; A.scene.cover(D, A.g, A.V.floor); } d.clear(); A.navDirty = true;
};
A.after = () => { if (A.navDirty) { A.navDirty = false; drawNav(); } else drawNav(true); if (A.set.prof && A.profDirty !== undefined) drawProf(); };
A.sky = cam => { A.gl.tod = A.set.plain ? null : daylight(A.D.world); return { ...sky(A.D, A.scene.look || {}, cam), thin: Math.min(1, 90 / Math.max(1, cam.up || 0)) }; };

// ---- themes and packs ----
const inUse = D => { const s = new Set(), add = t => { t = Math.floor(t || 0); if (t > 0 && t < 99) s.add(t); }; for (const p of D.props) add(A.game.kind(p.type)?.theme); for (const k of D.strokes) add(A.game.brushes.parts.get(k.brush)?.a.Theme); for (const p of D.pts) add(p.s?.theme); return s; };
/** The themes and packs the game has to load for the track, as its file lists them: smallest first. What was listed when it was opened stays, unless it was in use then and no longer is. */
A.themes = () => { const D = A.D, now = inUse(D), was = D.was || { theme: D.theme, use: now, list: [] }; now.add(D.theme); const old = was.list.filter(t => now.has(t) || (!was.use.has(t) && t !== was.theme)); return old.length === was.list.length && [...now].every(t => old.includes(t)) ? was.list.slice() : [...new Set([...old, ...now])].sort((a, b) => a - b); };

// ---- opening ----
A.open = async (t, info, extra = {}) => { A.D = Object.assign(M.fromTrack(t, A.game.pieces, info), extra); await start(); A.ownRoad(); };
/** Tracks made here before 2026-12-29 could have a road in another theme than their own. */
A.ownRoad = () => { if (A.D.from === 'game') return; A.begin(); if (!M.ownRoad(A.D, A.game.pieces)) before = null; else { A.touch('road', 'ground', 'props'); A.commit('Road in the theme of the track'); A.toast('Some of this road was in another theme, and the game leaves that out. It is in the theme of the track now: save to keep it.'); } };
A.fresh = async (name, theme, size) => { A.D = M.newDoc(name, theme, size); await start(); A.setTool('pen'); A.V.whole(false); };
A.start = start; async function start() {
  A.D.was = { theme: A.D.theme, use: inUse(A.D), list: A.D.themes.slice() };
  A.undo = []; A.redo = []; before = null; A.sel = new Set(); A.selP = new Set(); A.selS = new Set(); A.selB = new Set(); A.g = null; A.PIC = null; A.changed = false; A.checks = null; A.scene.paintSeq = []; A.scene.canvas = null; A.scene.themeNow = null; A.gl.clear(/^(p_|s_|g_)/); A.land = new M.Land(A.D, A.game.brushes); A.gl.noCuts(); A.opt.look ||= ''; A.opt.lookTheme = A.D.theme; const c = A.game.brushList.filter(b => b.cat === 'E3ColourBrush' && b.theme === A.D.theme); A.opt.pbrush = c[0]?.id || 0; A.opt.cover = A.game.brushList.find(b => b.cat === 'E3GroundCover')?.id || 0; A.opt.surf = { theme: A.D.theme, style: 1 };
  $('#home').hidden = true; $('#ed').hidden = false; $('#prof').hidden = !A.set.prof; A.dirty = new Set(['road', 'ground', 'props', 'world', 'quiet']); A.update(); A.setTool('sel'); A.V.whole(false); A.ui(); A.V.paint(); document.title = A.D.name + ' - ' + A.title; tell('state', { editing: true }); A.karts.list = []; if (A.set.karts && !A.hub) U.karts(A);
}
A.home = async () => { if (A.changed && !await U.confirmLeave(A)) return; A.V.setRide(null); $('#ed').hidden = true; $('#home').hidden = false; A.D = null; document.title = A.title; tell('state', { editing: false }); U.homeScreen(A); };
/** In the launcher's own window (else a browser window): it wants to know when a track is open, and unloads the page when another of its pages is shown. */
const inside = new URLSearchParams(location.search).has('app'), tell = (what, o) => { if (inside) return fetch('/api/' + what, { method: 'POST', body: JSON.stringify(o) }).catch(() => { }); };
/** The launcher calls this before it shows another page or closes, and waits for what comes back as "left". Changes that aren't saved: asks first. */
A.leave = () => {
  const ask = !!(A.D && A.changed);
  (async () => { if (ask && !await U.confirmLeave()) return tell('left', { ok: true, stay: true }); return tell('left', { ok: true, ...await (A.hub || U).keep(A) }); })().catch(e => { console.error(e); tell('left', { ok: false, name: A.D?.name, error: e.message }); });
  return ask ? 'ask' : 'wait';
};
if (inside) {   // (what a browser does with these keys has no place here)
  document.body.classList.add('inside');
  addEventListener('keydown', e => { if (/^F(3|5|7)$/.test(e.key) || (e.ctrlKey || e.metaKey) && /^[rpfgjhu+=\-0]$/i.test(e.key) || e.altKey && /^Arrow(Left|Right)$/.test(e.key)) e.preventDefault(); }, true);
  addEventListener('wheel', e => { if (e.ctrlKey) e.preventDefault(); }, { passive: false }); addEventListener('dragstart', e => e.preventDefault());
  for (const w of ['mousedown', 'mouseup', 'auxclick']) addEventListener(w, e => { if (e.button === 1 || e.button > 2) e.preventDefault(); });   // (scrolling with the middle button, back and forward)
  addEventListener('focusin', e => { if (/INPUT|TEXTAREA/.test(e.target.tagName)) { e.target.autocomplete = 'off'; e.target.spellcheck = false; } });
}
A.full = fullScreen($('#bfull'), () => inside);

// ---- changing things ----
A.setTool = t => { if (t !== A.tool) A.V.dropLine(); A.tool = t; A.V.clearHover(); if (t !== 'meas') A.V.clearMeas(); if (['place', 'row', 'spray'].includes(t)) { A.panel2 = 'library'; if (!A.opt.kind) A.opt.kind = A.game.props.find(k => k.theme === A.D.theme && /Foliage/.test(k.cat)) || A.game.props[0]; } if (t === 'pic' && !A.D.pic) U.pickPicture(A); A.ui(); A.touch('props'); };
A.add = l => { const n = []; for (const o of l) { const k = o.kind || A.game.kind(o.type); if (!k) continue; const p = M.makeProp(A.D, A.game.def(k), { ...o }); delete p.kind; if (o.values) p.values = { ...p.values, ...o.values }; p._b = A.base(p); A.D.props.push(p); n.push(p); } A.touch('props'); return n; };
A.duplicate = (d = 6, quiet) => { if (A.tool === 'strokes') return A.copyStrokes(d, d); if (A.hub && !A.hub.may('Copy')) return; const run = () => { const map = new Map(), l = A.selected().map(p => { const q = M.copyProp(A.D, p); q.x += d; q.z += d; q._b = undefined; map.set(p.owner, q.owner); return q; }); for (const q of l) for (const k of q.links) if (map.has(k.to)) k.to = map.get(k.to); A.D.props.push(...l); A.sel = new Set(l.map(p => p.uid)); }; quiet ? run() : A.sel.size && A.edit('Duplicate', run); };
A.remove = () => { if (A.V.backLine()) return; if (A.tool === 'strokes') { if (A.selB.size) A.edit(A.selB.size > 1 ? 'Delete strokes' : 'Delete stroke', () => { A.D.strokes = A.D.strokes.filter(s => !A.selB.has(s.uid)); A.selB = new Set(); }); } else if (A.sel.size) { if (A.hub && !A.hub.may('Delete')) return; A.edit('Delete props', () => { A.D.props = A.D.props.filter(p => !A.sel.has(p.uid)); A.sel = new Set(); }); } else if (['pts', 'branch', 'crumb'].includes(A.tool) && A.selP.size) A.edit('Delete road points', () => {
  const D = A.D, lap = [...A.selP].filter(c => c < W.WAY), kept = []; if (D.closed && lap.length && D.pts.length - lap.length < 4) { A.toast('A loop needs at least four points.'); return false; } if (lap.length) D.pts = D.pts.filter((_, i) => !A.selP.has(i));
  D.ways.forEach((w, j) => { const l = w.pts.filter((_, i) => !A.selP.has((j + 1) * W.WAY + i)); if (l.length === w.pts.length) return kept.push(w); if (l.length < (w.kind === 'branch' ? 3 : 2)) return A.toast(A.wayName(w) + ' is gone: too little of it was left.'); w.pts = l; if (l.at(-1).s === undefined && w.kind === 'branch') l.at(-1).s = { ...l.at(-2).s }; kept.push(w); }); D.ways = kept; A.selP = new Set();
}); };
/** The nearest step; fine numbers without the noise at their end. */
A.near = (v, step) => +(Math.round(v / step) * step).toFixed(4);
/** The place on the snap grid nearest to one on the map. The grid's lines are drawn from the same step, place and turn. k: 1 along the grid's x only, 2 along its z only. */
A.grid = (x, z, k = 3) => { const s = A.set, a = s.gturn * M.RAD, c = Math.cos(a), n = Math.sin(a), dx = x - s.gx, dz = z - s.gz; let u = dx * c - dz * n, v = dx * n + dz * c; if (k & 1) u = A.near(u, s.step); if (k & 2) v = A.near(v, s.step); return { x: +(s.gx + u * c + v * n).toFixed(4), z: +(s.gz - u * n + v * c).toFixed(4) }; };
/** Whether props go to the snap grid just now: the switch, and Shift for the other way. */
A.snaps = e => !!A.set.snap !== !!e?.shiftKey;
/** Arrows move the selected props, Page Up and Down lift them: 1 m, or a step of the snap grid; with Shift ten times as far, with Ctrl a tenth. */
A.nudgeSel = (k, e) => {
  if (A.hub?.nudge(k, e)) return true;
  const v = { w: [0, 0, -1], s: [0, 0, 1], a: [-1, 0, 0], d: [1, 0, 0], e: [0, 1, 0], q: [0, -1, 0] }[k]; if (A.tool !== 'sel' || !A.sel.size) return false; const n = e.ctrlKey ? .1 : (A.set.snap ? A.set.step : 1) * (e.shiftKey ? 10 : 1);
  A.edit('Move props', () => { const l = A.selected(), o = l.at(-1), on = A.set.snap && !e.ctrlKey; if (v[1]) { const d = on ? A.near(o.y + v[1] * n, A.set.step) - o.y : v[1] * n; return l.forEach(p => { p.y += d; }); } /* (along the grid's own lines) */ const a = on ? A.set.gturn * M.RAD : 0, c = Math.cos(a), s = Math.sin(a), X = o.x + (v[0] * c + v[2] * s) * n, Z = o.z + (v[2] * c - v[0] * s) * n, to = on ? A.grid(X, Z, v[0] ? 1 : 2) : { x: X, z: Z }, dx = to.x - o.x, dz = to.z - o.z; l.forEach(p => { p.x += dx; p.z += dz; const b = A.base(p); p.y += b - (p._b ?? b); p._b = b; }); }); return true;
};
/** Leans a prop the way the ground (or the road) under it slopes. */
A.lean = p => {
  const k = A.game.kind(p.type), b = k ? A.scene.box(k) : [-1, -1, 0, 1, 1, 1], r = Math.min(15, Math.max(.5, Math.min(b[3] - b[0], b[4] - b[1]) / 2 * p.s)), h = (x, z) => A.V.floor(p.x + x, p.z + z, true, A.levels(k, p));
  const e = (h(-r, 0) - h(r, 0)) / (2 * r), n = (h(0, r) - h(0, -r)) / (2 * r), l = Math.hypot(e, n, 1), a = p.rot * M.RAD, c = Math.cos(a), s = Math.sin(a); p.tz = +(Math.asin((e * c + n * s) / l) / M.RAD).toFixed(2); p.tx = +(Math.atan2(e * s - n * c, 1) / M.RAD).toFixed(2); return p;
};
const G2 = () => { A.update(); return A.g; };
A.insertPoint = w => { const r = A.g.M > 2 && M.nearAny(A.g, w.x, w.z, true); if (!r || r.dist > r.s.w) return; A.edit('Add road point', () => { const s = r.s, p = A.D.pts[s.seg];
  if (r.way) { const y = r.way, q = y.w.pts, i = clamp(s.seg - y.off + 1, 0, q.length); if (q.length >= W.LONGEST) { A.toast('The branch is as long as the game allows.'); return false; } const t = q[clamp(i - 1, 0, q.length - 1)].s; q.splice(i, 0, { x: s.x, z: s.z, h: s.h, w: s.w, b: s.b, s: t && { ...t } }); A.selP = new Set([(y.j + 1) * W.WAY + i]); return; } if (A.D.pts.length >= K.MAX_POINTS) { A.toast('The game allows 256 road points.'); return false; } A.D.pts.splice(s.seg + 1, 0, { x: s.x, z: s.z, h: s.h, w: s.w, b: s.b, s: { ...p.s } }); A.selP = new Set([s.seg + 1]); }); };
/** Height for the road over the shaped ground, leaving out what the road itself does to it. */
const over = (x, z) => { const g = A.land?.g; if (!g || !A.land.base) return 2; const H = g.H; g.H = A.land.base; const v = g.at(x, -z); g.H = H; return clamp(max(v, A.D.world.water) + 2, -46, 146); };
const ease = (P, from, closed) => { const n = P.length; for (let t = 0; t < 8; t++) { const h = P.map(p => p.h); for (let i = max(from, closed ? 0 : 1); i < n - (closed ? 0 : 1); i++) P[i].h = h[i] * .5 + (h[mod(i - 1, n)] + h[(i + 1) % n]) * .25; } };
/** Road made of clicks keeps the places clicked, so that each new one bends the road before it into a smooth curve. Known by
 *  the road it gave: once a point is changed by hand, that road is no longer drawn over. */
const clicks = new Map(), sig = P => JSON.stringify(P.map(p => [p.x, p.z, p.h, p.w, p.b, p.s]));
const through = (c, closed) => { const D = A.D, q = M.curve(c, closed); if (q.length > K.MAX_POINTS) { A.toast('The game allows 256 road points. This line is too long.'); return null; } const P = q.map(p => { const a = c[p.k]; return { x: p.x, z: p.z, h: a.h ?? over(p.x, p.z), w: a.w, b: 0, s: { ...a.s } }; }); if (c.some(a => a.h === null)) ease(P, 0, closed); D.pts = P; D.closed = closed; clicks.set(sig(P), c); return P; };
A.closeClicks = () => { const c = clicks.get(sig(A.D.pts)); if (!c || c.length < 3) return false; A.edit('Close the loop', () => through(c, true) ? undefined : false); if (A.D.closed) { A.setTool('pts'); A.toast('The loop is closed.'); } return true; };
A.drawRoad = raw => {
  const D = A.D, o = A.opt; let len = 0; for (let i = 1; i < raw.length; i++) len += Math.hypot(raw[i].x - raw[i - 1].x, raw[i].z - raw[i - 1].z); const lim = M.far(D, 450), inside = p => { const k = min(1, lim / (Math.hypot(p.x, p.z) || 1)); return { x: p.x * k, z: p.z * k }; };
  const mk = (p, h, w = o.width) => ({ x: p.x, z: p.z, h, w, b: 0, s: { ...M.newSeg(D), ...o.surf, theme: D.theme } });
  if (D.closed) {
    if (len < 15) return; const a = M.nearRoad(A.g, raw[0].x, raw[0].z), b = M.nearRoad(A.g, raw.at(-1).x, raw.at(-1).z); if (a.dist > 30 || b.dist > 30) return A.toast('Start and end your line on the road to replace that part.'); let l = raw, u = a.s, v = b.s, f = mod(v.s - u.s, A.g.L); if (f > A.g.L / 2) { l = raw.slice().reverse(); [u, v] = [v, u]; f = A.g.L - f; }
    const mid = M.fromLine(l.map(inside), false).slice(1, -1), n = D.pts.length, keep = [], drop = i => { const q = mod(A.g.ps[i] - u.s, A.g.L); return q > -1 && q < f + 1; }, h0 = D.pts[0]; const order = [...Array(n).keys()].sort((i, j) => mod(A.g.ps[i] - v.s, A.g.L) - mod(A.g.ps[j] - v.s, A.g.L)).filter(i => !drop(i)); if (order.length + mid.length + 2 > K.MAX_POINTS) return A.toast('That would be more road than the game allows.');
    A.edit('Redraw road', () => { const at = (s, seg) => ({ x: s.x, z: s.z, h: s.h, w: s.w, b: s.b, s: { ...D.pts[s.seg].s } }), m = mid.length + 1; let L = [...order.map(i => D.pts[i]), at(u), ...mid.map((p, i) => ({ ...at(u), ...p, h: M.mix(u.h, v.h, (i + 1) / m), w: M.mix(u.w, v.w, (i + 1) / m), b: 0 })), at(v)]; const z = L.indexOf(h0) >= 0 ? L.indexOf(h0) : L.reduce((k, p, i) => Math.hypot(p.x - h0.x, p.z - h0.z) < Math.hypot(L[k].x - h0.x, L[k].z - h0.z) ? i : k, 0); D.pts = tidy([...L.slice(z), ...L.slice(0, z)], 9); }); return;
  }
  const last = D.pts.at(-1), first = D.pts[0]; let l = len < 6 ? [raw.at(-1)] : raw; l = l.map(inside); const end = l.at(-1);
  if (len < 6) { const c = D.pts.length ? clicks.get(sig(D.pts)) : []; if (c) { if (c.length > 2 && Math.hypot(end.x - first.x, end.z - first.z) < 28) return A.closeClicks(); if (last && Math.hypot(end.x - last.x, end.z - last.z) < 8) return; A.edit('Draw road', () => through([...c, { ...end, w: o.width, h: o.flat && last ? last.h : null, s: { ...M.newSeg(D), ...o.surf, theme: D.theme } }], false) ? undefined : false); return; } }
  const close = D.pts.length > 3 && first && Math.hypot(end.x - first.x, end.z - first.z) < 28; if (last) l = [last, ...l]; if (close) l = [...l.slice(0, -1), first];
  let q = l.length > 1 ? M.fromLine(l, false) : l; if (last) q = q.slice(1); if (close) q = q.slice(0, -1); if (D.pts.length + q.length > K.MAX_POINTS) return A.toast('The game allows 256 road points. This line is too long.'); const h = o.flat && last ? last.h : null;
  A.edit(close ? 'Close the loop' : 'Draw road', () => { const n0 = D.pts.length; q.forEach((p, i) => D.pts.push(mk(p, close ? M.mix(last.h, first.h, (i + 1) / (q.length + 1)) : h ?? over(p.x, p.z)))); if (!close && h === null) ease(D.pts, n0, false); if (close) { D.closed = true; if (D.pts.length < 4) return false; } }); if (close) { A.setTool('pts'); A.toast('The loop is closed.'); }
};
// ---- branches and trails ----
/** A road point (or the part after it) by its number: the lap's as they are, those of a branch or trail from 1000 up. With its line: P its points, g how it runs, D for M.nudge. */
A.at = c => { const D = A.D, j = Math.floor(c / W.WAY) - 1, i = c % W.WAY, w = D.ways[j]; return j < 0 ? { D, g: A.g, P: D.pts, closed: D.closed, i, p: D.pts[i], base: 0, way: null } : { D: { pts: w?.pts || [], closed: false, size: D.size }, g: A.g?.ways[j], P: w?.pts || [], closed: false, i, p: w?.pts[i], base: (j + 1) * W.WAY, way: w || null }; };
A.codes = w => { const b = (A.D.ways.indexOf(w) + 1) * W.WAY; return w.pts.map((_, i) => b + i); };
/** The branch or trail that is selected, or null. */
A.way = () => { const c = [...(A.tool === 'surf' ? A.selS : A.selP)].at(-1); return c === undefined ? null : A.at(c).way; };
A.wayName = w => (w.kind === 'branch' ? 'Branch ' : 'Trail ') + (A.D.ways.filter(o => o.kind === w.kind).indexOf(w) + 1);
/** The line the side view shows: that of the selected point, else the lap. */
A.line = () => { const c = [...A.selP].at(-1), o = c >= W.WAY ? A.at(c) : null; return o?.g ? o : A.at(0); };
/** Takes hold of a point: keeps how its line and the other selected points are now, for A.bend. */
A.grab = c => { const o = A.at(c); return { ...o, pts: o.P.map(p => ({ ...p })), sel: new Map([...A.selP].map(k => [k, { ...A.at(k).p }])) }; };
/** Changes the point taken hold of and its neighbours, or all that are selected. */
A.bend = (q, what, dv) => { const o = A.opt; if (A.selP.size > 1) { for (const [k, b] of q.sel) { const p = A.at(k).p; if (p) p[what] = b[what] + dv; } } else if (q.g) M.nudge(q.D, q.g, q.i, what, dv, what === 'x' || what === 'z' ? o.reach * .5 : o.reach, q.pts); };
/** A line drawn from road to road, as a branch or a trail. clicked: its places were clicked one by one. Returns whether it became one. */
A.drawWay = (kind, raw, clicked) => {
  const D = A.D, g = A.g, o = A.opt, branch = kind === 'branch', no = s => { A.toast(s); return false; }, lim = M.far(D, 450), line = clicked ? M.curve : M.fromLine; if (D.ways.length >= W.MOST) return no(`The game allows ${W.MOST} branches and trails together.`);
  let l = line(raw.map(p => { const k = min(1, lim / (Math.hypot(p.x, p.z) || 1)); return { x: p.x * k, z: p.z * k }; }), false, 4), a = M.nearRoad(g, l[0].x, l[0].z).s, b = M.nearRoad(g, l.at(-1).x, l.at(-1).z).s; if (l.length < 6) return no('Draw it a bit longer.'); if (a.s > b.s) { l.reverse(); [a, b] = [b, a]; }
  const go = (s, p, q) => ((q.x - p.x) * s.tx + (q.z - p.z) * s.tz) / (Math.hypot(q.x - p.x, q.z - p.z) || 1), m = l.length, with1 = go(a, l[0], l[5]) + go(b, l[m - 6], l[m - 1]); // (whether it goes along with the lap)
  if (with1 < -.6 || with1 < .6 && b.s - a.s > g.L / 2) return no('It would go past the start line. It has to leave the road and come back on the same side of it.');
  const near = (p, s0) => { let q = null, d = 1e9; for (const s of g.S) { let e = abs(s.s - s0); if (min(e, g.L - e) > 150) continue; e = Math.hypot(s.x - p.x, s.z - p.z); if (e < d) { d = e; q = s; } } return { s: q, dist: d, off: -(p.x - q.x) * q.tz + (p.z - q.z) * q.tx }; };
  if (!branch) {
    const P = M.curve([a, ...l.slice(1, -1), b].map(p => ({ x: p.x, z: p.z })), false, 16).map(p => ({ x: p.x, z: p.z, h: A.V.floor(p.x, p.z) + .1, w: o.cwidth, b: 0 })), w = { kind, n: W.free(D, kind), pts: P, right: [true, true], alt: null, sig: '' };
    A.edit('Breadcrumbs', () => { D.ways.push(w); A.selP = new Set([A.codes(w)[P.length >> 1]]); }); A.toast('The trail is there. Karts on it count as on the right way.'); return true;
  }
  const clear = r => r.dist > r.s.w / 2 + 14, i0 = l.findIndex(p => clear(near(p, a.s))); let i1 = m - 1; while (i1 > i0 && !clear(near(l[i1], b.s))) i1--; if (i0 < 0 || i1 - i0 < 10) return no('Draw it further out: a branch needs at least 40 m away from the road.');
  const u = near(l[i0], a.s), v = near(l[i1], b.s), n = D.pts.length, st = s => (s.seg + s.t), q = M.curve(l.slice(i0, i1 + 1), false), edge = r => M.roadY(r.s, clamp(r.off, -r.s.w / 2, r.s.w / 2)); if (q.length > W.LONGEST) return no(`That is ${q.length * 20} m. A branch can be ${W.LONGEST * 20} m long.`);
  const H = [edge(u), ...q.map(p => over(p.x, p.z)), edge(v)], e = H.length - 1, rise = 4.4; for (let i = 1; i < e; i++) H[i] = clamp(H[i], H[i - 1] - rise, H[i - 1] + rise); for (let i = e - 1; i > 0; i--) H[i] = clamp(H[i], H[i + 1] - rise, H[i + 1] + rise); for (let t = 0; t < 8; t++) { const h = H.slice(); for (let i = 1; i < e; i++) H[i] = h[i] * .5 + (h[i - 1] + h[i + 1]) * .25; }
  const ia = clamp(round(st(u.s) - 1.5), 2, n - 6), ib = clamp(round(st(v.s) + 1.5), 6, n - 2), look = { ...D.pts[ia].s, theme: D.theme, bridge: 0, tunnel: false }; let ok = false;
  A.edit('Branch', () => {
    const w = { kind, n: W.free(D, kind), pts: q.map((p, i) => ({ x: p.x, z: p.z, h: H[i + 1], w: o.bwidth, b: 0, s: { ...look } })), right: [true, true], alt: null, sig: '' }; D.ways.push(w); let why = '';
    for (const [x, z] of [[0, 0], [0, 1], [-1, 0], [-1, 1], [0, -1], [1, 0], [0, 2], [-2, 0]]) { w.a = D.pts[mod(ia + x, n)].id; w.b = D.pts[mod(ib + z, n)].id; w.ata = w.atb = undefined; M.compute(D); if (!w.why) break; why ||= w.why; } if (w.why) { A.toast(why); return false; } A.selP = new Set([A.codes(w)[w.pts.length >> 1]]); ok = true;
  }); if (ok) A.toast('The branch is there. Move its points with A, change its look with R.'); return ok;
};
/** Moves the place where a branch leaves the lap (e 0) or comes back to it (e 1), and lays its road anew from there to where it is further out. q: { w, e, base: its points before }. */
A.moveEnd = (q, p) => {
  const D = A.D, r = M.nearRoad(A.g, p.x, p.z), n = D.pts.length; if (r.dist > r.s.w / 2 + 40) return; const i = clamp(round(r.s.seg + r.s.t + (q.e ? .9 : -.9)), q.e ? 1 : 0, q.e ? n : n - 1), to = D.pts[i % n]; if (q.w[q.e ? 'b' : 'a'] === to.id) return;
  const P = q.e ? q.base.slice().reverse() : q.base, s = A.g.S[A.g.pi[i % n]], f = q.e ? -1 : 1, tx = s.tx * f, tz = s.tz * f, ahead = p => (p.x - to.x) * tx + (p.z - to.z) * tz, aside = p => (p.x - to.x) * -tz + (p.z - to.z) * tx, side = Math.sign(aside(P[min(3, P.length - 1)])) || 1, out = to.w / 2 + 13;
  let k = 0; while (k < P.length - 3 && Math.hypot(P[k].x - to.x, P[k].z - to.z) < 900 && ahead(P[k]) < 62) k++; const first = { ...P[0], x: to.x + tx * 34 - tz * side * out, z: to.z + tz * 34 + tx * side * out, h: to.h }, c = [first, ...P.slice(k)], l = M.curve(c, false); if (l.length < 3 || l.length > W.LONGEST) return;
  q.w[q.e ? 'b' : 'a'] = to.id; const N = l.map(p => { const a = c[max(0, p.k - 1)], b = c[p.k], d = Math.hypot(b.x - a.x, b.z - a.z) || 1, t = p.k ? clamp(Math.hypot(p.x - a.x, p.z - a.z) / d, 0, 1) : 0, from = t < .5 ? a : b, v = f => M.mix(a[f], b[f], t); return { x: p.x, z: p.z, h: v('h'), w: v('w'), b: v('b'), s: { ...from.s } }; });
  q.w.pts = q.e ? N.reverse() : N; A.selP = new Set([A.codes(q.w)[q.e ? N.length - 1 : 0]]); A.touch('road');
};
/** Drops points that sit on top of each other. */
const tidy = (P, d) => P.filter((p, i) => { const q = P[(i + 1) % P.length]; return i === 0 || Math.hypot(p.x - q.x, p.z - q.z) > d || !q.x && !q.z; });
A.styleSegs = (l, o = A.opt.surf) => { for (const i of l) { const p = A.at(i).p; if (p?.s) p.s = { ...p.s, ...o, theme: A.D.theme }; } A.touch('road'); };
A.sizeBy = k => { const o = A.opt, f = { sculpt: 'size', paint: 'psize', cover: 'csize' }[A.tool] || 'reach2'; o[f] = f === 'reach2' ? clamp(o[f] * k, 2, 120) : clamp(o[f] * k, .1, 10); A.ui('opts'); A.V.paint(); };

// ---- ground brushes ----
A.brushOf = () => { const o = A.opt, G = A.game, by = n => G.brushList.concat(G.moreBrushes ||= G.parts.filter(p => /^Terrain_Brush_(Blur|SmoothTilt)$/.test(p.name)).map(p => ({ part: p, id: M.hashU(p.name + '_CHUNK') }))).find(b => b.part.name === n)?.id; if (A.tool === 'paint') return o.pbrush; if (A.tool === 'cover') return o.cover; if (o.shape === 'smooth') return by('Terrain_Brush_Blur'); if (o.shape === 'level') return o.brushL || by('Terrain_Brush_Level_Smooth'); return o.brush || by('Terrain_Brush_Default_Smooth'); };
A.brushStart = (w, d) => { const o = A.opt, t = A.tool, sc = t === 'sculpt', id = A.brushOf(), size = sc ? o.size : t === 'paint' ? o.psize : o.csize; d.s = M.newStroke(A.D, id, { size, turn: sc ? o.turn * RAD : 0, tilt: [sc && o.shape === 'level' ? o.slope * RAD : 0, 0], pos: [w.x, -w.z, w.y] }); d.b = A.game.brushes.get(id); const r = o.follow && !d.all && A.g.M > 3 && M.nearAny(A.g, w.x, w.z, true); if (r) d.rail = { g: r.way || A.g, s: r.s.s, off: r.off, w }; d.level = o.levelPick ? o.level : w.y; d.p = null; d.gap = max(1.2, size * (sc && o.shape !== 'smooth' ? 5 : 12)); A.D.strokes.push(d.s); if (d.all) return; A.brushMove(w, d); if (sc && /raise|lower/.test(o.shape)) d.hold = setInterval(() => { if (!A.V.busy()) return clearInterval(d.hold); A.brushMove(d.p, d, null, true); }, 100); };
/** Where the brush goes next: straight on to w, or along the road at the distance the stroke began at. */
const nextDabs = (w, d) => {
  if (!d.p) return [w]; if (d.rail) {
    const R = d.rail, G = R.g, v = M.nearRoad(G, w.x, w.z); if (!v) return []; let f = v.s.s - R.s; if (G === A.g && A.D.closed) { if (f > G.L / 2) f -= G.L; if (f < -G.L / 2) f += G.L; }
    if (abs(f) > 40 + 4 * Math.hypot(w.x - R.w.x, w.z - R.w.z)) return []; /* (the mouse came near another part of the road) */ R.w = w; const n = Math.floor(abs(f) / d.gap), l = []; for (let i = 1; i <= n; i++) l.push(beside(G, R.s + Math.sign(f) * i * d.gap, R.off)); R.s = M.mod(R.s + Math.sign(f) * n * d.gap, G.L); return l;
  }
  const L = Math.hypot(w.x - d.p.x, w.z - d.p.z), n = Math.floor(L / d.gap); if (L < d.gap) return []; return Array.from({ length: n }, (_, i) => ({ x: M.mix(d.p.x, w.x, (i + 1) / n), z: M.mix(d.p.z, w.z, (i + 1) / n) }));
}, beside = (G, at, off) => { const s = M.atS(G, at); return { x: s.x - s.tz * off, z: s.z + s.tx * off, h: s.h }; };
/** One dab of the brush. h: height for "set to a height", when it isn't that of the stroke. */
const dab = (p, d, h) => {
  const o = A.opt, sc = A.tool === 'sculpt'; if (Math.hypot(p.x, p.z) > A.D.size / 2) return null; let v = 1e-4; if (sc) v = o.shape === 'level' ? (h ?? d.level) - d.s.pos[2] : o.shape === 'smooth' ? 0 : (o.shape === 'lower' !== !!d.lower ? -1 : 1) * o.strength / 2000;
  if (d.s.tilt[0]) v += Math.tan(d.s.tilt[0]) * ((-p.z - d.s.pos[1]) * Math.cos(d.s.turn) - (p.x - d.s.pos[0]) * Math.sin(d.s.turn)); const q = [p.x, -p.z, v]; if (d.s.dabs.length >= 400) A.brushSplit(d); d.s.dabs.push(q); return q;
};
/** The brush all along the lap, or along the branch or trail that is selected, on one side of it or both. */
A.brushAll = () => {
  const o = A.opt, w = A.way(), G = w ? A.g.ways[A.D.ways.indexOf(w)] : A.g; if (!A.D.closed || A.g.M < 4 || !G?.L) return A.toast('Close the loop of the road first.'); A.begin();
  for (const k of o.fside === 'both' ? [-1, 1] : [o.fside === 'left' ? -1 : 1]) { const at = s => beside(G, s, k * (M.atS(G, s).w / 2 + o.fdist)), a = at(0), d = { all: true }; a.y = a.h; A.brushStart(a, d); const n = max(2, round(G.L / d.gap)); let p = null; for (let i = 0; i < n + (w ? 1 : 0); i++) { const q = at(min(G.L - .01, i * G.L / n)); if (p && Math.hypot(q.x - p.x, q.z - p.z) < d.gap * .4) continue; /* (dabs crowd on the inside of a turn) */ p = q; dab(q, d, o.levelPick ? o.level : q.h); } A.brushEnd(d); }
  A.commit({ sculpt: 'Shape along ', paint: 'Paint along ', cover: 'Cover along ' }[A.tool] + (w ? A.wayName(w).toLowerCase() : 'the road'));
};
// ---- strokes that are there already ----
A.strokeKind = s => A.game.brushes.get(s.brush) ? 'shape' : A.game.brushes.parts.get(s.brush)?.a.DiffuseTexture ? 'paint' : 'cover';
A.strokeR = s => s.size * (A.strokeKind(s) === 'paint' ? 15 : 18);
const shown = s => A.opt.bkind === 'all' || A.strokeKind(s) === A.opt.bkind;
/** The strokes at a place, the one on top first. */
A.strokesAt = w => { const l = []; if (w) for (let i = A.D.strokes.length - 1; i >= 0; i--) { const s = A.D.strokes[i], r = A.strokeR(s) ** 2; if (s.dabs.some(d => (d[0] - w.x) ** 2 + (d[1] + w.z) ** 2 < r) && shown(s)) l.push(s); } return l; };
A.strokesIn = test => A.D.strokes.filter(s => { if (!s.dabs.length || !shown(s)) return false; const n = s.dabs.length, x = s.dabs.reduce((a, d) => a + d[0], 0) / n, z = -s.dabs.reduce((a, d) => a + d[1], 0) / n; return test(x, z); });
A.pickedStrokes = () => A.selB.size ? A.D.strokes.filter(s => A.selB.has(s.uid)) : [];
/** Changes the selected strokes. They are replaced and never changed in place, so undo still has the old ones. */
A.setStrokes = fn => { A.D.strokes = A.D.strokes.map(s => A.selB.has(s.uid) ? { ...s, changed: true, ...fn(s) } : s); A.touch('road', 'ground', 'props'); };
const shift = (s, x, z) => ({ pos: [s.pos[0] + x, s.pos[1] - z, s.pos[2]], dabs: s.dabs.map(d => [d[0] + x, d[1] - z, d[2]]) });
A.moveStrokes = (x, z) => A.edit('Move ' + (A.selB.size > 1 ? 'strokes' : 'stroke'), () => A.setStrokes(s => shift(s, x, z)));
A.copyStrokes = (x, z) => { if (A.selB.size) A.edit('Duplicate ' + (A.selB.size > 1 ? 'strokes' : 'stroke'), () => { const l = A.pickedStrokes().map(({ uid, name, raw, ...s }) => M.newStroke(A.D, s.brush, { ...s, ...shift(s, x, z) })); A.D.strokes.push(...l); A.selB = new Set(l.map(s => s.uid)); }); };
A.stackStrokes = up => A.edit(up ? 'Strokes on top' : 'Strokes to the bottom', () => { const l = A.pickedStrokes(), r = A.D.strokes.filter(s => !A.selB.has(s.uid)); A.D.strokes = up ? [...r, ...l] : [...l, ...r]; });
/** How strong a stroke is on average, in metres. */
A.strokePower = s => s.dabs.reduce((a, d) => a + d[2] + s.power, 0) / (s.dabs.length || 1) * 200;
A.strokeLevel = s => s.pos[2] + (s.dabs[0]?.[2] || 0);
A.brushMove = (w, d, e, hold) => { const t = A.tool, l = hold ? [w] : nextDabs(w, d); if (!l.length) return; for (const p of l) { const q = dab(p, d); if (!q) continue; if (t === 'sculpt') { A.land.g.H.set(A.land.base); A.land.g.put(d.b, d.s, q); A.land.base.set(A.land.g.H); d.live = true; } else if (t === 'paint') A.scene.dab(A.D, d.s, q); } d.p = l.at(-1); if (t === 'sculpt') { A.land.road(A.D, A.g, A.pcs, A.game.pieces); A.gl.land(A.land.g.H, A.land.g.w, A.land.half, A.land.g.cell); } else if (t === 'paint') { A.scene.stamp(d.s.brush).then(() => { }); A.scene.paintSeq = A.D.strokes.filter(s => A.game.brushes.parts.get(s.brush)?.a.DiffuseTexture); if (A.scene.cx) A.scene.upload(); } A.V.paint(); };
A.brushSplit = d => { d.s = M.newStroke(A.D, d.s.brush, { size: d.s.size, turn: d.s.turn, tilt: d.s.tilt, pos: d.s.pos }); A.D.strokes.push(d.s); };
A.brushEnd = d => { clearInterval(d.hold); if (!d.s.dabs.length) A.D.strokes = A.D.strokes.filter(s => s !== d.s); if (A.tool === 'sculpt') { A.land.seq = []; A.land.marks.length = 1; } A.touch('road', 'ground', 'props'); };
A.pipette = (p, w, seg) => { const o = A.opt; if (p) { const k = A.game.kind(p.type); if (!k) return; Object.assign(o, { kind: k, rot: round(p.rot), scale: p.s }); A.setTool('place'); A.toast(k.name); return; } if (seg >= 0) { o.surf = { ...A.at(seg).p.s }; o.surfPaint = true; A.setTool('surf'); A.toast('Road style picked. Paint it onto other parts.'); return; } if (w) { const l = A.D.strokes.filter(s => A.game.brushes.parts.get(s.brush)?.a.DiffuseTexture); for (let i = l.length - 1; i >= 0; i--) if (l[i].dabs.some(d => Math.hypot(d[0] - w.x, d[1] + w.z) < 14 * l[i].size)) { o.pbrush = l[i].brush; A.setTool('paint'); A.toast('Surface picked.'); return; } } };

// ---- checks ----
A.marks = () => { if (A.checks) return A.checks; const D = A.D, L = U.check(A), n = D.props.length; D.had ??= D.fromId && !D.draft ? { names: L.filter(m => m.lvl === 'bad' && CAME.includes(m.name)).map(m => m.name), props: n } : { names: [], props: 0 };
    for (const m of L) if (m.lvl === 'bad' && D.had.names.includes(m.name) && (m.name !== CAME[0] || n <= D.had.props)) { m.lvl = 'warn'; m.text += ' It was like this when it was opened, so it can be saved.'; } return A.checks = L; };
A.where = w => { const e = $('#where'); if (e) e.innerHTML = `<b>${w.x.toFixed(0)}, ${(-w.z).toFixed(0)}</b> at <b>${w.y.toFixed(1)} m</b>`; };

// ---- navigator and side view ----
function drawNav(cam) {
  const c = $('#cnav'), r = c.getBoundingClientRect(), q = min(2, devicePixelRatio || 1); if (!r.width || !A.D) return; const W = round(r.width * q), H = round(r.height * q); if (cam && A.navPic?.width === W) { } else { const o = A.navPic = document.createElement('canvas'); o.width = W; o.height = H; const x = o.getContext('2d'), k = H / A.D.size * .96, X = v => W / 2 + v * k, Y = v => H / 2 + v * k; x.fillStyle = A.C.hi; x.beginPath(); x.arc(X(0), Y(0), M.far(A.D, 500) * k, 0, 7); x.fill(); x.fillStyle = A.C.sub; x.globalAlpha = .55; for (const p of A.D.props) x.fillRect(X(p.x) - q * .6, Y(p.z) - q * .6, q * 1.2, q * 1.2); x.globalAlpha = 1; if (A.g.M > 1) { x.beginPath(); A.g.S.forEach((s, i) => i ? x.lineTo(X(s.x), Y(s.z)) : x.moveTo(X(s.x), Y(s.z))); if (A.D.closed) x.closePath(); x.lineJoin = 'round'; x.lineWidth = 3.4 * q; x.strokeStyle = A.C.text; x.stroke(); for (const y of A.g.ways) { x.beginPath(); y.S.forEach((s, i) => i ? x.lineTo(X(s.x), Y(s.z)) : x.moveTo(X(s.x), Y(s.z))); x.lineWidth = (y.branch ? 2.6 : 1.4) * q; x.strokeStyle = y.branch ? A.C.text : A.C.good; x.setLineDash(y.branch ? [] : [3 * q, 3 * q]); x.stroke(); x.setLineDash([]); } const s = A.g.S[0]; x.fillStyle = A.C.acc; x.beginPath(); x.arc(X(s.x), Y(s.z), 3.6 * q, 0, 7); x.fill(); } }
  if (c.width !== W) c.width = W; if (c.height !== H) c.height = H; const x = c.getContext('2d'), k = H / A.D.size * .96; x.clearRect(0, 0, W, H); x.drawImage(A.navPic, 0, 0); const C = A.V.cam; if (!C) return; const Q = A.V.Q, px = W / 2 + C.e[0] * k, py = H / 2 + C.e[2] * k; x.strokeStyle = x.fillStyle = A.C.acc; if (A.view === 'top') { const v = $('#view').getBoundingClientRect(), h = Q.d * Math.tan(.375) * k, w = h * v.width / v.height; x.lineWidth = 1.5 * q; x.strokeRect(W / 2 + Q.t[0] * k - w, H / 2 + Q.t[2] * k - h, 2 * w, 2 * h); } else { const a = Math.atan2(C.t[0] - C.e[0], C.t[2] - C.e[2]), l = 26 * q; x.globalAlpha = .4; x.beginPath(); x.moveTo(px, py); x.lineTo(px + Math.sin(a - .5) * l, py + Math.cos(a - .5) * l); x.lineTo(px + Math.sin(a + .5) * l, py + Math.cos(a + .5) * l); x.fill(); x.globalAlpha = 1; x.beginPath(); x.arc(px, py, 3.4 * q, 0, 7); x.fill(); }
}
$('#cnav').addEventListener('pointerdown', e => { const go = e => { const r = $('#cnav').getBoundingClientRect(), k = r.height / A.D.size * .96, x = (e.clientX - r.left - r.width / 2) / k, z = (e.clientY - r.top - r.height / 2) / k, Q = A.V.Q; Q.t = [x, A.land.at(x, z), z]; if (Q.d > 500 && A.view !== 'top') Q.d = 300; A.V.paint(); }; go(e); const c = $('#cnav'); c.setPointerCapture(e.pointerId); c.onpointermove = go; c.onpointerup = () => c.onpointermove = null; });
let pd = null, cursor = null; const cp = $('#cp');
const LANE = { h: ['Height', 'm'], w: ['Road width', 'm'], b: ['Banking', '°'] };
function pm() { const r = cp.getBoundingClientRect(), { P, g } = A.line(), L = g.L || 1; let a, b; if (A.lane === 'h') { a = min(0, ...P.map(p => p.h - 4)); b = max(20, ...P.map(p => p.h + 6)); } else if (A.lane === 'w') { a = 4; b = max(30, ...P.map(p => p.w + 3)); } else { b = max(20, ...P.map(p => abs(p.b) + 5)); a = -b; } if (pd) [a, b] = pd.r; const l = 42, R = 14, t = 12, B = 22; return { a, b, r, X: s => l + s / L * (r.width - l - R), Y: v => r.height - B - (v - a) / (b - a) * (r.height - t - B), S: x => clamp((x - l) / (r.width - l - R), 0, 1) * L, V: y => a + (r.height - B - y) / (r.height - t - B) * (b - a) }; }
function drawProf() {
  if ($('#prof').hidden || !A.g) return; const m = pm(), q = min(2, devicePixelRatio || 1), W = round(m.r.width * q), H = round(m.r.height * q); if (!W || !H) return; if (cp.width !== W || cp.height !== H) { cp.width = W; cp.height = H; } const x = cp.getContext('2d'), C = A.C, line = A.line(), g = line.g, k = A.lane; x.setTransform(q, 0, 0, q, 0, 0); x.clearRect(0, 0, W, H); if (g.M < 3) { x.fillStyle = C.sub; x.font = '13px "Segoe UI",sans-serif'; x.fillText('The side view shows up once there is some road.', 42, 40); return; }
  x.font = '11.5px "Segoe UI",sans-serif'; const st = m.b - m.a > 60 ? 20 : m.b - m.a > 28 ? 10 : 5; x.fillStyle = C.sub; x.strokeStyle = C.line; x.textAlign = 'right'; for (let v = Math.ceil(m.a / st) * st; v <= m.b; v += st) { const y = round(m.Y(v)) + .5; x.beginPath(); x.moveTo(42, y); x.lineTo(m.r.width - 14, y); x.stroke(); x.fillText(v + (k === 'b' ? '°' : ''), 36, y + 4); }
  x.textAlign = 'center'; const sx = g.L > 4000 ? 1000 : g.L > 1600 ? 500 : 200; for (let s = 0; s <= g.L; s += sx) x.fillText(s ? s + ' m' : 'Start', max(54, m.X(s)), m.r.height - 6); x.textAlign = 'left'; const path = () => { x.beginPath(); g.S.forEach((s, i) => x[i ? 'lineTo' : 'moveTo'](m.X(s.s), m.Y(s[k]))); if (line.closed) x.lineTo(m.X(g.L), m.Y(g.S[0][k])); };
  path(); const z = m.Y(k === 'b' ? 0 : m.a); x.lineTo(m.X(g.L), z); x.lineTo(m.X(0), z); x.closePath(); x.globalAlpha = .2; x.fillStyle = C.acc; x.fill(); x.globalAlpha = 1; path(); x.lineWidth = 2; x.strokeStyle = C.acc; x.lineJoin = 'round'; x.stroke(); if (k === 'h') { x.strokeStyle = C.bad; x.lineWidth = 3.5; for (let i = 1; i < g.M; i++) if (abs(g.S[i].g) > .36) { x.beginPath(); x.moveTo(m.X(g.S[i - 1].s), m.Y(g.S[i - 1].h)); x.lineTo(m.X(g.S[i].s), m.Y(g.S[i].h)); x.stroke(); } } x.lineWidth = 1;
  if (cursor !== null) { x.strokeStyle = C.sub; x.beginPath(); x.moveTo(m.X(cursor), 10); x.lineTo(m.X(cursor), m.r.height - 22); x.stroke(); } line.P.forEach((p, i) => { const on = A.selP.has(line.base + i); x.beginPath(); x.arc(m.X(g.ps[i]), m.Y(p[k]), on ? 5.5 : 3, 0, 7); x.fillStyle = on ? C.acc : '#fff'; x.fill(); x.strokeStyle = on ? '#fff' : '#2b2c31'; x.stroke(); }); const s = cursor !== null ? M.atS(g, min(cursor, g.L - .01)) : null; $('#pinfo').textContent = s ? `${line.way ? A.wayName(line.way) + ', ' : ''}${round(s.s)} m along: ${s.h.toFixed(1)} m high, ${s.w.toFixed(1)} m wide, banked ${abs(s.b).toFixed(0)}°, slope ${round(s.g * 100)}%` : 'Drag a point up or down. Red parts are steep.';
}
A.drawProf = drawProf;
{ const at = e => { const r = cp.getBoundingClientRect(); return [e.clientX - r.left, e.clientY - r.top]; }; A.profPoint = e => { if (!A.g || A.g.M < 3) return -1; const m = pm(), q = at(e); let b = -1, d = 12; const l = A.line(); l.P.forEach((p, i) => { const f = Math.hypot(m.X(l.g.ps[i]) - q[0], m.Y(p[A.lane]) - q[1]); if (f < d) { d = f; b = l.base + i; } }); return b; };
  cp.addEventListener('pointerdown', e => { if (e.button || !A.g || A.g.M < 3) return; const m = pm(), q = at(e), b = A.profPoint(e); if (b < 0) { const s = M.atS(A.line().g, m.S(q[0])); A.V.focus(s.x, s.h, s.z, 110); return; } cp.setPointerCapture(e.pointerId); A.selP = new Set([b]); if (A.tool !== 'pts') A.setTool('pts'); A.begin(); pd = { q: A.grab(b), y: m.V(q[1]), r: [m.a, m.b] }; A.ui(); }); cp.addEventListener('pointermove', e => { if (!A.g || A.g.M < 3) return; const m = pm(), q = at(e); cursor = m.S(q[0]); if (pd) { A.bend(pd.q, A.lane, m.V(q[1]) - pd.y); A.touch('road'); } else drawProf(); }); cp.addEventListener('pointerup', () => { if (pd) { pd = null; A.commit('Change ' + LANE[A.lane][0].toLowerCase()); A.V.paint(); } }); cp.addEventListener('pointerleave', () => { cursor = null; if (!pd) drawProf(); }); }

// ---- start ----
(async () => {
  const say = s => $('#bootmsg').textContent = s;
  try {
    const kept = await fetch('/api/store/settings').then(r => r.ok ? r.json() : null).catch(() => null); if (kept) Object.assign(A.set, kept); A.game = new Game(); await A.game.load(say); A.colours(A.set.colours || A.game.info.theme);
    A.gl = makeGL($('#cg')); if (!A.gl) throw new Error('The 3D view needs WebGL 2. Update your graphics driver or your browser.'); if (new URLSearchParams(location.search).has('hub')) { A.hub = (await import('./hub/page.js')).hub(A); await A.hub.load(say); } A.scene = new Scene(A.game, A.gl, w => { if (w === 'model' || w === 'loaded') A.touch('props'); if ((w === 'loaded' || w === 'road') && A.D) { A.checks = null; A.ui(); } /* (sizes are known now) */ if (w === 'theme') A.touch(); A.V?.paint(); $('#load').hidden = !A.scene.busy; }); await A.scene.real(); A.karts = new TestKarts(A); A.shots = new Shots(A.scene); A.V = makeView(A); A.hub?.ready(); U.build(A); $('#boot').hidden = true; await U.homeScreen(A); $('#home').hidden = false;
    const q = new URLSearchParams(location.search); if (q.get('open')) { const [f, i] = q.get('open').split('-'); U.openTrack(A, f, +i); } else if (q.has('resume')) (A.hub || U).resume(A); window.editor = A; if (inside) return; const here = () => fetch('/api/here').then(r => { if (!r.ok) throw 0; if (A.lost) { A.lost = false; A.toast('The launcher is back.'); } }).catch(() => { if (!A.lost) { A.lost = true; A.toast('The launcher was closed. Keep this window, start the launcher and press ' + A.title + ' there to go on.'); } }); setInterval(here, 20000); addEventListener('pagehide', () => navigator.sendBeacon('/api/bye'));
  } catch (e) { console.error(e); $('#bootmsg').innerHTML = 'The editor could not start.<br>' + esc(e.message); }
})();
