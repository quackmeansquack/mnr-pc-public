// Turns the open track into something gl.js can draw: road pieces bent along the road, props, painted ground, small pictures.
import { hashU, view } from './pack.js';
import { get } from './game.js';
import { unpackDxt } from './models.js';
import { matrix, makeGL, look } from './gl.js';
import { clamp, strips, shape, branches, W } from './doc.js';
import { mul, phase, burning, wander, WANDERER } from './moves.js';
import { unseen, layers, flat, scaled, cut, hang, finder, soil } from './decals.js';

const COLOUR = 0xdce06689, GROUP = 6, LOAD = 6, FLASH = 0x19410f73; // (FLASH: a picture that only lights up for a moment, like cameras in the crowd)
/** Where a prop's fire comes out, which way and how far it goes, in its own axes. */
const FIRE = { FlameVent: { at: [0, 0, .3], way: [0, 0, 1], long: 7, wide: 1.6 }, UFOwithLaser: { at: [0, 0, 10], way: [0, 0, -1], long: 9.5, wide: .8 } };
const boxes = m => m.meshes.length > 0 && m.meshes.every(x => x.faint);   // (a model of nothing but see-through boxes: where something reacts)
export class Scene {
  constructor(game, gl, changed) { this.g = game; this.gl = gl; this.changed = changed; this.models = new Map(); this.tex = new Map(); this.road = []; this.busy = 0; this.queue = []; this.paintSeq = []; this.stamps = new Map(); this.laid = new Map(); this.paints = new Map(); this.version = 0; }
  // ---- models ----
  run(fn) { return new Promise((ok, no) => { this.queue.push(() => fn().then(ok, no)); this.next(); }); }
  next() { while (this.busy < LOAD && this.queue.length) { this.busy++; this.queue.shift()().finally(() => { this.busy--; this.next(); if (!this.busy && !this.queue.length) this.changed('loaded'); }); } }
  async texture(id, pack) {
    if (!id) return null; let t = this.tex.get(id); if (!t) { t = (async () => { return this.load(this.gl, id, pack); })(); this.tex.set(id, t); } return t;
  }
  /** A game texture, or the paint of a dirt road ("colour|mask"), for one of the two views. */
  async load(gl, id, pack) {
    if (typeof id !== 'string') { const q = await this.g.texture(id, pack); return q && (q.kind === 2 ? { t: gl.cube(q), kind: 'cube', cut: 0, name: q.name } : { t: gl.texture(q), cut: q.cut, name: q.name }); }
    const [a, b] = id.split('|'), c = await this.g.texture(hashU(a), pack), m = await this.g.texture(hashU(b), 'GLOBAL'); if (!c) return null; const N = 256, d = rgba(c), k = m && rgba(m), x = document.createElement('canvas'); x.width = x.height = N; const q = x.getContext('2d'), im = q.createImageData(N, N), full = /DirtRoad$/i.test(b);
    for (let j = 0; j < N; j++) for (let i = 0; i < N; i++) { const o = 4 * (j * N + i), p = 4 * ((j * c.h / N | 0) * c.w + (i * c.w / N | 0)); im.data[o] = d[p]; im.data[o + 1] = d[p + 1]; im.data[o + 2] = d[p + 2]; im.data[o + 3] = k ? k[4 * (((full ? .5 : j / N) * m.h | 0) * m.w + (i * m.w / N | 0))] : 255; }
    q.putImageData(im, 0, 0); return { t: gl.picture(x), cut: -2, name: a };
  }
  /** Gives a mesh on the card the game's own shader (real.js), as soon as it is there. */
  dress(m, x, pack) { const r = this.gl.real; if (!r || !x.shader) return m; r.material(x, id => this.texture(id, pack), 'inst').then(q => { if (q) { m.real = q; this.changed('model'); } }).catch(e => console.warn(x.material, e)); return m; }
  /** Turns on the game's own look: its shaders, sky and colours. False if the player's files don't have what it takes. */
  async real() {
    const own = async n => { const d = await get('/api/res/picture/' + hashU(n)); return { w: view(d).getInt32(0, true), h: view(d).getInt32(4, true), mips: view(d).getInt32(8, true), dxt: view(d).getInt32(12, true), data: d.subarray(64) }; };
    try { await this.gl.look(get, own); return true; } catch (e) { console.warn('the game\'s look', e); return false; }
  }
  /** A model on the card, or null while it is still being read. */
  model(name, pack) {
    const k = pack + '|' + name; let m = this.models.get(k); if (m !== undefined) return m.meshes ? m : null; m = {}; this.models.set(k, m);
    m.p = this.run(async () => { const q = await this.g.model(name, pack); if (!q) { m.none = true; return m; } const list = []; for (const x of q.meshes) { if (/shadow/i.test(x.material) || shell(name, x) || !x.index.length || unseen(x) && this.g.decal(name)) continue; const c = x.textures.find(t => t.slot === COLOUR), t = await this.texture(c && c.id, q.pack); if (c && !t && x.textures.some(t => t.slot === FLASH)) continue; const y = this.gl.mesh(x, t && t.t, t ? t.cut : 0); y.faint = !!t && /^GEN_TRANSPARENT/i.test(t.name); /* (boxes that only show in an editor) */ list.push(this.dress(y, x, q.pack)); } m.min = q.min; m.max = q.max; m.raw = q; m.meshes = list; this.changed('model'); return m; }).catch(e => { m.none = true; console.warn(name, e); return m; });
    return null;
  }
  /** Size of a prop in its own axes, for picking and for the outline. touch: only of the part that catches karts, where it has one. */
  box(k, touch) {
    const own = touch ? 'touch' : 'box'; if (k[own]) return k[own]; const b = [1e9, 1e9, 1e9, -1e9, -1e9, -1e9]; let all = true;
    for (const q of k.pieces) { let m = this.model(q.model, this.packFor(k, q)); if (!m) { all = this.models.get(this.packFor(k, q) + '|' + q.model)?.none && all; continue; } if (touch) m = m.raw?.touch || m; const p = q.pos || [0, 0, 0], s = q.size || 1, r = q.turn ? Math.max(...[0, 1].map(i => Math.max(Math.abs(m.min[i]), Math.abs(m.max[i])))) * s : 0; for (let i = 0; i < 3; i++) { b[i] = Math.min(b[i], p[i] + (r && i < 2 ? -r : m.min[i] * s)); b[3 + i] = Math.max(b[3 + i], p[i] + (r && i < 2 ? r : m.max[i] * s)); } }
    if (b[0] > b[3]) return [-2, -2, 0, 2, 2, 4]; if (all) k[own] = b; return b;
  }
  packFor(k, q) { return q.theme !== undefined && q.theme !== k.theme ? this.g.packOf(q.theme) || k.pack : k.pack; }
  // ---- props ----
  props(name, list, y, o = {}) {
    this.spots ||= new Map(); for (const n of this.spots.keys()) if (n.startsWith(name)) this.spots.delete(n); this.limbs ||= new Map(); this.limbs.set(name, []); const by = new Map(); for (const p of list) { const k = p.kind || this.g.kind(p.type); if (k) (by.get(k) || by.set(k, []).get(k)).push(p); } const seen = new Set(), laid = [];
    for (const [k, l] of by) k.pieces.forEach((q, i) => { const key = name + k.id + '_' + i; seen.add(key); const m = this.model(q.model, this.packFor(k, q)); if (!m || this.zones && name !== 's_' && boxes(m)) return this.gl.put(key, [], null); /* (the ModSpot editor shows where a station reacts only when it is selected) */ const a = new Float32Array(12 * l.length); const e = { l, k, a, m, y, q: k.group ? q : null, o: /TriggerVolume/.test(k.part.name) || this.zones && boxes(m) ? { ...o, ghost: true, al: .3, shadow: false, guide: true } : o }; l.forEach((p, j) => this.set(e, p, j)); this.spots.set(key, e); this.gl.put(key, m.meshes, a, e.o); this.limb(name, key, k, q, l, a, m, o, seen); const d = this.g.decal(q.model); if (d) laid.push({ key, d, a, o }); }); // (invisible regions are see-through here)
    this.move(this.time || 0, name); this.lay(name, laid);
    for (const k of this.gl.sets.keys()) if (k.startsWith(name) && !seen.has(k)) this.gl.put(k, [], null);
  }
  /** Paints what the game paints on road and ground for some props (decals.js). list: { key, d: what, a: where (12 numbers each), o }. */
  lay(name, list) {
    const was = this.laid.get(name) || new Map(), now = new Map(); this.laid.set(name, now); if (list.length && this.land && !this.under) this.under = [this.road.flatMap(r => r?.find || []), [soil(this.land), ...this.laidOn || []]];
    for (const { key, d, a, o } of list) {
      const id = 'laid_' + key, sign = this.version + '|' + !!o.ghost + '|' + a.join(), old = was.get(id), p = this.paint_(d); if (old?.sign === sign && old.p === p) { now.set(id, old); was.delete(id); old.o = o; this.press(id, old); continue; } if (!p) { now.set(id, { d, a, o, meshes: [] }); continue; }
      const parts = [0, 1].map(() => ({ pos: [], normal: [], uv: [], index: [] })); for (let j = 0; j < a.length; j += 12) { const m = a.subarray(j, j + 12); let hit = false; (this.under || []).forEach((l, i) => l.forEach(f => { hit = cut(d, m, f, parts[i]) || hit; })); if (!hit) hang(d, m, parts[1]); }
      now.set(id, { d, a, o, sign, p, meshes: parts.map(g => { if (!g.index.length) return []; const q = { pos: new Float32Array(g.pos), normal: new Float32Array(g.normal), uv: new Float32Array(g.uv), index: new Uint32Array(g.index) }; return p.real && !o.ghost ? [Object.assign(this.gl.mesh(q, p.l[0].t, -1), { real: p.real })] : p.l.map(x => Object.assign(this.gl.mesh(scaled(q, x.k), x.t, -1), { anim: x.anim })); }) }); this.press(id, now.get(id));
    }
    for (const [id, e] of was) { if (!now.get(id)?.p) for (const i of [0, 1]) this.gl.put(id + i, [], null); if (now.get(id) !== e) e.meshes.flat().forEach(m => this.gl.drop(m)); }
  }
  /** Only what is painted for some props, where the props themselves come from elsewhere (replays). */
  painted(props) {
    const by = new Map(); for (const p of props) { const k = p.kind || this.g.kind(p.type); k?.pieces.forEach((q, i) => { const d = this.g.decal(q.model), key = 'w_' + k.id + '_' + i; if (d) (by.get(key) || by.set(key, { key, d, q: k.group ? q : null, l: [], o: {} }).get(key)).l.push(p); }); }
    this.lay('w_', [...by.values()].map(({ key, d, q, l, o }) => { const a = new Float32Array(12 * l.length); l.forEach((p, j) => matrix(a, 12 * j, p, p.y, q)); return { key, d, a, o }; }));
  }
  press(id, e) { e.meshes.forEach((l, i) => { if (l.length) this.gl.still(id + i, l, { lift: (i ? 0 : this.lift ?? .14) + .012, shadow: false, ...e.o, laid: true }); else this.gl.put(id + i, [], null); }); }
  /** The pictures and the shader of one of them, or null while they are being read. */
  paint_(d) {
    const had = this.paints.get(d); if (had !== undefined) return had; this.paints.set(d, null); const x = id => this.texture(id, 'GLOBAL'), r = this.gl.real;
    Promise.all([Promise.all(layers(d).map(async l => ({ ...l, t: (await x(l.id))?.t }))), r ? r.material(d, x, 'inst').catch(e => (console.warn(d.name, e), null)) : null]).then(([l, real]) => { this.paints.set(d, { l: l.filter(q => q.t), real }); this.again_(m => [...m.values()].some(e => e.d === d)); this.changed('model'); }).catch(e => console.warn(d.name, e)); return null;
  }
  /** Road or ground changed: what is painted on them has to be cut out anew. */
  relay(land) { if (land) this.land = land; this.version++; this.under = null; this.again_(m => m.size); }
  again_(which) { for (const [n, m] of this.laid) if (which(m)) this.lay(n, [...m].map(([id, e]) => ({ key: id.slice(5), d: e.d, a: e.a, o: e.o }))); }
  /** Where a prop stands: as the track says, or as stir() was told. */
  set(e, p, j) { const w = e.q ? undefined : this.stirred?.get(p); if (w === undefined) matrix(e.a, 12 * j, p, e.y ? e.y(p) : p.y, e.q); else if (w) e.a.set(w, 12 * j); else e.a.fill(0, 12 * j, 12 * j + 12); }
  /** Props that are somewhere else for now: prop -> its 12 numbers, or null while it is gone. Those not in it any more go back to their place. */
  stir(now) {
    const was = this.stirred; if (!now?.size && !was?.size) return; this.stirred = now; const all = new Set([...was?.keys() || [], ...now?.keys() || []]); if (!all.size) return;
    for (const [key, e] of this.spots || []) { let hit = false; e.l.forEach((p, j) => { if (all.has(p)) { this.set(e, p, j); hit = true; } }); if (!hit) continue; this.gl.put(key, e.m.meshes, e.a, e.o); for (const l of this.limbs.values()) for (const x of l) if (x.a === e.a) x.now = null; }
  }
  /** What karts can drive on of some props as they are right now: their triangles in the world, nine numbers each. */
  decks(props) {
    const out = [], old = this.deckAt ||= new Map(), next = new Map(); for (const [key, e] of this.spots || []) e.l.forEach((p, j) => {
      if (!props.has(p)) return; const x = [...this.limbs.values()].flat().find(x => x.a === e.a), add = (n, model, m) => {
        const id = key + ':' + j + ':' + n, had = old.get(id); if (had && had.p === p && had.m.every((v, i) => v === m[i])) { next.set(id, had); return out.push(had); } const T = [], w = i => [m[0] * i[0] + m[1] * i[1] + m[2] * i[2] + m[3], m[4] * i[0] + m[5] * i[1] + m[6] * i[2] + m[7], m[8] * i[0] + m[9] * i[1] + m[10] * i[2] + m[11]];
        for (const q of model.raw?.meshes || []) { if (/shadow|collision|_trans|glow/i.test(q.material)) continue; for (let i = 0; i < q.index.length; i += 3) { const [a, b, c] = [0, 1, 2].map(k => w(q.pos.subarray(3 * q.index[i + k], 3 * q.index[i + k] + 3))), n = [(b[1] - a[1]) * (c[2] - a[2]) - (b[2] - a[2]) * (c[1] - a[1]), (b[2] - a[2]) * (c[0] - a[0]) - (b[0] - a[0]) * (c[2] - a[2]), (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])]; if (Math.abs(n[1]) > .3 * Math.hypot(...n)) T.push(...a, ...b, ...c); } }
        const d = { p, id, m: Array.from(m), T: new Float32Array(T) }; next.set(id, d); out.push(d); };
      if (x?.out) x.parts.forEach((q, k) => add(k, q[3], x.out[k].subarray(12 * j, 12 * j + 12))); add('b', e.m, (x?.body || e.a).subarray(12 * j, 12 * j + 12));
    }); this.deckAt = next; return out;
  }
  /** How far the road is drawn above the ground's own height, so that they don't flicker from far away. */
  raise(v) { const was = this.lift ?? .14; if (Math.abs(v - was) < was * .25) return; this.lift = v; this.road.forEach((r, k) => { if (r) this.gl.still('road' + k, r.meshes, { lift: v, dim: .74 }); }); for (const m of this.laid.values()) for (const [id, e] of m) this.press(id, e); }
  /** The parts of a prop that move, each a model of its own: the file with its movements says which. */
  limb(name, key, k, q, l, a, m, o, seen) {
    const all = this.limbs.get(name), moves = this.g.moves, add = (model, base, off) => {
      const mv = moves?.of(model, () => this.changed('model')); if (!mv) return; const e = { l, k, mv, model, a, o, key, off, base, parts: [], was: [] }; mv.bones.forEach((b, i) => { if (i === mv.root || /^(COL_|Emitter)|Blocker\d(_CL)?$/i.test(b.name)) return; const n = key + (off ? 'w' : '') + '_' + i, p = this.model(b.name, this.packFor(k, q)); seen.add(n); if (p?.meshes.length) e.parts.push([i, n, p.meshes, p]); else this.gl.put(n, [], null); });
      if (e.parts.length || base || mv.bones.length === 1) all.push(e);
    };
    const w = WANDERER[String(q.model).toLowerCase()]; if (w) { const p = this.model(w, this.packFor(k, q)); seen.add(key + 'w'); if (p) add(w, p.meshes, (p, t) => wander(k, n => this.g.value(p, k, n), t)); } else add(q.model, null, null);
  }
  /** Puts everything that moves where it is t seconds into a race. */
  move(t, only) {
    this.time = t; const fire = []; for (const [name, l] of this.limbs || []) if (!only || name === only) for (const e of l) {
      const n = e.l.length, at = e.l.map(p => phase(e.k, e.model, e.mv, s => this.g.value(p, e.k, s), t)), now = at.map(a => a ? a[0] + ':' + a[1].toFixed(3) : '').join() + (e.off ? t : ''); if (now === e.now) continue; e.now = now; let last = '', g; const own = e.base || e.mv.bones.length === 1, out = e.parts.map(() => new Float32Array(12 * n)), body = own && new Float32Array(12 * n);
      for (let j = 0; j < n; j++) { const s = String(at[j]); if (s !== last || !g) g = this.g.moves.pose(e.mv, at[j]); last = s; let w = Array.from(e.a.subarray(12 * j, 12 * j + 12)); if (e.off) { const q = e.off(e.l[j], t), a = q.turn * Math.PI / 180, c = Math.cos(a), d = Math.sin(a); w = mul(w, [c, -d, 0, q.x, d, c, 0, q.y, 0, 0, 1, 0]); } e.parts.forEach(([i], k) => out[k].set(mul(w, g[i]), 12 * j)); if (body) body.set(mul(w, g[e.mv.root]), 12 * j); }
      e.out = out; e.body = body; e.parts.forEach(([, key, meshes], k) => this.gl.put(key, meshes, out[k], e.o)); if (body) this.gl.put(e.off ? e.key + 'w' : e.key, e.base || this.gl.sets.get(e.key).meshes, body, e.o);
    }
  }
  /** How many props move by themselves or spit fire. */
  movers(list) { const s = new Set(), T = [0, .7, 1.9, 4.3, 9.1, 17], many = f => new Set(T.map(f)).size > 1; for (const l of this.limbs?.values() || []) for (const e of l) for (const p of e.l) if (e.off || many(t => String(phase(e.k, e.model, e.mv, n => this.g.value(p, e.k, n), t)))) s.add(p); for (const p of list) { const k = p.kind || this.g.kind(p.type); if (k?.behaviour && many(t => !!burning(k, n => this.g.value(p, k, n), t))) s.add(p); } return s.size; }
  /** The flames of the props that spit fire, as gl.fire takes them. */
  flames(list, t) {
    const out = [], a = new Float32Array(12), rnd = n => { const x = Math.sin(n * 12.9898) * 43758.5453; return x - Math.floor(x); }; for (const p of list) { const k = p.kind || this.g.kind(p.type), b = k?.behaviour && burning(k, s => this.g.value(p, k, s), t); if (!b) continue; matrix(a, 0, p, p.y); const L = FIRE[k.behaviour] || FIRE.FlameVent, f = Math.floor(t * 60) + (p.uid || 0) * 131; for (let j = 0; j < 44; j++) { const u = rnd(f * .37 + j), v = (j / 44 + t * 2.3) % 1, w = L.wide * (.35 + v), x = [0, 1, 2].map(i => L.at[i] + L.way[i] * v * b * L.long + (rnd(j + 7 * i) - .5) * w); out.push(...[0, 4, 8].map(r => a[r] * x[0] + a[r + 1] * x[1] + a[r + 2] * x[2] + a[r + 3]), (.9 + u) * L.wide * .8 * p.s, 1, .42 - .22 * v, .08, .3 * (1 - v) + .04); } }
    return out.length ? new Float32Array(out) : null;
  }
  // ---- road ----
  /** Only the stretches that changed are bent again. */
  async bends(D, g, pieces) {
    const run = this.roadRun = (this.roadRun || 0) + 1, need = new Set(), jobs = []; let wait = [];
    if (g.segs) for (const s of strips(g, pieces)) { for (let i = 0; i < s.segs; i++) for (const q of s.list[i] || []) { const p = this.g.pieces.byId.get(q.part); if (p) need.add(p); } for (let k = 0; k * GROUP < s.segs; k++) jobs.push({ k: (s.way ? 500 * (s.way.j + 1) : 0) + k, s, from: k * GROUP, to: Math.min(s.segs, (k + 1) * GROUP) }); }
    for (const p of need) { const a = this.g.byId.get(p.id).a, pack = this.g.packOf(p.theme) || 'GLOBAL'; p.pack = pack; p.model = a.Model; if (!p.src) wait.push(this.g.roadModel(this.g.byId.get(p.id), pack).then(m => { p.src = m; })); }
    if (wait.length) { await Promise.all(wait); if (run !== this.roadRun) return; }
    const live = new Set(jobs.map(j => j.k)); this.road.forEach((old, k) => { if (live.has(k) || !old) return; this.gl.put('road' + k, [], null); old.meshes.forEach(m => this.gl.drop(m)); this.road[k] = null; });
    for (const { k, s: S, from, to } of jobs) {
      const key = [], near = (r, i) => { for (let l = 0; l < 5; l++) key.push(r.lanes[l][i], r.lanes[l][i + 1], r.tangents[l][i], r.tangents[l][i + 1]); }; for (let i = from; i < to; i++) { key.push((S.list[i] || []).map(q => q.part + ':' + (q.flags & 0x301)).join()); near(S, i); if (!S.way) for (const q of S.list[i] || []) { const y = q.flags & 0x300 && W.forkWay(g, q, i); if (y) { if (i + 1 === to) near(S, i + 1); const e = q.flags & 0x200 ? y.N - 4 : 0; for (let u = 0; u < 3; u++) near(y.all, e + u); } } } const s = key.join(';'), old = this.road[k];
      if (old && old.key === s) continue;
      const by = new Map(); for (let i = from; i < to; i++) for (const q of S.list[i] || []) { const p = this.g.pieces.byId.get(q.part), put = p && p.src && shape(g, S, q, i); if (!put) continue; for (const m of p.src.meshes) { const c = m.textures.find(t => t.slot === COLOUR), id = c ? c.id : 0, soft = /_trans/i.test(m.material), key = soft + '|' + id + (this.gl.real ? '|' + m.mat : ''); if (/shadow/i.test(m.material)) continue; (by.get(key) || by.set(key, { id, soft, m, pack: p.src.pack || p.pack, list: [] }).get(key)).list.push([m, put]); } }
      const meshes = [], find = []; for (const b of by.values()) { let nv = 0, ni = 0; for (const [m] of b.list) { nv += m.pos.length / 3; ni += m.index.length; } const P = new Float32Array(nv * 3), N = new Float32Array(nv * 3), U = new Float32Array(nv * 2), C = new Uint8Array(nv * 4), I = new Uint32Array(ni), real = this.gl.real && b.m.shader, G = real ? new Float32Array(nv * 3) : null, U1 = real ? new Float32Array(nv * 2) : null; let v = 0, w = 0;
        for (const [m, put] of b.list) { const c = m.pos.length / 3; const own = P.subarray(3 * v, 3 * (v + c)); put(m.pos, own); if (!b.soft) this.solid?.(own, m.index); const e = new Float32Array(m.pos.length); for (let j = 0; j < e.length; j++) e[j] = m.pos[j] + m.normal[j] * .3; put(e, e, m.pos); for (let j = 0; j < c; j++) { const o = 3 * (v + j), x = e[3 * j] - P[o], y = e[3 * j + 1] - P[o + 1], z = e[3 * j + 2] - P[o + 2], l = Math.hypot(x, y, z) || 1; N[o] = x / l; N[o + 1] = y / l; N[o + 2] = z / l; } if (real && m.tangent) { for (let j = 0; j < e.length; j++) e[j] = m.pos[j] + m.tangent[j] * .3; put(e, e, m.pos); for (let j = 0; j < c; j++) { const o = 3 * (v + j), x = e[3 * j] - P[o], y = e[3 * j + 1] - P[o + 1], z = e[3 * j + 2] - P[o + 2], l = Math.hypot(x, y, z) || 1; G[o] = x / l; G[o + 1] = y / l; G[o + 2] = z / l; } if (m.uv1) U1.set(m.uv1, 2 * v); } U.set(m.uv, 2 * v); C.set(m.color, 4 * v); for (let j = 0; j < m.index.length; j++) I[w + j] = m.index[j] + v; v += c; w += m.index.length; }
        if (!b.soft) find.push(finder(P, N, I)); const t = await this.texture(b.id, b.pack); if (run !== this.roadRun) { meshes.forEach(m => this.gl.drop(m)); return; } meshes.push(this.dress(this.gl.mesh({ pos: P, normal: N, uv: U, color: C, index: I, tangent: G, uv1: U1 }, t && t.t, b.soft ? -2 : t ? t.cut : 0), b.m, b.pack)); }
      this.road[k] = { key: s, meshes, find }; this.gl.still('road' + k, meshes, { lift: this.lift ?? .14, dim: .74 }); if (old) old.meshes.forEach(m => this.gl.drop(m));
    }
    this.relay(); this.changed('road');
  }
  // ---- sky and ground of a theme ----
  async theme(t, size = 1024) {
    const scale = size / 1024; if (this.pano?.length && this.themeNow === t && this.panoScale !== scale) this.gl.still('pano', this.pano, { shadow: false, cull: true, dim: .5, scale }); this.panoScale = scale;
    if (this.themeNow === t) return; this.themeNow = t; this.pano = null; const pack = this.g.packOf(t), id = n => hashU(n), first = async l => { for (const n of l) { const x = await this.texture(id(n), pack); if (x) return x; } return null; };
    this.gl.put('pano', [], null); const m = await this.g.model('PanoramaTheme' + t, pack).catch(() => null) || await this.g.model('PANORAMATHEME' + t, pack).catch(() => null), l = []; if (m) for (const x of m.meshes) { const c = x.textures.find(q => q.slot === COLOUR), q = await this.texture(c && c.id, m.pack); l.push(this.dress(this.gl.mesh(x, q && q.t, q ? q.cut : 0), x, m.pack)); }
    this.gl.put('sky', [], null); if (this.gl.real) { this.gl.earth(Math.floor(t)).then(() => this.changed('theme')).catch(e => console.warn('ground', e)); const s = await this.g.model('FX_SKYDOME_' + t, pack).catch(() => null) || await this.g.model('FX_SKYDOME_99', 'THEME99').catch(() => null); if (s && this.themeNow === t) this.gl.still('sky', s.meshes.map(x => this.dress(this.gl.mesh(x, null, 0), x, s.pack)), { far: true, shadow: false }); }
    const base = await this.g.texture(id('TRN_ColB_T' + t + '_Default'), pack), cliff = await first([`TRN_Cliffs_Thm_${t}_D`, `TRN_CLIFFS_THM${t}_D`]), detail = await this.g.texture(id(`TRN_THEME${t}_DETAILMAP`), pack);
    if (this.themeNow !== t) return; this.pano = l; if (l.length) this.gl.still('pano', l, { shadow: false, cull: true, dim: .5, scale: this.panoScale }); const shine = t > 5 && t < 7 && await this.g.texture(id('GEN_WindowreflectBlurred01_D'), pack).catch(() => null); if (this.themeNow !== t) return; this.look = { shine: shine && this.gl.texture(shine), base: base ? average(base) : null, cliff: cliff && cliff.t, detail: detail && this.gl.texture(detail) }; this.changed('theme');
  }
  // ---- painting ----
  async stamp(id) {
    let s = this.stamps.get(id); if (s) return s.c ? s : s.p; s = {}; this.stamps.set(id, s);
    s.p = (async () => { const p = this.g.brushes.parts.get(id), n = p && p.a.DiffuseTexture; if (!n) return s.c = false, s; const pack = this.g.packOf(Math.floor(p.a.Theme ?? 0)) || 'GLOBAL', t = await this.g.texture(hashU(n), pack), m = await this.g.texture(hashU(p.a.MaskTexture || ''), 'GLOBAL'); if (!t) return s; const d = rgba(t); const c = document.createElement('canvas'), z = 64; c.width = c.height = z; const x = c.getContext('2d'), im = x.createImageData(z, z), k = m && rgba(m);
      for (let j = 0; j < z; j++) for (let i = 0; i < z; i++) { const o = 4 * (j * z + i), a = 4 * ((j * t.h / z | 0) * t.w + (i * t.w / z | 0)); for (let q = 0; q < 3; q++) im.data[o + q] = d[a + q]; const r = Math.hypot(i / z - .5, j / z - .5) * 2; let w = clamp((1 - r) * 3, 0, 1); if (t.dxt === 5) w = Math.min(w * 1.5, d[a + 3] / 255); else if (k) w = Math.min(w, k[4 * ((j * m.h / z | 0) * m.w + (i * m.w / z | 0))] / 255 + .2); im.data[o + 3] = 255 * w; }
      x.putImageData(im, 0, 0); s.c = c; s.col = average(t); const g = p.a.DetailTexture && await this.g.texture(hashU(p.a.DetailTexture), pack), e = g ? rgba(g) : [0, 0, 0], v = document.createElement('canvas'), y = v.getContext('2d'); v.width = v.height = z; y.drawImage(c, 0, 0); y.globalCompositeOperation = 'source-in'; y.fillStyle = `rgb(${e[0]},${e[1]},${e[2]})`; y.fillRect(0, 0, z, z); s.d = v; return s; })(); return s.p;
  }
  /** Colour strokes onto one picture laid over the ground. */
  async paint(D) {
    const N = 2048, list = D.strokes.filter(s => this.g.brushes.parts.get(s.brush)?.a.DiffuseTexture), seq = this.paintSeq; if (this.canvas && seq.length === list.length && seq.every((s, i) => s === list[i]) && this.paintSize === D.size) return;
    await Promise.all([...new Set(list.map(s => s.brush))].map(b => this.stamp(b))); if (!this.canvas) { this.canvas = document.createElement('canvas'); this.canvas.width = this.canvas.height = N; this.cx = this.canvas.getContext('2d', { willReadFrequently: false }); const c = document.createElement('canvas'); c.width = c.height = N / 2; this.dx = c.getContext('2d'); }
    let k = 0; if (this.paintSize === D.size && seq.length <= list.length && seq.every((s, i) => s === list[i])) k = seq.length; else { this.cx.clearRect(0, 0, N, N); this.dx.clearRect(0, 0, N, N); } for (; k < list.length; k++) for (const d of list[k].dabs) this.dab(D, list[k], d); this.paintSeq = list; this.paintSize = D.size; this.upload();
  }
  /** Grass, flowers and stones where ground cover was painted, in the mix and sizes the game uses for the theme.
      floor(x, z): height of the ground there. A sample of what the game grows, which is denser near the kart. */
  cover(D, G, floor) {
    this.grown = null; this.tuft = null;
    const theme = Math.floor(D.theme), N = 256, cell = D.size / N, map = new Uint8Array(N * N), kinds = new Map(this.g.brushList.filter(b => b.cat === 'E3GroundCover').map(b => [b.id, b.part.name])); let any = false;
    for (const s of D.strokes) { const n = kinds.get(s.brush); if (!n) continue; const m = /Channel(\d)/i.exec(n), v = m ? +m[1] + 1 : 0, r = 17 * s.size / cell; for (const d of s.dabs) { const x = (d[0] + D.size / 2) / cell, y = (d[1] + D.size / 2) / cell; for (let j = Math.max(0, Math.ceil(y - r)); j <= Math.min(N - 1, y + r); j++) for (let i = Math.max(0, Math.ceil(x - r)); i <= Math.min(N - 1, x + r); i++) if ((i - x) ** 2 + (j - y) ** 2 < r * r) { map[j * N + i] = v; if (v) any = true; } } }
    const seen = new Set(), all = map.slice(), roads = [...G.S || [], ...branches(G).flatMap(y => y.S)]; if (any) {
      for (const q of roads) { const r = ((q.w || 20) / 2 + 3) / cell, x = (q.x + D.size / 2) / cell, y = (D.size / 2 - q.z) / cell; for (let j = Math.max(0, Math.ceil(y - r)); j <= Math.min(N - 1, y + r); j++) for (let i = Math.max(0, Math.ceil(x - r)); i <= Math.min(N - 1, x + r); i++) if ((i - x) ** 2 + (j - y) ** 2 < r * r) map[j * N + i] = 0; }
      const mix = [0, 1, 2].map(c => { const a = this.g.parts.find(p => p.name === `GroundCoverTheme${theme}_${c}`)?.a; if (!a) return null; const w = ['1076be5f', '14b7a3e8', '19f48531'], lo = ['c55415fd', 'c195084a', 'ccd62e93'], hi = ['509852de', '54594f69', '591a69b0'], l = [a['7f9853f8'], a.Model1, a.Model2].map((n, i) => n && { n, w: a[w[i]] || 0, lo: a[lo[i]] || 1, hi: a[hi[i]] || 1 }).filter(Boolean), t = l.reduce((s, x) => s + x.w, 0) || 1; let k = 0; for (const x of l) x.to = k += x.w / t; return { l, many: a.MaxInstances || 500 }; });
      const n1 = Math.ceil(D.size), road = new Uint8Array(n1 * n1); for (const q of roads) { const r = (q.w || 20) / 2 + 1, x = q.x + D.size / 2, y = q.z + D.size / 2; for (let j = Math.max(0, Math.ceil(y - r)); j <= Math.min(n1 - 1, y + r); j++) for (let i = Math.max(0, Math.ceil(x - r)); i <= Math.min(n1 - 1, x + r); i++) if ((i - x) ** 2 + (j - y) ** 2 < r * r) road[j * n1 + i] = 1; } this.grown = { map: all, N, cell, D, mix, floor, theme, road, n1, at: new Map() }; let full = 0; for (const v of map) if (v && mix[v - 1]) full += mix[v - 1].many; const each = Math.min(cell * cell / 1000 * .3, 45000 / Math.max(1, full)), out = new Map(); let seed = 7; const rnd = () => (seed = Math.imul(seed ^ seed >>> 15, 2246822519) + 0x6D2B79F5 | 0, ((seed ^ seed >>> 13) >>> 0) / 4294967296);
      for (let c = 0; c < map.length; c++) { const m = map[c] && mix[map[c] - 1]; if (!m || !m.l.length) continue; let n = m.many * each; n = Math.floor(n) + (rnd() < n % 1 ? 1 : 0); while (n-- > 0) { const r = rnd(), k = m.l.find(x => r <= x.to) || m.l[0], x = (c % N + rnd() - .5) * cell - D.size / 2, z = D.size / 2 - ((c / N | 0) + rnd() - .5) * cell; (out.get(k.n) || out.set(k.n, []).get(k.n)).push([x, z, rnd() * 360, k.lo + (k.hi - k.lo) * rnd()]); } }
      for (const [n, l] of out) { const key = 'cover_' + n; seen.add(key); const m = this.model(n, this.g.packOf(theme)); if (!m) { if (!this.models.get(this.g.packOf(theme) + '|' + n)?.none) this.again = true; this.gl.put(key, [], null); continue; } const a = new Float32Array(12 * l.length); l.forEach(([x, z, rot, s], i) => matrix(a, 12 * i, { x, z, rot, tx: 0, tz: 0, s }, floor(x, z), null)); this.gl.put(key, m.meshes, a, { shadow: false }); }
    }
    for (const k of this.gl.sets.keys()) if (k.startsWith('cover_') && !seen.has(k)) this.gl.put(k, [], null);
  }
  /** The rest of what grows, around one place: as thick as in a race. (view: for which of several pictures) */
  tufts(x, z, R = 48, view = 0) {
    const G = this.grown; if (!G) { if (this.tuft) { for (const k of this.gl.sets.keys()) if (k.startsWith('tuft_')) this.gl.put(k, [], null); this.tuft = null; } return; } const was = (this.tuft ||= [])[view], pre = `tuft_${view}_`; if (was && !was.again && was.R === R && Math.hypot(x - was.x, z - was.z) < 1.5) return;
    const { map, N, cell, D, mix, floor, road, n1, at } = G, out = new Map(), X = (x + D.size / 2) / cell, Y = (D.size / 2 - z) / cell, r = R / cell, now = this.tuft[view] = { x, z, R, again: false }; if (at.size > 6000) at.clear();
    for (let j = Math.max(0, Math.floor(Y - r)); j <= Math.min(N - 1, Y + r + 1); j++) for (let i = Math.max(0, Math.floor(X - r)); i <= Math.min(N - 1, X + r + 1); i++) {
      const c = j * N + i, m = map[c] && mix[map[c] - 1]; if (!m || !m.l.length) continue; let l = at.get(c);
      if (!l) { l = []; at.set(c, l); let seed = Math.imul(c + 11, 2654435761) | 0; const rnd = () => (seed = Math.imul(seed ^ seed >>> 15, 2246822519) + 0x6D2B79F5 | 0, ((seed ^ seed >>> 13) >>> 0) / 4294967296); let n = m.many * cell * cell / 1000 * THICK; n = Math.floor(n) + (rnd() < n % 1 ? 1 : 0); while (n-- > 0) { const q = rnd(), k = m.l.find(e => q <= e.to) || m.l[0], a = (i + rnd() - .5) * cell - D.size / 2, b = D.size / 2 - (j + rnd() - .5) * cell; if (!road[Math.round(b + D.size / 2) * n1 + Math.round(a + D.size / 2)]) l.push([k.n, { x: a, z: b, rot: rnd() * 360, tx: 0, tz: 0, s: 1 }, k.lo + (k.hi - k.lo) * rnd(), floor(a, b)]); } }
      for (const t of l) { const f = Math.min(1, (R - Math.hypot(t[1].x - x, t[1].z - z)) / 12); if (f > .05) (out.get(t[0]) || out.set(t[0], []).get(t[0])).push(t, f); }
    }
    const seen = new Set(), pack = this.g.packOf(G.theme); for (const [n, l] of out) { const key = pre + n, m = this.model(n, pack); seen.add(key); if (!m) { now.again = !this.models.get(pack + '|' + n)?.none; continue; } const a = new Float32Array(6 * l.length); for (let i = 0; i < l.length; i += 2) { const t = l[i]; t[1].s = t[2] * l[i + 1]; matrix(a, 6 * i, t[1], t[3], null); } this.gl.put(key, m.meshes, a, { shadow: false, view }); }
    for (const k of this.gl.sets.keys()) if (k.startsWith(pre) && !seen.has(k)) this.gl.put(k, [], null);
  }
  dab(D, s, d) { const t = this.stamps.get(s.brush); if (!t?.c || !this.cx) return; for (const [x, c, N] of [[this.cx, t.c, 2048], [this.dx, t.d, 1024]]) { const k = N / D.size, r = 40 * s.size * k; x.save(); x.translate((d[0] + D.size / 2) * k, (D.size / 2 - d[1]) * k); x.rotate(-s.turn); x.drawImage(c, -r / 2, -r / 2, r, r); x.restore(); } }
  upload() { const all = (x, n) => new Uint8Array(x.getImageData(0, 0, n, n).data.buffer); this.gl.paint(all(this.cx, 2048), 2048, all(this.dx, 1024), 1024); this.changed('paint'); }
}
/** Shapes that only karts and things bump into. */
const shell = (name, x) => (/collision/i.test(x.material) || /_CL$/i.test(name)) && x.textures.length < 2;
const THICK = 1; // (how much of a brush's number grows on 1000 square metres)
export const rgba = t => { if (t.dxt) return unpackDxt(t.data, t.w, t.h, t.dxt); const n = t.w * t.h, d = new Uint8Array(4 * n); for (let i = 0; i < n; i++) { d[4 * i] = t.data[4 * i + 1]; d[4 * i + 1] = t.data[4 * i + 2]; d[4 * i + 2] = t.data[4 * i + 3]; d[4 * i + 3] = t.data[4 * i]; } return d; };
const average = t => { const d = rgba(t), c = [0, 0, 0]; let n = 0; for (let i = 0; i < d.length; i += 16) { for (let k = 0; k < 3; k++) c[k] += (d[i + k] / 255) ** 2; n++; } return c.map(v => v / n); };
/** Small pictures of props for the library, drawn once with a second, small view. */
export class Shots {
  constructor(scene) { this.s = scene; this.done = new Map(); this.q = []; const c = this.c = document.createElement('canvas'); c.width = 168; c.height = 132; this.gl = makeGL(c); this.t = new Map(); this.m = new Map(); }
  get(k, use) { const d = this.done.get(k.id); if (d) return use(d); this.q.push([k, use]); this.go(); }
  forget() { this.q = []; }
  async go() { if (this.on || !this.gl) return; this.on = true; while (this.q.length) { const [k, use] = this.q.shift(); try { if (!this.done.has(k.id)) this.done.set(k.id, await this.shot(k)); use(this.done.get(k.id)); } catch (e) { console.warn(k.name, e); } } this.on = false; }
  async shot(k) {
    const b = [1e9, 1e9, 1e9, -1e9, -1e9, -1e9]; this.gl.clear(/./); let i = 0; const drop = [];
    const all = []; for (const q of k.pieces) { all.push([q, null]); const mv = !k.road && !k.group && await this.s.g.moves.whole(q.model); if (mv) { const at = this.s.g.moves.pose(mv, null); mv.bones.forEach((b, i) => { if (i !== mv.root && !/^(COL_|Emitter)|Blocker\d(_CL)?$/i.test(b.name)) all.push([{ ...q, model: b.name }, at[i]]); }); } }
    for (const [q, at] of all) { let m = await (k.road ? this.s.g.roadModel(k.road, k.pack) : this.s.g.model(q.model, this.s.packFor(k, q))); if (!m) continue; const l = []; for (const x of m.meshes) { if (/shadow|collision/i.test(x.material) || shell(q.model, x) || unseen(x) && this.s.g.decal(q.model)) continue; const c = x.textures.find(t => t.slot === COLOUR); let t = null; if (c) { t = this.t.get(c.id); if (!t) { t = await this.s.load(this.gl, c.id, m.pack) || {}; this.t.set(c.id, t); } if (!t.t && x.textures.some(t => t.slot === FLASH)) continue; } const y = this.gl.mesh(x, t && t.t, t?.cut || (/_trans/i.test(x.material) ? -2 : 0)); l.push(y); drop.push(y); }
      const d = !k.road && this.s.g.decal(q.model); if (d) for (const [n, x] of layers(d).entries()) { let t = this.t.get(x.id); if (!t) { t = await this.s.load(this.gl, x.id, 'GLOBAL') || {}; this.t.set(x.id, t); } if (!t.t) continue; const y = this.gl.mesh(scaled(flat(d, .01 + .01 * n), x.k), t.t, -1); l.push(y); drop.push(y); } if (d && !m.meshes.some(x => !unseen(x))) Object.assign(m = { ...m }, { min: [-d.h, -d.w, 0], max: [d.h, d.w, .1] });
      const a = new Float32Array(12), p = q.pos || [0, 0, 0], s = q.size || 1; matrix(a, 0, { x: 0, y: 0, z: 0, rot: 0, tx: 0, tz: 0, s: 1 }, 0, k.group ? q : null); if (at) a.set(mul(Array.from(a), at)); this.gl.put('s' + i++, l, a, { shadow: false }); if (at) { for (let n = 0; n < 8; n++) for (let j = 0; j < 3; j++) { const v = at[4 * j] * (n & 1 ? m.max : m.min)[0] + at[4 * j + 1] * (n & 2 ? m.max : m.min)[1] + at[4 * j + 2] * (n & 4 ? m.max : m.min)[2] + at[4 * j + 3]; b[j] = Math.min(b[j], v); b[j + 3] = Math.max(b[j + 3], v); } } else for (let j = 0; j < 3; j++) { b[j] = Math.min(b[j], p[j] + m.min[j] * s); b[j + 3] = Math.max(b[j + 3], p[j] + m.max[j] * s); } }
    if (b[0] > b[3]) return null; const c = [(b[0] + b[3]) / 2, (b[2] + b[5]) / 2, -(b[1] + b[4]) / 2], r = Math.hypot(b[3] - b[0], b[4] - b[1], b[5] - b[2]) / 2 || 1, d = r * 2.55; this.gl.draw({ e: [c[0] + d * .62, c[1] + d * .42, c[2] + d * .72], t: c, fov: .8, near: r * .05, far: r * 20, sr: r * 2 }, { sun: [.35, .8, .5], noLand: true });
    if (this.t.size > 160) { for (const t of this.t.values()) if (t.t) this.gl.gl.deleteTexture(t.t); this.t.clear(); } const o = document.createElement('canvas'); o.width = 168; o.height = 132; o.getContext('2d').drawImage(this.c, 0, 0); drop.forEach(m => this.gl.drop(m)); return o;
  }
}
