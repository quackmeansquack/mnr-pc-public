// The drivers' faces. The game keeps a driver's baked picture twice: once without a face and once with the eyes and the mouth it has just now, which
// it throws onto the head like slides. Which eyes, which mouth, where they sit and their colours is in the character's file; every eye and mouth
// comes in all the expressions the game's face script (ROBOTOY.AUD) asks for. All of it is read from the player's own copy of the game.
import { unpack, hash } from './pack.js';
import { unpackDxt } from './models.js';
const { min, max, cos, sin, round, floor, PI } = Math, N = 512, PAINT = 0x0899822d, COLOUR = 0xdce06689, TEXT = new TextDecoder('latin1');
const SLOTS = new Map([['SLOT_CHAR_EYES', 'R'], ['SLOT_CHAR_LEFT_EYE', 'L'], ['SLOT_CHAR_MOUTH', 'M']].map(([n, k]) => [hash(n), k])), PICTURE = 0xc07fc577, SHINE = 0x51108b11, MASK = 0x04a79d4b;
// where the slides are thrown from (metres above the driver's feet), and how large one of size 1 is there: measured on the pictures the game baked
const FROM = .9403, SIZE = { L: .1552, R: .1552, M: .158 };

/** The eyes and mouths of PARTS.BIN: id -> { name, at: what belongs to it, by the numbers of the names }. */
export function readParts(file) {
  const v = new DataView(file.buffer, file.byteOffset, file.length), out = new Map(), SZ = [4, 4, 4, 8, 12, 16, 64], text = i => { let e = i; while (file[e]) e++; return [TEXT.decode(file.subarray(i, e)), e + 4 & ~3]; };
  for (const m of TEXT.decode(file).matchAll(/Part_Char_(eye|mouth)\w*/gi)) {
    if (m.index & 3 || m.index < 4) continue; const n = v.getUint32(m.index - 4); if (n > 80) continue; const [name, a0] = text(m.index), at = new Map(); let a = a0, ok = true;
    for (let i = 0; i < n && ok; i++) { const k = v.getUint32(a), t = v.getUint32(a + 4); a += 8; if (t === 7) a = text(a)[1]; else if (t in SZ) { if (t === 1) at.set(k, v.getUint32(a)); a += SZ[t]; } else ok = false; }
    if (ok) out.set(hash(name.toUpperCase()), { name, at });
  }
  return out;
}
/** What a character's file says about its face: slot -> { part, turn, size, tint: three colours 0..1, gloss: what they do to the shine }. */
export function readFace(file) {
  const d = unpack(file), v = new DataView(d.buffer, d.byteOffset, d.length), out = {}, f = (a, n) => Array.from({ length: n }, (_, i) => v.getFloat32(a + 4 * i));
  for (let a = 0; a + 0x114 <= d.length;) { if (v.getUint32(a) !== 0x5288bf5b) { a += 4; continue; } const k = SLOTS.get(v.getUint32(a + 0x50)); if (k) out[k] = { part: v.getUint32(a + 0x54), turn: f(a + 0x58, 3).map(x => x * PI / 180), size: f(a + 0x64, 3), tint: [0x7c, 0x8c, 0x9c].map(o => shade(...f(a + o, 3))), gloss: [0xac, 0xbc, 0xcc].map(o => f(a + o, 3).map(x => x / 100)) }; a += 0x114; }
  return out;
}
/** Hue, saturation (0..100) and value (0..100) as red, green and blue. */
function shade(h, s, v) { s /= 100; v /= 100; const f = n => { const k = (n + h / 60) % 6; return v - v * s * max(0, min(k, 4 - k, 1)); }; return [f(5), f(3), f(1)]; }

/** What each point of the head's part of the picture lies on: { i: its number, x, y, z }, all in one row each. The face looks along -y. */
function head(q) {
  const { pos, uv, index } = q, at = new Map(); for (let t = 0; t < index.length; t += 3) {
    const a = index[t], b = index[t + 1], c = index[t + 2]; if (max(pos[3 * a + 2], pos[3 * b + 2], pos[3 * c + 2]) < .6 || min(pos[3 * a + 1], pos[3 * b + 1], pos[3 * c + 1]) > .05) continue;
    const ax = uv[2 * a] * N, ay = uv[2 * a + 1] * N, bx = uv[2 * b] * N, by = uv[2 * b + 1] * N, cx = uv[2 * c] * N, cy = uv[2 * c + 1] * N, d = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay); if (!d) continue;
    for (let y = max(0, floor(min(ay, by, cy))); y <= min(N - 1, max(ay, by, cy)); y++) for (let x = max(0, floor(min(ax, bx, cx))); x <= min(N - 1, max(ax, bx, cx)); x++) {
      const px = x + .5, py = y + .5, k = ((px - ax) * (cy - ay) - (cx - ax) * (py - ay)) / d, l = ((bx - ax) * (py - ay) - (px - ax) * (by - ay)) / d, j = 1 - k - l; if (min(j, k, l) < -.001) continue;
      at.set(y * N + x, [0, 1, 2].map(o => j * pos[3 * a + o] + k * pos[3 * b + o] + l * pos[3 * c + o]));
    }
  }
  const n = at.size, i = new Int32Array(n), p = new Float32Array(3 * n); let o = 0; for (const [k, w] of at) { i[o] = k; p.set(w, 3 * o++); } return { i, p };
}
/** The points of the head a slide falls on: { i, u, v }. The right eye is thrown in a mirror. */
function thrown(H, k, s) {
  const i = [], u = [], v = [], [a, b, c] = s.turn, ca = cos(a), sa = -sin(a), cb = cos(b), sb = sin(b), cc = cos(c), sc = -sin(c), w = SIZE[k] * s.size[0] * (k === 'R' ? -1 : 1), h = SIZE[k] * s.size[1]; if (!w || !h) return { i, u, v };
  for (let n = 0; n < H.i.length; n++) {
    const x = H.p[3 * n], y = H.p[3 * n + 1], z = H.p[3 * n + 2] - FROM, X = x * cc + y * sc, Y = -x * sc + y * cc, y2 = Y * ca + z * sa, z2 = -Y * sa + z * ca; if (y2 > 0) continue;
    const U = .5 + (X * cb + z2 * sb) / w, V = .5 - (-X * sb + z2 * cb) / h; if (U < 0 || V < 0 || U >= 1 || V >= 1) continue; i.push(H.i[n]); u.push(U); v.push(V);
  }
  return { i, u, v };
}
/** A colour of a picture between its points; what can be seen through counts less. */
function spot(p, u, v, o) {
  const x = u * p.w - .5, y = v * p.h - .5, x0 = floor(x), y0 = floor(y), fx = x - x0, fy = y - y0; o[0] = o[1] = o[2] = o[3] = 0;
  for (let j = 0; j < 2; j++) for (let i = 0; i < 2; i++) { const q = 4 * (min(p.h - 1, max(0, y0 + j)) * p.w + min(p.w - 1, max(0, x0 + i))), a = (i ? fx : 1 - fx) * (j ? fy : 1 - fy), t = p.px[q + 3] / 255 * a; o[0] += p.px[q] * t; o[1] += p.px[q + 1] * t; o[2] += p.px[q + 2] * t; o[3] += t; }
  if (o[3] > 0) { o[0] /= o[3]; o[1] /= o[3]; o[2] /= o[3]; } return o;
}
/** Half as large. apart: its four channels have nothing to do with each other (a mask). */
function halved(p, apart) { const w = p.w >> 1, h = p.h >> 1, px = new Uint8Array(4 * w * h); for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) { let a = 0; const s = [0, 0, 0]; for (const q of [0, 1, p.w, p.w + 1]) { const k = 4 * (2 * y * p.w + 2 * x + q), t = p.px[k + 3], z = apart ? 1 : t; a += t; for (let c = 0; c < 3; c++) s[c] += p.px[k + c] * z; } const o = 4 * (y * w + x); for (let c = 0; c < 3; c++) px[o + c] = apart ? s[c] / 4 : a ? s[c] / a : 0; px[o + 3] = a / 4; } return { w, h, px }; }
/** What an expression puts on the picture: { i, d: colour and how much of it covers, s: shine }. */
function slide(T, s, D, S, M) {
  const n = T.i.length, i = [], d = [], g = [], c = [0, 0, 0, 0], m = [0, 0, 0, 0], h = [0, 0, 0, 0]; for (let k = 0; k < n; k++) {
    const u = T.u[k], v = T.v[k]; spot(D, u, v, c); if (c[3] < .01) continue; const tint = [1, 1, 1], gloss = [1, 1, 1];
    if (M) { const q = 4 * (min(M.h - 1, floor(v * M.h)) * M.w + min(M.w - 1, floor(u * M.w))); [M.px[q + 3], M.px[q], M.px[q + 1]].forEach((w, l) => { w /= 255; for (let j = 0; j < 3; j++) { tint[j] += (s.tint[l][j] - tint[j]) * w; gloss[j] += (s.gloss[l][j] - gloss[j]) * w; } }); }
    if (S) spot(S, u, v, h); i.push(T.i[k]); d.push(c[0] * tint[0], c[1] * tint[1], c[2] * tint[2], c[3]); g.push(h[0] * gloss[0], h[1] * gloss[1], h[2] * gloss[2]);
  }
  return { i: Int32Array.from(i), d: Float32Array.from(d), s: S ? Float32Array.from(g) : null };
}
/** One of the game's baked pictures as plain colours. */
export function plain(file) {
  const d = unpack(file); if (d.length < N * N * 2) return Uint8Array.from(unpackDxt(d, N, N, 1)); const o = new Uint8Array(N * N * 4), v = new DataView(d.buffer, d.byteOffset);
  for (let i = 0; i < N * N; i++) { const p = v.getUint16(2 * i); o[4 * i] = round((p >> 11) * 255 / 31); o[4 * i + 1] = round((p >> 5 & 63) * 255 / 63); o[4 * i + 2] = round((p & 31) * 255 / 31); o[4 * i + 3] = 255; } return o;
}
/** The picture without a face has heights where the finished one has directions. */
export function slopes(h) { const o = new Uint8Array(h.length), at = (x, y) => h[4 * ((y & N - 1) * N + (x & N - 1)) + 1]; for (let y = 0; y < N; y++) for (let x = 0; x < N; x++) { const q = 4 * (y * N + x); o[q] = max(0, min(255, 124 + .6 * (at(x + 1, y) - at(x - 1, y)))); o[q + 1] = max(0, min(255, 125 + .6 * (at(x, y + 1) - at(x, y - 1)))); o[q + 2] = 255; o[q + 3] = 255; } return o; }

/** Makes faces for racers. res: the game's models and pictures (cars.js), parts: readParts. */
export class Faces {
  constructor(res, parts) { this.res = res; this.parts = parts; this.heads = new WeakMap(); this.made = new WeakMap(); }
  /** The face of racer r in a kart (two karts can have the same driver, each with a face of their own), or null: it has none, or this copy of the game doesn't know the character. */
  of(r, pictures, car) { let l = this.made.get(car); if (!l) this.made.set(car, l = new Map()); let p = l.get(r); if (!p) l.set(r, p = this.make(r, pictures)); return p; }
  async make(r, pictures) {
    const { res } = this, key = r.driverPaint; if (!/^[0-9A-F]{16}$/.test(key || '')) return null; const file = await res.get('/api/res/character/' + key).catch(() => null); if (!file) return null; const slots = readFace(file); if (!Object.keys(slots).length) return null;
    const from = async (a, k) => { for (const b of '51') { const p = pictures.get(`${key}_${a}_${k}_${b}`) || (a === 'BASE' ? await res.get(`/game/COMPOSITES/ROM/COMPRESSED/${key}_${a}_${k}_${b}.BIN`).catch(() => null) : null); if (p) return plain(p); } return null; };
    const [d, s, n, had] = await Promise.all([from('BASE', 'D'), from('BASE', 'S'), from('BASE', 'N'), from('FINAL', 'N')]); if (!d) return null;
    let H = null; for (const ids of r.pose.driver?.skins || []) { const m = await res.model((ids || []).find(x => x)), q = m && m.max[2] > 1.1 && m.min[2] < .1 && m.meshes.find(x => x.textures.find(t => t.slot === COLOUR)?.id === PAINT); if (q) { H = this.heads.get(q); if (!H) this.heads.set(q, H = head(q)); break; } }
    return H ? new Face(this, slots, H, d, s, had || n && slopes(n)) : null;
  }
  async pixels(id, apart) { if (!id) return null; const d = await this.res.get('/api/res/picture/' + id).catch(() => null); if (!d) return null; const v = new DataView(d.buffer, d.byteOffset), w = v.getInt32(0, true), h = v.getInt32(4, true); let p = { w, h, px: unpackDxt(d.subarray(64), w, h, v.getInt32(12, true)) }; while (p.w > 160) p = halved(p, apart); return p; }
}
class Face {
  constructor(all, slots, H, d, s, n) {
    this.all = all; this.gl = all.res.gl; this.base = { d, s }; this.now = {}; this.slots = Object.entries(slots).filter(([, q]) => all.parts.has(q.part)).map(([k, q]) => ({ k, q, T: thrown(H, k, q), has: new Map() }));
    let x0 = N, y0 = N, x1 = -1, y1 = -1; for (const { T } of this.slots) for (const i of T.i) { const x = i % N, y = floor(i / N); x0 = min(x0, x); x1 = max(x1, x); y0 = min(y0, y); y1 = max(y1, y); } this.box = x1 < 0 ? null : [x0, y0, x1 - x0 + 1, y1 - y0 + 1];
    this.own = { tex: this.gl.painted(d, N), nrm: n && this.gl.painted(n, N), spc: s && this.gl.painted(s, N) };
  }
  /** Which part a slot shows for an expression: every eye and mouth names its own for all of them. */
  part(slot, name) { const p = this.all.parts.get(slot.q.part), id = p.at.get(hash('ANIM_' + (/^sil$/i.test(name) ? 'REST' : name.toUpperCase()))); return id && this.all.parts.has(id) ? id : slot.q.part; }
  /** An expression, once its pictures are there. */
  slide(slot, id) { let p = slot.has.get(id); if (!p) { const at = this.all.parts.get(id).at, one = k => this.all.pixels(at.get(k), k === MASK); slot.has.set(id, p = { ready: null }); p.done = Promise.all([one(PICTURE), one(SHINE), one(MASK)]).then(([D, S, M]) => { p.ready = D ? slide(slot.T, slot.q, D, S, M) : { i: [], d: [], s: null }; }).catch(() => { p.ready = { i: [], d: [], s: null }; }); } return p; }
  /** Gets every expression the character has, so that none is late. */
  load() { return Promise.all(this.slots.flatMap(s => { const p = this.all.parts.get(s.q.part), ids = new Set([s.q.part]); for (const id of p.at.values()) if (this.all.parts.has(id)) ids.add(id); return [...ids].map(id => this.slide(s, id).done); })); }
  /** Shows a face: { L, R, M }, names of expressions. True if that changed the picture. */
  show(want) {
    let anew = false; for (const s of this.slots) { const id = this.part(s, want[s.k] || 'STANDARD'); if (this.now[s.k] === id || !this.slide(s, id).ready) continue; this.now[s.k] = id; anew = true; } if (!anew || !this.box) return false;
    const [X, Y, w, h] = this.box, cut = b => { const o = new Uint8Array(4 * w * h); for (let y = 0; y < h; y++) o.set(b.subarray(4 * ((Y + y) * N + X), 4 * ((Y + y) * N + X + w)), 4 * y * w); return o; }, d = cut(this.base.d), g = this.base.s && cut(this.base.s);
    for (const s of this.slots) { const p = this.now[s.k] && s.has.get(this.now[s.k]).ready; if (!p) continue; for (let k = 0; k < p.i.length; k++) { const i = p.i[k], o = 4 * ((floor(i / N) - Y) * w + i % N - X), a = p.d[4 * k + 3]; for (let c = 0; c < 3; c++) { d[o + c] += (p.d[4 * k + c] - d[o + c]) * a; if (g && p.s) g[o + c] += (p.s[3 * k + c] - g[o + c]) * a; } } }
    this.gl.repaint(this.own.tex, d, X, Y, w, h); if (g) this.gl.repaint(this.own.spc, g, X, Y, w, h); return true;
  }
}