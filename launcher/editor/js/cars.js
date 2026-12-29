// The karts and drivers of a replay: their own parts, paint and bones, all from the player's copy of the game.
import { modelPack, readModel, boneNames, unpackDxt } from './models.js';
import { unpack } from './pack.js';
import { NSTATE, POSES } from './replay.js';
import { plain, slopes } from './faces.js';
import { fate } from './burst.js';
const { min, max, hypot } = Math, COLOUR = 0xdce06689, SHINE = 0xcb460ec7, BUMPS = [0xecadc789, 0xadbe1a5a], FLASH = 0x19410f73, KART_PAINT = 0xee4686e1, DRIVER_PAINT = 0x0899822d, ACROSS = 320, NAMES = new TextDecoder('latin1');
// the colours a player gives a part go over its picture in these two materials (Vynl, skCarPartPaint); a mask says which of the three goes where, mostly the first
const DYED = [0x6a025ef5, 0x6a466c58], MASK = 0xcefc139c;

// ---- places: 12 numbers, three rows of four, in the game's axes ----
export const IDENT = new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0]);
/** b first, then a. */
export function then(o, a, b) { for (let r = 0; r < 12; r += 4) { const x = a[r], y = a[r + 1], z = a[r + 2]; for (let c = 0; c < 4; c++) T[r + c] = x * b[c] + y * b[4 + c] + z * b[8 + c]; T[r + 3] += a[r + 3]; } o.set(T); return o; }
const T = new Float32Array(12);
export function place(o, x, y, z, w, px, py, pz, s = 1) {
  const l = hypot(x, y, z, w) || 1; x /= l; y /= l; z /= l; w /= l;
  o[0] = s * (1 - 2 * (y * y + z * z)); o[1] = s * 2 * (x * y - z * w); o[2] = s * 2 * (x * z + y * w); o[3] = px; o[4] = s * 2 * (x * y + z * w); o[5] = s * (1 - 2 * (x * x + z * z)); o[6] = s * 2 * (y * z - x * w); o[7] = py; o[8] = s * 2 * (x * z - y * w); o[9] = s * 2 * (y * z + x * w); o[10] = s * (1 - 2 * (x * x + y * y)); o[11] = pz; return o;
}
/** The other way round, for places without a size. */
const back = m => new Float32Array([m[0], m[4], m[8], -(m[0] * m[3] + m[4] * m[7] + m[8] * m[11]), m[1], m[5], m[9], -(m[1] * m[3] + m[5] * m[7] + m[9] * m[11]), m[2], m[6], m[10], -(m[2] * m[3] + m[6] * m[7] + m[10] * m[11])]);
/** From the game's axes (z up) to the view's. */
export function seen(o, at, m) { for (let c = 0; c < 4; c++) { const y = m[4 + c]; o[at + c] = m[c]; o[at + 4 + c] = m[8 + c]; o[at + 8 + c] = -y; } return o; }
/** Between two frames: 8 numbers (place in 1/4096 m, turn, size in 1/4096). */
export function between(o, a, i, b, j, k) {
  const h = 1 - k, s = a[i + 3] * b[j + 3] + a[i + 4] * b[j + 4] + a[i + 5] * b[j + 5] + a[i + 6] * b[j + 6] < 0 ? -k : k, q = 4096;
  return place(o, a[i + 3] * h + b[j + 3] * s, a[i + 4] * h + b[j + 4] * s, a[i + 5] * h + b[j + 5] * s, a[i + 6] * h + b[j + 6] * s, (a[i] * h + b[j] * k) / q, (a[i + 1] * h + b[j + 1] * k) / q, (a[i + 2] * h + b[j + 2] * k) / q, (a[i + 7] * h + b[j + 7] * k) / q);
}

/** Single models and pictures of the game, by their ids. */
export class Res {
  constructor(gl) { this.gl = gl; this.models = new Map(); this.pictures = new Map(); this.busy = 0; this.queue = []; }
  get(path) { return new Promise((ok, no) => { this.queue.push(() => fetch(path).then(async r => ok(r.ok ? new Uint8Array(await r.arrayBuffer()) : null)).catch(no)); this.next(); }); }
  next() { while (this.busy < 6 && this.queue.length) { this.busy++; this.queue.shift()().finally(() => { this.busy--; this.next(); }); } }
  /** { meshes, bones, min, max } or null. */
  model(id) {
    let m = this.models.get(id); if (!m) this.models.set(id, m = this.get('/api/res/model/' + id).then(d => { if (!d) return null; const p = modelPack(d), q = readModel(p, id); if (!q) return null; q.bones = boneNames(p, id); q.meshes = q.meshes.filter(x => x.index.length && !/shadow/i.test(x.material) && !(/collision/i.test(x.material) && x.textures.length < 2)); return q; }).catch(() => null)); return m;
  }
  /** The mask of a part whose material doesn't name one goes by the picture's name: HAIR_JIMMY_D has HAIR_JIMMY_M. Without one the whole part gets the first colour. */
  async maskOf(name) { return /_D$/.test(name) && await this.picture(hash(name.slice(0, -1) + 'M')) || this.picture(hash(name + '_M')); }
  /** { t: on the card, name, dxt, clear: how much of it can be seen through } or null. */
  picture(id) {
    if (!id) return Promise.resolve(null); let p = this.pictures.get(id); if (!p) this.pictures.set(id, p = (this.track && AROUND.has(id) ? this.track(id) : Promise.resolve(null)).then(t => t ? { t: t.kind === 2 ? this.gl.cube(t) : this.gl.texture(t), kind: t.kind === 2 ? 'cube' : undefined, name: t.name, dxt: t.dxt, cut: 0 } : this.get('/api/res/picture/' + id).then(d => {
      if (!d) return null; const v = new DataView(d.buffer, d.byteOffset), t = { w: v.getInt32(0, true), h: v.getInt32(4, true), mips: v.getInt32(8, true), dxt: v.getInt32(12, true), name: NAMES.decode(d.subarray(16, 64)).split('\0')[0], data: d.subarray(64) }; if (d[57] === 2) return { t: this.gl.cube(t), kind: 'cube', name: t.name, dxt: t.dxt, cut: 0 }; return { t: this.gl.texture(t), name: t.name, dxt: t.dxt, cut: [0, .42, -1, -3][d[58]] };
    })).catch(() => null)); return p;
  }
}

/** What karts and drivers mirror: every theme has its own under these names. */
const AROUND = new Set(['INDOORSPHENV', 'INDOORSPHENV_CHAR', 'INDOORSPHENV_WEP'].map(hash));
/** The game's number for a name. */
function hash(s) { let c = -1; for (let i = 0; i < s.length; i++) { c ^= s.charCodeAt(i) << 24; for (let k = 0; k < 8; k++) c = c < 0 ? c << 1 ^ 0x04c11db7 : c << 1; } return c >>> 0; }
/** A picture the game baked for a kart or a driver: 512 x 512, 16 bits a point or DXT1. */
function baked(gl, file) {
  const d = unpack(file), n = 512, c = gl.gl, t = c.createTexture(); c.bindTexture(c.TEXTURE_2D, t); c.pixelStorei(c.UNPACK_ALIGNMENT, 2);
  if (d.length >= n * n * 2) { const p = new Uint16Array(n * n), v = new DataView(d.buffer, d.byteOffset); for (let i = 0; i < p.length; i++) p[i] = v.getUint16(2 * i); c.texImage2D(c.TEXTURE_2D, 0, c.RGB565, n, n, 0, c.RGB, c.UNSIGNED_SHORT_5_6_5, p); }
  else c.texImage2D(c.TEXTURE_2D, 0, c.RGBA, n, n, 0, c.RGBA, c.UNSIGNED_BYTE, unpackDxt(d, n, n, 1));
  c.pixelStorei(c.UNPACK_ALIGNMENT, 4); c.generateMipmap(c.TEXTURE_2D); c.texParameteri(c.TEXTURE_2D, c.TEXTURE_MIN_FILTER, c.LINEAR_MIPMAP_LINEAR); const an = c.getExtension('EXT_texture_filter_anisotropic'); if (an) c.texParameterf(c.TEXTURE_2D, an.TEXTURE_MAX_ANISOTROPY_EXT, 8); return t;
}

/** Everything of all racers that is drawn. (faces: a Faces of faces.js, for drivers whose faces move; without it they keep the one in their picture) */
export class Cars {
  constructor(gl, res, replay) { this.gl = gl; this.res = res; this.q = replay; this.paint = new Map(); this.cars = replay.racers.map(r => new Car(this, r)); this.rows = null; }
  /** A racer's baked pictures, { tex, nrm, spc } or null: a creation's come with the recording, the game's own racers' are on the disc. */
  painted(hash, driver) {
    if (!hash) return null; let p = this.paint.get(hash); if (p) return p; const q = this.q.pictures, kinds = ['FINAL', 'BASE'].flatMap(a => [...'51'].map(b => [a, b]));
    const one = async k => {
      const from = kinds.find(([a, b]) => q.get(`${hash}_${a}_${k}_${b}`)), had = from && q.get(`${hash}_${from[0]}_${k}_${from[1]}`), tries = had ? [had] : []; let bare = from?.[0] === 'BASE';
      if (!tries.length) for (const a of ['FINAL', 'BASE']) { const f = await this.res.get(`/game/COMPOSITES/ROM/COMPRESSED/${hash}_${a}_${k}_1.BIN`).catch(() => null); if (f) { tries.push(f); bare = a === 'BASE'; break; } }
      try { return !tries.length ? null : driver && bare && k === 'N' ? this.gl.painted(slopes(plain(tries[0])), 512) : baked(this.gl, tries[0]); } /* (a driver without a face yet has heights there) */ catch (e) { console.warn(e); return null; }
    };
    this.paint.set(hash, p = Promise.all(['D', 'N', 'S'].map(one)).then(([tex, nrm, spc]) => tex && { tex, nrm, spc })); return p;
  }
  load() { return Promise.all(this.cars.map(c => c.load())); }
  /** Puts everybody where they are between two frames. */
  show(a, b, k, eyes = -1) { // (eyes: whose driver isn't drawn, since the picture is what they see)
    const list = [], n = this.cars.length * POSES.length; if (!this.rows || this.rows.length !== n * ACROSS * 4) this.rows = new Float32Array(n * ACROSS * 4);
    this.cars.forEach((c, s) => { const x = a.block.racers[s], y = b.block.racers[s]; const from = list.length; c.drawn = []; if (!c.show(x, a.f, y, b.f, k, s * POSES.length)) return; if (!c.gone) list.push(...(s === eyes || c.bare ? c.items.filter(o => !(s === eyes && o.pose === 'driver') && !(c.bare && o.fate)) : c.items)); if (c.burst) list.push(...c.bits()); c.drawn = list.slice(from); }); /* (drawn: of each racer) */ if (n) this.gl.bones(this.rows, ACROSS, n); this.gl.actors = list;
  }
}

class Car {
  constructor(all, r) { this.all = all; this.r = r; this.items = []; this.at = new Float32Array(IDENT); this.on = false; this.lit = null; this.burst = null; this.since = 0; this.bare = this.gone = false; this.loose = []; this.mime = null; } // (burst: what flew off it, since: seconds since then, bare: only its frame is left, gone: not seen just now, mime: other moves for the driver than those that were recorded)
  async load() {
    const { res, gl } = this.all, r = this.r, mine = this.loading = Symbol(), jobs = [], out = []; if (this.all.faces && this.whose !== r) { this.whose = r; this.face = await this.all.faces.of(r, this.all.q.pictures, this).catch(e => { console.warn(r.name, e); return null; }); if (this.loading !== mine) return; this.face?.show({}); this.face?.load(); }
    const add = (ids, item) => { const id = (ids || []).find(x => x); if (!id) return; const at = out.push(null) - 1; jobs.push((async () => { const m = await res.model(id); if (m) out[at] = await this.parts(m, item); })()); };
    (r.wheels || []).forEach((w, i) => add(w, { node: 2 + i, tint: r.wheelTints?.[i] })); add(r.body, { node: 1, tint: r.bodyTint });
    for (const name of POSES) {
      const p = r.pose[name]; if (!p?.n) continue; const row = POSES.indexOf(name);
      (p.skins || []).forEach((s, i) => add(s, { pose: name, row, names: p.bones, tint: p.tints?.[i], look: p.looks?.[i], put: p.places ? p.places[i] || [] : null }));
      for (const s of p.solids || []) { const a = s.at; add(s.ids, { pose: name, bone: s.bone, off: new Float32Array([a[0], a[4], a[8], a[12], a[1], a[5], a[9], a[13], a[2], a[6], a[10], a[14]]), what: p.bones[s.bone], tint: s.tint, look: s.look }); }
    }
    await Promise.all(jobs); if (this.loading !== mine) return; this.items = out.flat().filter(Boolean); const l = new Map(); for (const o of this.items) if (o.fate > 0) { const k = o.what || o.node; if (!l.has(k)) l.set(k, { box: o.box, of: [] }); l.get(k).of.push(o); } this.loose = [...l.values()];
    // where each bone was when the models were made, the other way round
    this.rest = {}; for (const name of POSES) { const p = r.pose[name]; if (!p?.n || !p.rest?.length) continue; const w = []; for (let i = 0; i < p.n; i++) { const o = p.rest.slice(7 * i, 7 * i + 7), m = place(new Float32Array(12), o[3], o[4], o[5], o[6], o[0], o[1], o[2]); w.push(p.parents[i] >= 0 ? then(m, w[p.parents[i]], m) : m); } this.rest[name] = w.map(back); }
  }
  /** What is drawn for each mesh of a model. (item.put: where the player put it on the driver, [] as it was made, null in replays from before that was kept) */
  async parts(m, item) {
    const { res, gl, all = this.all } = this.all, l = [];
    if (item.put === null && item.names && m.bones?.[0] === 'Bip01 Head' && m.max[2] < .45) return l; // (spikes and the like without their place would lie at the driver's feet)
    for (const x of m.meshes) {
      const of = (...s) => x.textures.find(t => s.includes(t.slot))?.id, c = of(COLOUR); if (!c && x.textures.some(t => t.slot === FLASH)) continue;
      const own = c === KART_PAINT ? await all.painted(this.r.kartPaint) : c === DRIVER_PAINT ? this.face?.own || await all.painted(this.r.driverPaint, true) : null, dyed = !own && item.tint?.length === 9 && DYED.includes(x.shader), [t, n, s, u] = own ? [null, null, null] : await Promise.all([c, of(...BUMPS), of(SHINE), dyed && of(MASK)].map(i => res.picture(i))), k = u || dyed && t && !of(MASK) && await res.maskOf(t.name); if (c && !own && !t && c !== KART_PAINT && c !== DRIVER_PAINT) continue;
      let q = x; if (item.names && m.bones && x.bone) { const to = m.bones.map(b => max(0, item.names.indexOf(b))); q = { ...x, bone: x.bone.map(b => to[b] || 0) }; if (item.put?.length) moved(q, item.put); }
      const bent = !!(item.names && m.bones && x.bone); x.fig ||= new Map(); const key = bent ? item.names.join() + (item.put || '') : ''; let fig = x.fig.get(key); if (!fig) x.fig.set(key, fig = gl.figure(q));
      l.push({ ...item, box: [m.min, m.max], fate: item.pose && item.pose !== 'kart' ? 0 : fate(item.node, item.what), tint: dyed ? item.tint : null, mask: k?.kind ? undefined : k?.t, mesh: fig, row: -1, skin: bent ? item.row : -1, bone: item.pose && !bent ? item.bone ?? 0 : undefined, at: new Float32Array(12), tex: own ? own.tex : t?.t, nrm: own ? own.nrm : n?.t, spc: own ? own.spc : s?.t, cut: /glass/i.test(x.material) && t?.dxt === 5 ? -2 : own ? 0 : t ? t.cut === -1 ? -2 : t.cut : 0, name: x.material, brake: /BRAKELIGHT/i.test(x.material), lamp: /HEADLIGHT/i.test(x.material), al: item.look?.length ? item.look[9] / 255 : 1 });
      const o = l[l.length - 1], q1 = k && !of(MASK) ? { ...x, textures: [...x.textures, { slot: MASK, id: -1 }] } : x, made = { [COLOUR]: own?.tex, [SHINE]: own?.spc, [BUMPS[0]]: own?.nrm, [BUMPS[1]]: own?.nrm };
      gl.real?.material(q1, (i, slot) => i === -1 ? k : made[slot] ? { t: made[slot] } : res.picture(i), 'actor').then(r => { o.real = r; }).catch(e => console.warn(x.material, e));
    }
    return l;
  }
  /** The pieces that flew off it, each drawn once more where it is now. */
  bits() { const l = []; this.loose.forEach((k, i) => { if (this.burst.put(M1, i, this.loose.length, k.box, this.since)) for (const o of k.of) { const q = o.bit ||= Object.assign(Object.create(o), { at: new Float32Array(12) }); seen(q.at, 0, M1); l.push(q); } }); return l; }
  /** False while the racer isn't there. */
  show(x, i, y, j, k, row) {
    this.on = false; if (!x || !x.v[i * x.n]) return false; if (x.r !== this.r) { this.r = x.r; this.load(); } if (!y || y.n !== x.n || !y.v[j * y.n]) { y = x; j = i; }
    const a = x.v, b = y.v, A = i * x.n, B = j * y.n; if (hypot(a[A + NSTATE] - b[B + NSTATE], a[A + NSTATE + 1] - b[B + NSTATE + 1], a[A + NSTATE + 2] - b[B + NSTATE + 2]) > 4096 * 6) k = 0;   // (put back on the track)
    this.on = true; const at = between(this.at, a, A + NSTATE, b, B + NSTATE, k), N = [at]; for (let n = 1; n < 11; n++) N.push(then(new Float32Array(12), at, between(M1, a, A + NSTATE + 8 * n, b, B + NSTATE + 8 * n, k))); this.nodes = N;
    // the bones, first in their parents' axes, then in the model's
    this.pose = {}; const rows = this.all.rows; for (const [p, name] of POSES.entries()) {
      const q = this.r.pose[name]; if (!q?.n) continue; const W = [], own = name === 'driver' ? this.mime : null, node = p === 0 || own ? at : N[5 + p], rest = this.rest?.[name];
      for (let n = 0; n < q.n; n++) {
        const u = A + q.at + 7 * n, v = B + q.at + 7 * n, z = 7 * n, s = a[u + 3] * b[v + 3] + a[u + 4] * b[v + 4] + a[u + 5] * b[v + 5] + a[u + 6] * b[v + 6] < 0 ? -k : k, h = 1 - k, m = own ? place(new Float32Array(12), own[z + 3], own[z + 4], own[z + 5], own[z + 6], own[z], own[z + 1], own[z + 2]) : place(new Float32Array(12), a[u + 3] * h + b[v + 3] * s, a[u + 4] * h + b[v + 4] * s, a[u + 5] * h + b[v + 5] * s, a[u + 6] * h + b[v + 6] * s, (a[u] * h + b[v] * k) / 8192, (a[u + 1] * h + b[v + 1] * k) / 8192, (a[u + 2] * h + b[v + 2] * k) / 8192);
        const f = q.parents[n]; W.push(then(m, f >= 0 ? W[f] : node, m)); if (rest) seen(rows, (row + p) * ACROSS * 4 + 12 * n, then(M1, m, rest[n]));
      }
      this.pose[name] = W;
    }
    const gas = a[A + 9];
    for (const o of this.items) {
      if (o.skin >= 0) { o.row = row + o.skin; o.hide = !this.rest?.[o.pose]; } else if (o.pose) seen(o.at, 0, then(M1, this.pose[o.pose][o.bone], o.off)); else seen(o.at, 0, N[o.node]);
      if (o.brake) o.glow = gas > 10 ? .9 : .15;
    }
    return true;
  }
}
/** A mesh somewhere else: a is the game's matrix, 16 numbers, places in its last row. */
function moved(q, a) {
  const turn = (d, w) => { if (!d) return d; const o = new Float32Array(d.length); for (let i = 0; i < d.length; i += 3) for (let c = 0; c < 3; c++) o[i + c] = d[i] * a[c] + d[i + 1] * a[4 + c] + d[i + 2] * a[8 + c] + w * a[12 + c]; if (!w) for (let i = 0; i < o.length; i += 3) { const l = hypot(o[i], o[i + 1], o[i + 2]) || 1; o[i] /= l; o[i + 1] /= l; o[i + 2] /= l; } return o; };
  q.pos = turn(q.pos, 1); q.normal = turn(q.normal, 0); q.tangent = turn(q.tangent, 0);
}
const M1 = new Float32Array(12);
