// A track file as something that can be edited, and back to the exact bytes the game reads.
// Records that are not changed are written back as they were.
import { hash, hashU, crc32, crc64, records, join, unpack, pack, view, half, toHalf } from './pack.js';

export const ID = { road: 0x580579b6, terrain: 0xc3955d35, alt: 0x6041f824, model: 0xc3eca135, object: 0xdd2297fb, region: 0x7a4153fc, prop: 0xe2cbbc01, pin: 0xf3fbc31e, value: 0xe6fd6917, link: 0x4039d6ea, stroke: 0x196b1271, propOrder: 0xaec373b5, strokeOrder: 0x9ab37d32, world: 0xac401e08 };
/** Record type hash that sits at +24 of every record. */
const KIND = { [ID.road]: 0x107cfdcd, [ID.terrain]: 0x896713dd, [ID.alt]: 0x972aad7d, [ID.model]: 0x680da4bc, [ID.object]: 0x7e285369, [ID.region]: 0x9fc116fa, [ID.prop]: 0x7d3e393b, [ID.pin]: 0xfbf5c268, [ID.value]: 0x566d7920, [ID.link]: 0xb6dd82e5, [ID.stroke]: 0x50b71d2a, [ID.propOrder]: 0xf2c03ad2, [ID.strokeOrder]: 0xd62c6cd2, [ID.world]: 0x6962bdfe };
const PARTS = new Set([ID.model, ID.object, ID.region, ID.prop, ID.pin, ID.value, ID.link]);
export const MAX_POINTS = 256, STEP = 20;

const text = (d, o, n) => { let s = ''; for (let i = o; i < o + n && d[i]; i++) s += String.fromCharCode(d[i]); return s; };
const put = (d, o, n, s) => { d.fill(0, o, o + n); for (let i = 0; i < Math.min(n - 1, s.length); i++) d[o + i] = s.charCodeAt(i); };
const vec = (v, o) => [v.getFloat32(o), v.getFloat32(o + 4), v.getFloat32(o + 8)];
const setVec = (v, o, p) => { v.setFloat32(o, p[0]); v.setFloat32(o + 4, p[1]); v.setFloat32(o + 8, p[2]); };

export function read(file) {
  const raw = unpack(file), t = { head: file.slice(0, 0x40), size: raw.length, alts: [], props: [], strokes: [], extra: [] };
  let run = [];
  for (const { id, data: src } of records(raw)) {
    const data = src.slice();
    if (PARTS.has(id)) { run.push({ id, data }); if (id === ID.prop) { t.props.push(readProp(run)); run = []; } continue; }
    if (run.length) throw new Error('A prop in this track is not complete.');
    switch (id) {
      case ID.road: t.road = readRoad(data); break;
      case ID.terrain: t.terrain = data; break;
      case ID.alt: t.alts.push(readAlt(data)); break;
      case ID.stroke: t.strokes.push(readStroke(data)); break;
      case ID.propOrder: t.propOrder = data; break;
      case ID.strokeOrder: t.strokeOrder = data; break;
      case ID.world: t.world = readWorld(data); break;
      default: t.extra.push({ id, data });
    }
  }
  for (const k of ['road', 'terrain', 'propOrder', 'strokeOrder', 'world']) if (!t[k]) throw new Error('This is not a track file the editor knows.');
  // the game goes by these lists, not by the order the records are stored in
  t.propList = list(t.propOrder); t.strokeList = list(t.strokeOrder); return t;
}

export function write(t) {
  const out = [{ id: ID.road, data: writeRoad(t.road) }, { id: ID.terrain, data: t.terrain }];
  for (const a of t.alts) out.push({ id: ID.alt, data: writeAlt(a) });
  out.push(...t.extra);
  for (const p of t.props) out.push(...writeProp(p));
  out.push({ id: ID.propOrder, data: order(t.propOrder, sequence(t.propList, t.props)) });
  for (const s of t.strokes) out.push({ id: ID.stroke, data: writeStroke(s) });
  out.push({ id: ID.strokeOrder, data: order(t.strokeOrder, sequence(t.strokeList, t.strokes)) }, { id: ID.world, data: writeWorld(t.world) });
  return join(out);
}
/** The PC version marks a track made for the 2 km map ("MNR2" in a spare word of the file's header). */
const BIG = 0x4D4E5232, BIG_AT = 0x2C;
export const isBig = t => view(t.head).getUint32(BIG_AT) === BIG || Math.abs(t.world.min[0]) > 600;
export const save = t => { const f = pack(write(t), t.head); if (isBig(t)) view(f).setUint32(BIG_AT, BIG); return f; };

const list = d => { const v = view(d), l = []; for (let i = 0, n = v.getUint32(64); i < n; i++) l.push(v.getUint32(68 + 4 * i)); return l; };
/** The ids of what is left, in the old list's order, with everything new after it. */
export function sequence(old, items) { const have = new Set(items.map(p => p.uid)), seen = new Set(), l = []; for (const u of [...old || [], ...items.map(p => p.uid)]) if (have.has(u) && !seen.has(u)) { seen.add(u); l.push(u); } return l; }

function order(old, uids) {
  const v = view(old), n = v.getUint32(64);
  // the game leaves the ids of deleted props in the list, and now and then names one twice: a list that already has everything is kept
  const now = new Set(); for (let i = 0; i < n; i++) now.add(v.getUint32(68 + 4 * i)); if (uids.every(u => now.has(u)) && (uids.length || !n)) return old;
  const d = new Uint8Array(68 + 4 * uids.length); d.set(old.subarray(0, 64)); const w = view(d);
  w.setUint32(64, uids.length); uids.forEach((u, i) => w.setUint32(68 + 4 * i, u)); return d;
}

// ---- road ----
// Five lanes: middle, right edge, left edge, right shoulder, left shoulder. 256 points, then 256 tangents each.
const LANES = 5, LANE = 6144, PIECES = 30792;
function readRoad(d) {
  const v = view(d), n = v.getUint32(68), lanes = [], tangents = [], pieces = [];
  for (let l = 0; l < LANES; l++) { const a = [], b = []; for (let i = 0; i < n; i++) { a.push(vec(v, 72 + l * LANE + 12 * i)); b.push(vec(v, 72 + l * LANE + 3072 + 12 * i)); } lanes.push(a); tangents.push(b); }
  for (let i = 0, m = v.getUint32(PIECES); i < m; i++) { const o = PIECES + 4 + 28 * i; pieces.push({ flags: v.getUint32(o), part: v.getUint32(o + 4), at: v.getFloat32(o + 8), path: v.getUint32(o + 12) }); }
  return { raw: d, name: text(d, 28, 36), theme: v.getUint16(66) + 1, lanes, tangents, pieces, changed: false };
}
/** Tangents of a closed curve whose last point repeats the first. */
export function tangents(p) {
  const n = p.length - 1, out = [];
  for (let i = 0; i <= n; i++) { const a = p[(i % n + n - 1) % n], b = p[(i % n + 1) % n]; out.push([(b[0] - a[0]) / 2, (b[1] - a[1]) / 2, (b[2] - a[2]) / 2]); }
  return out;
}
function writeRoad(r) {
  if (!r.changed) return r.raw;
  const d = new Uint8Array(r.raw.length), v = view(d), n = r.lanes[0].length;
  if (n > MAX_POINTS) throw new Error('The road is too long: ' + (n - 1) + ' pieces, the game takes ' + (MAX_POINTS - 1) + '.');
  d.set(r.raw.subarray(0, 72)); v.setUint16(66, r.theme - 1); v.setUint32(68, n);
  for (let l = 0; l < LANES; l++) for (let i = 0; i < n; i++) { setVec(v, 72 + l * LANE + 12 * i, r.lanes[l][i]); setVec(v, 72 + l * LANE + 3072 + 12 * i, r.tangents[l][i]); }
  const max = Math.floor((d.length - PIECES - 4) / 28); if (r.pieces.length > max) throw new Error('Too many road pieces.');
  v.setUint32(PIECES, r.pieces.length);
  r.pieces.forEach((p, i) => { const o = PIECES + 4 + 28 * i; v.setUint32(o, p.flags); v.setUint32(o + 4, p.part); v.setFloat32(o + 8, p.at); v.setUint32(o + 12, p.path); });
  return d;
}
// ---- alternate path ----
function readAlt(d) {
  const v = view(d), n = v.getUint32(76), nodes = [];
  for (let i = 0; i < n; i++) { const o = 80 + 192 * i, l = []; for (let k = 0; k < 8; k++) l.push([vec(v, o + 24 * k), vec(v, o + 24 * k + 12)]); nodes.push(l); }
  return { raw: d, name: text(d, 28, 36), key: v.getUint32(64), from: v.getFloat32(68), to: v.getFloat32(72), nodes, changed: false };
}
/** The start of a new record for a branch or a trail. All of a track have the same name and id. */
export function makeAlt(name) { const uid = hash(name); return { raw: blank(80, ID.alt, uid), name, uid }; }
function writeAlt(a) {
  if (!a.changed) return a.raw;
  const d = new Uint8Array(80 + 192 * a.nodes.length), v = view(d); d.set(a.raw.subarray(0, 64));
  put(d, 28, 36, a.name); v.setUint32(12, a.uid ?? view(a.raw).getUint32(12)); v.setUint32(64, a.key); v.setFloat32(68, a.from); v.setFloat32(72, a.to); v.setUint32(76, a.nodes.length);
  a.nodes.forEach((l, i) => l.forEach(([p, t], k) => { setVec(v, 80 + 192 * i + 24 * k, p); setVec(v, 80 + 192 * i + 24 * k + 12, t); }));
  return d;
}

// ---- props ----
function readProp(run) {
  const d = run[run.length - 1].data, v = view(d), p = { parts: run, uid: v.getUint32(128), type: v.getUint32(132), pos: vec(v, 136), size: v.getFloat32(148), turn: v.getFloat32(152), tilt: [v.getFloat32(156), v.getFloat32(160)], flags: v.getUint32(164), snap: v.getUint32(168), values: {}, links: [], owner: 0 };
  // a group can hold several parts with settings: the first one is the one that is edited
  const o = run.find(r => r.id === ID.value || r.id === ID.link), m = run.find(r => r.id === ID.model); p.owner = o ? view(o.data).getUint32(64) : m ? view(m.data).getUint32(12) : 0;
  for (const r of run) {
    const w = view(r.data); if (w.getUint32(64) !== p.owner) continue;
    if (r.id === ID.value) p.values[w.getUint32(68)] = text(r.data, 80, 64);
    if (r.id === ID.link) { p.links.push({ to: w.getUint32(68), when: w.getUint32(72), then: w.getUint32(76) }); }
  }
  p.linkKey = JSON.stringify(p.links); return p;
}
const near = (a, b) => Object.is(Math.fround(a), Math.fround(b));
function writeProp(p) {
  const last = p.parts[p.parts.length - 1], v = view(last.data);
  if (!near(v.getFloat32(136), p.pos[0]) || !near(v.getFloat32(140), p.pos[1]) || !near(v.getFloat32(144), p.pos[2])) setVec(v, 136, p.pos);
  if (!near(v.getFloat32(148), p.size)) v.setFloat32(148, p.size);
  if (!near(v.getFloat32(152), p.turn)) v.setFloat32(152, p.turn);
  if (!near(v.getFloat32(156), p.tilt[0])) v.setFloat32(156, p.tilt[0]);
  if (!near(v.getFloat32(160), p.tilt[1])) v.setFloat32(160, p.tilt[1]);
  v.setUint32(164, p.flags); v.setUint32(168, p.snap);
  let parts = p.parts;
  for (const r of parts) if (r.id === ID.value && view(r.data).getUint32(64) === p.owner) { const k = view(r.data).getUint32(68); if (k in p.values && p.values[k] !== text(r.data, 80, 64)) put(r.data, 80, 12, p.values[k]); }
  if (JSON.stringify(p.links) !== p.linkKey) { // connections come right after the first model
    parts = parts.filter(r => r.id !== ID.link || view(r.data).getUint32(64) !== p.owner); const at = parts.findIndex(r => r.id === ID.model) + 1; parts.splice(at, 0, ...p.links.map(l => ({ id: ID.link, data: makeLink(p.owner, l) }))); p.parts = parts; p.linkKey = JSON.stringify(p.links);
  }
  return parts;
}
const blank = (n, id, uid) => { const d = new Uint8Array(n), v = view(d); v.setUint32(12, uid); if (KIND[id]) v.setUint32(24, KIND[id]); return d; };
export const EVENT = { enter: hashU('OnEnter'), collide: hashU('OnCollide'), activate: hashU('SetOnActivate') };
function makeLink(from, l) { const d = blank(80, ID.link, 0), v = view(d); v.setUint32(64, from); v.setUint32(68, l.to); v.setUint32(72, l.when); v.setUint32(76, l.then); return d; }
export function makeValue(owner, name, val) { const d = blank(144, ID.value, 0), v = view(d); v.setUint32(64, owner); v.setUint32(68, hashU(name)); put(d, 80, 12, String(val)); return d; }

/** Unique ids for new records. */
export function ids(t) {
  const used = new Set(); for (const p of t.props) for (const r of p.parts) used.add(view(r.data).getUint32(12)); for (const s of t.strokes) used.add(s.uid);
  return () => { let u; do u = Math.floor(Math.random() * 0xFFFFFFFF) >>> 0; while (!u || used.has(u)); used.add(u); return u; };
}
const degrees = Math.PI / 180;
/** The gate and the finish line over the start of the road: a prop with an id of its own, the same in every track the game saves. */
export const GATE = { uid: hashU('StartLine02_Chunk'), id: hashU('PROP_StartLine02_Chunk'), flags: 0x80000400, name: 'PROP_StartLine02', pieces: [{ name: 'PROP_StartLine02', object: 'PROP_StartLine02_Prop', model: 'PROP_StartLine02' }] };
/**
 * Builds the records of a new prop from the game's own definition.
 * def: { name, id (name with _CHUNK, or the group's own name), group, pieces: [{ name, model, pin, pos, size, turn }], values: [[name, value]] }
 */
export function makeProp(def, id) {
  const parts = [], regions = []; let owner = 0;
  for (const q of def.pieces) {
    const object = id(), region = id(), mname = '0x' + object.toString(16).padStart(8, '0') + '_Model', model = hashU(mname); owner ||= model;
    const m = blank(136, ID.model, model); put(m, 28, 36, mname); put(m, 64, 64, mname); let v = view(m); v.setUint32(128, model); v.setUint32(132, hashU(q.model)); parts.push({ id: ID.model, data: m });
    let pin = 0; if (q.pin) { const u = pin = id(), t = blank(140, ID.pin, u); v = view(t); v.setUint32(128, u); v.setUint32(132, hashU(q.pin + '_CHUNK')); if (q.pin !== 'Brush_Pinned_Level') v.setFloat32(136, 0.1); parts.push({ id: ID.pin, data: t }); }
    if (model === owner) for (const [n, x] of def.values || []) parts.push({ id: ID.value, data: makeValue(owner, n, x) });
    const s = blank(212, ID.object, object), k = q.size ?? 1, a = (q.turn ?? 0) * degrees, c = Math.cos(a), i = Math.sin(a), at = q.pos || [0, 0, 0]; v = view(s);
    v.setUint32(128, object); v.setUint32(132, hashU(q.object || q.name));
    [c * k, i * k, 0, 0, -i * k, c * k, 0, 0, 0, 0, k, 0, at[0], at[1], at[2], 1].forEach((x, j) => v.setFloat32(136 + 4 * j, x)); v.setUint32(200, pin); v.setUint32(204, model); parts.push({ id: ID.object, data: s });
    const r = blank(144, ID.region, region); v = view(r); v.setFloat32(120, -1); v.setFloat32(124, -1); v.setUint32(128, region); v.setUint32(132, hashU(q.name + '_Region')); v.setUint32(136, 1); v.setUint32(140, object); parts.push({ id: ID.region, data: r }); regions.push(region);
  }
  const u = def.uid || id(), d = blank(180 + 4 * regions.length, ID.prop, u), v = view(d); v.setUint32(128, u); v.setUint32(132, def.id); v.setFloat32(148, 1); v.setUint32(164, def.flags || 0x80001200); v.setUint32(168, 0x11); v.setUint32(176, regions.length); regions.forEach((x, j) => v.setUint32(180 + 4 * j, x));
  parts.push({ id: ID.prop, data: d }); return readProp(parts);
}
/** Whether a prop holds on to the ground under it. Only those level it: some of the game's own buildings don't. */
export const pinned = p => p.parts.some(r => r.id === ID.pin);
/** A copy of a prop with ids of its own. Connections to other props are kept, connections to itself follow the copy. */
export function copyProp(p, id) {
  const map = new Map(), parts = p.parts.map(r => ({ id: r.id, data: r.data.slice() })), swap = (v, o) => { const x = v.getUint32(o); if (map.has(x)) v.setUint32(o, map.get(x)); };
  for (const r of parts) if (r.id === ID.object) map.set(view(r.data).getUint32(12), id());
  for (const r of parts) if (r.id === ID.model) { const old = view(r.data).getUint32(12), s = p.parts.find(q => q.id === ID.object && view(q.data).getUint32(204) === old); let u = id(); if (s) { const n = '0x' + map.get(view(s.data).getUint32(12)).toString(16).padStart(8, '0') + '_Model'; u = hashU(n); put(r.data, 28, 36, n); put(r.data, 64, 64, n); } map.set(old, u); }
  for (const r of parts) if (r.id === ID.region || r.id === ID.prop || r.id === ID.pin) map.set(view(r.data).getUint32(12), id());
  for (const r of parts) { const v = view(r.data); swap(v, 12); if (r.id !== ID.value && r.id !== ID.link) swap(v, 128); if (r.id === ID.object) { swap(v, 200); swap(v, 204); } if (r.id === ID.value || r.id === ID.link) swap(v, 64); if (r.id === ID.link) swap(v, 68); if (r.id === ID.region) for (let k = 0; k < v.getUint32(136); k++) swap(v, 140 + 4 * k); if (r.id === ID.prop) for (let k = 0; k < v.getUint32(176); k++) swap(v, 180 + 4 * k); }
  return Object.assign(readProp(parts), { pos: [...p.pos], size: p.size, turn: p.turn, tilt: [...p.tilt], flags: p.flags, snap: p.snap, values: { ...p.values } });
}

// ---- brush strokes ----
/** The game works a stroke's id out from its name. */
export function strokeName(id) { const name = 'spray_' + id().toString(16); return { name, uid: hashU(name) }; }
function readStroke(d) {
  const v = view(d), n = v.getUint32(172), dabs = []; for (let i = 0; i < n; i++) { const o = 180 + 12 * i; dabs.push([half(v.getUint16(o)), half(v.getUint16(o + 2)), half(v.getUint16(o + 4))]); }
  return { raw: d, uid: v.getUint32(128), brush: v.getUint32(132), pos: vec(v, 136), size: v.getFloat32(148), turn: v.getFloat32(152), tilt: [v.getFloat32(156), v.getFloat32(160)], mode: v.getUint32(164), power: v.getFloat32(168), dabs, changed: false };
}
function writeStroke(s) {
  if (!s.changed && s.raw) return s.raw;
  const d = new Uint8Array(180 + 12 * s.dabs.length + 15 & ~15), v = view(d); if (s.raw) d.set(s.raw.subarray(0, 128)); else { put(d, 28, 36, s.name); put(d, 64, 64, s.name); } v.setUint32(12, s.uid); v.setUint32(24, KIND[ID.stroke]);
  v.setUint32(128, s.uid); v.setUint32(132, s.brush); setVec(v, 136, s.pos); v.setFloat32(148, s.size); v.setFloat32(152, s.turn); v.setFloat32(156, s.tilt[0]); v.setFloat32(160, s.tilt[1]); v.setUint32(164, s.mode); v.setFloat32(168, s.power); v.setUint32(172, s.dabs.length); v.setUint32(176, 16);
  s.dabs.forEach((p, i) => { const o = 180 + 12 * i; v.setUint16(o, toHalf(p[0])); v.setUint16(o + 2, toHalf(p[1])); v.setUint16(o + 4, toHalf(p[2])); if (!i) { v.setUint16(o + 6, 0x400); v.setUint16(o + 8, 0x400); v.setUint16(o + 10, 0x400); } });
  return d;
}

// ---- sun, water, wind, themes ----
const WORLD = { sunHeight: 64, sunTurn: 68, haze: 72, fog: 76, water: 80, a: 84, b: 88, wind: 92 };
function readWorld(d) { const v = view(d), w = { raw: d }; for (const k in WORLD) w[k] = v.getFloat32(WORLD[k]); w.min = vec(v, 104); w.themes = []; for (let i = 0; i < 16; i++) { const x = v.getInt32(116 + 4 * i); if (x > 0) w.themes.push(x); } return w; }
function writeWorld(w) {
  const d = w.raw.slice(), v = view(d); for (const k in WORLD) if (!near(v.getFloat32(WORLD[k]), w[k])) v.setFloat32(WORLD[k], w[k]);
  const now = []; for (let i = 0; i < 16; i++) { const x = v.getInt32(116 + 4 * i); if (x > 0) now.push(x); }
  if (now.join() !== w.themes.join()) for (let i = 0; i < 16; i++) v.setInt32(116 + 4 * i, w.themes[i] ?? -1);
  if (!near(v.getFloat32(104), w.min[0]) || !near(v.getFloat32(108), w.min[1])) { v.setFloat32(104, w.min[0]); v.setFloat32(108, w.min[1]); }
  return d;
}

// ---- a new, empty track ----
/** theme 1 to 7. span: 512 for the normal build area, 1024 for the big map. */
export function blankTrack(name, theme = 1, span = 512) {
  const head = new Uint8Array(0x40); head.set([0x51, 0x43, 0x4D, 0x50, 0, 1, 0, 1, 0, 0, 0, 0x40]);
  const mk = (n, id, uid, label) => { const d = blank(n, id, uid); put(d, 28, 36, label); return d; };
  const terrain = name.slice(0, 27) + '_terrain', road = mk(109572, ID.road, 0x45f3db61, 'trackChunk'), v = view(road); v.setUint16(64, 7); v.setUint16(66, theme - 1);
  const world = mk(188, ID.world, 0x99a1fcb9, 'WorldData'), w = view(world);
  w.setFloat32(64, 0.97); w.setFloat32(68, 2.4); w.setFloat32(72, 0.22); w.setFloat32(76, 0.07); w.setFloat32(80, -15); w.setFloat32(92, 1.03);
  setVec(w, 104, [-span, -span, -50]); for (let i = 0; i < 16; i++) w.setInt32(116 + 4 * i, i ? -1 : theme); w.setFloat32(180, -50); w.setFloat32(184, 150);
  return { head, alts: [], props: [], strokes: [], extra: [], road: Object.assign(readRoad(road), { changed: true }), terrain: mk(5188, ID.terrain, hash(terrain.toLowerCase()), terrain), propOrder: mk(68, ID.propOrder, 0x6b53f634, 'ChunkOrderData'), strokeOrder: mk(68, ID.strokeOrder, 0xe14190bd, 'SprayOrderData'), world: readWorld(world), propList: [], strokeList: [] };
}

// ---- the track's info file (.CMD) ----
/** The DLC pack a theme number belongs to, as an info file names it (0: comes with the game). */
const PACKS = { 5: '5', 6: '06_PACK', 7: '7', 20: 'STUNT_PACK', 21: 'CARNIVAL_PACK', 22: 'CONSTRUCTION_PACK', 23: 'PREHISTORIC_PACK', 24: 'MOONCOLONY_PACK', 25: 'CHRISTMAS_PACK', 26: 'WATERWORLD_PACK', 27: 'JUNKYARD_PACK', 28: 'GLADIATOR_PACK', 29: 'HAUNTED_PACK', 30: 'PROGRESSIVE_PACK', 32: 'WESTERN_PACK', 33: 'PIRATE_PACK', 34: 'ALIEN_PACK', 35: 'MEDIEVAL_PACK' };
export const packId = theme => PACKS[theme] ? hash('DRM_PKG_TS_THEME_' + PACKS[theme]) : 0;
/** Everything an info file says. strings: name, description, maker, parent's name, parent's maker, first maker, region. */
export function readInfo(c) {
  const v = view(c), s = p => { const o = v.getUint32(p); if (!o || p + o >= c.length) return ''; let e = p + o; while (e < c.length && c[e]) e++; return new TextDecoder().decode(c.subarray(p + o, e)); }, l = (p, n) => { const o = v.getUint32(p), k = v.getUint32(n), r = []; if (o) for (let i = 0; i < k && p + o + 4 * i + 4 <= c.length; i++) r.push(v.getUint32(p + o + 4 * i)); return r; };
  return { id: v.getUint32(0x60), author: v.getUint32(0x64), parent: v.getUint32(0x68), parentAuthor: v.getUint32(0x6C), first: v.getUint32(0x70), edit: v.getUint32(0x74), version: v.getUint32(0x78), drm: l(0x90, 0x7C), tags: l(0x94, 0x80), remix: !!(c[0x8C] & 0x80), name: s(0x98), about: s(0x9C), creator: s(0xA0), parentName: s(0xA4), parentCreator: s(0xA8), firstCreator: s(0xAC), region: s(0xB0) };
}
/** info: { id, name, about, author, creator, drm: [ids], tags: [ids], remix } and, for a copy of another track, parent,
    parentName, parentAuthor, parentCreator, first, firstCreator, the way the game itself writes a remix. */
export function makeInfo(file, info) {
  const enc = new TextEncoder(), body = [], head = new Uint8Array(0xB8), v = view(head); let at = 0xB8;
  const add = (ptr, bytes) => { v.setUint32(ptr, at - ptr); body.push(bytes); at += bytes.length; };
  const list = l => { if (!l?.length) return new Uint8Array(1); const b = new Uint8Array(4 * l.length); l.forEach((x, i) => view(b).setUint32(4 * i, x)); return b; };
  const str = s => { const b = enc.encode(s || ''), o = new Uint8Array(b.length + 1); o.set(b); return o; };
  v.setUint32(0, 0xBFDB1ACD); v.setUint32(0x1C, crc32(enc.encode((info.name || '').toLowerCase()))); v.setUint32(0x28, 0x1CF9A0B5); put(head, 0x2C, 0x24, info.name || '');
  v.setUint32(0x60, info.id); v.setUint32(0x64, info.author >>> 0); v.setUint32(0x68, info.parent >>> 0); v.setUint32(0x6C, info.parentAuthor >>> 0); v.setUint32(0x70, (info.first ?? info.author) >>> 0); v.setUint32(0x74, info.edit || 1); v.setUint32(0x78, info.version || 0); v.setUint32(0x7C, info.drm?.length || 0); v.setUint32(0x80, info.tags?.length || 0); v.setUint32(0x84, 1); v.setUint32(0x8C, info.remix === false ? 0x70000000 : 0xF0000000);
  const lists = [list(info.drm), list(info.tags)], strings = [info.name, info.about, info.creator, info.parentName, info.parentCreator, info.firstCreator ?? info.creator, info.region].map(str);
  lists.forEach((b, i) => add(0x90 + 4 * i, b)); strings.forEach((b, i) => add(0x98 + 4 * i, b));
  const out = new Uint8Array(at + 3 & ~3); out.set(head); let o = 0xB8; for (const b of body) { out.set(b, o); o += b.length; }
  const w = view(out); w.setUint32(4, out.length - 16); w.setUint32(8, out.length - 16); return sign(out, file);
}
/** Puts both checksums of an info file right for the track file it belongs to. */
export function sign(cmd, file) {
  const c = cmd.slice(), v = view(c), set = (o, r) => { v.setUint32(o, r[0]); v.setUint32(o + 4, r[1]); }; set(0x50, crc64(file)); set(0x58, infoCheck(c)); return c;
}
export function infoCheck(c) {
  const v = view(c), bits = [], b = c.slice(0x50, 0x90); b.fill(0, 8, 16); bits.push(b);
  for (const [p, n] of [[0x90, 0x7C], [0x94, 0x80]]) { const o = v.getUint32(p), k = v.getUint32(n); if (o && k) bits.push(c.subarray(p + o, p + o + 4 * k)); }
  for (let p = 0x98; p < 0xB4; p += 4) { const o = v.getUint32(p); if (o) bits.push(c.subarray(p + o, c.indexOf(0, p + o))); }
  const all = new Uint8Array(bits.reduce((n, x) => n + x.length, 0)); let o = 0; for (const x of bits) { all.set(x, o); o += x.length; } return crc64(all);
}
