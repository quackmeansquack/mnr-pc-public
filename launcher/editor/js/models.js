// Reads the player's own model and texture packs, so the editor can show the real props.
import { records, half, view } from './pack.js';

const MODEL = 0x6df963b3, BUFFER = 0x7a971479, MATERIAL = 0xf5f8516f, PALETTE = 0x982456db, TEXTURE = 0xcdbfa090, PIXELS = 0x5e73cdd7;
const name = (d, o) => { let s = ''; for (; d[o]; o++) s += String.fromCharCode(d[o]); return s; };

/** Index of a ...MODELPACKSTREAMING.BIN: models, buffers and materials by id. */
export function modelPack(file) {
  const p = { models: new Map(), buffers: new Map(), materials: new Map(), palettes: new Map() };
  for (const { id, data } of records(file)) {
    const uid = view(data).getUint32(12);
    if (id === MODEL) p.models.set(uid, data); else if (id === BUFFER) p.buffers.set(uid, data); else if (id === MATERIAL) p.materials.set(uid, data); else if (id === PALETTE) p.palettes.set(uid, data);
  }
  return p;
}
// Pictures that move by themselves (arrows that run along a sign, sirens, flames, waterfalls): how fast across and down, how many
// pictures lie side by side and below each other, and whether it jumps from one to the next or slides.
const MOVES = { a333f11d: [1.5, 0, 5, 1, 1], '3e71b21b': [2, 0, 8, 1, 1], '39422ddd': [.8, 0, 5, 1, 1], '3d9e7560': [1.3, 0, 6, 1, 1], '482bd934': [.5, 0, 2, 1, 1], a7c81b1e: [1, 0, 2, 1, 1], '64dd872f': [0, 1, 1, 2, 1], '536a9e7e': [.5, 0, 4, 1, 1], '39a302c7': [0, 1, 1, 4, 1],
  b7846518: [2.4, 0, 16, 1, 1], c70ccdc5: [2.4, 0, 8, 1, 1], f14471ff: [.5, 0, 4, 1, 1], '2e00eb1f': [0, 1, 1, 1, 0], a8407abe: [0, .75, 1, 1, 0], dc9bdbe7: [0, -.9, 1, 1, 0], '64c4f517': [0, -.4, 1, 1, 0], fdc239f7: [0, -.5, 1, 1, 0], f419e4e9: [0, 1.8, 1, 1, 0], de4a7582: [.1, 0, 1, 1, 0], '13522093': [2, 0, 1, 1, 0], '94f54a53': [-.16, 0, 1, 1, 0], '4f45ed54': [.05, 0, 1, 1, 0] };
function moves(d) { const v = view(d); for (let o = 0x60; o + 28 <= d.length; o += 32) if (v.getUint32(o) === 0xb2f5d3f2) return MOVES[v.getUint32(o + 24).toString(16)] || null; return null; }
/** Every texture id a material mentions, first the one it uses as its colour. */
function textures(d) {
  const v = view(d), out = [];
  for (let o = 0x68; o + 16 <= d.length; o += 32) if (v.getUint32(o + 20) === 0x8b43fabf || v.getUint32(o + 20) === 0x3bc715e0) if (v.getUint32(o + 16) !== 0xffffffff) out.push({ slot: v.getUint32(o - 8), id: v.getUint32(o + 16) });
  return out;
}
/** The settings a material gives its shader: [slot, id of the block] (see real.js). */
function blocks(d) { const v = view(d), out = []; for (let o = 0x60; o + 28 <= d.length; o += 32) if (v.getUint32(o + 24) !== 0xffffffff) out.push([v.getUint32(o), v.getUint32(o + 24)]); return out; }
/** Triangles of one model: { name, min, max, meshes: [{ pos, uv, color, index, textures, material }] } */
export function readModel(p, uid) {
  const d = p.models.get(uid); if (!d) return null;
  const v = view(d), n = v.getUint32(0x80), out = { name: name(d, 0x1c), min: [0x40, 0x44, 0x48].map(o => v.getFloat32(o)), max: [0x50, 0x54, 0x58].map(o => v.getFloat32(o)), meshes: [] };
  const done = new Map();
  for (let i = 0; i < n; i++) {
    const at = 0xc0 + 4 * i, o = at + v.getUint32(at) + 0xc; if (o + 0x70 > d.length) break; // the list holds distances from itself
    const mat = p.materials.get(v.getUint32(o)), first = v.getUint32(o + 0x68), tris = v.getUint32(o + 0x6c), ib = p.buffers.get(v.getUint32(o + 0x20)); if (!ib) continue;
    const vb = [0x30, 0x40, 0x50].map(k => p.buffers.get(v.getUint32(o + k))).filter(Boolean), key = vb.map(b => view(b).getUint32(12)).join();
    if (!done.has(key)) done.set(key, vertices(vb));
    const s = done.get(key); if (!s) continue;
    const w = view(ib), count = Math.min(tris * 3, w.getUint32(0x50) - first), index = new Uint32Array(Math.max(0, count)); for (let k = 0; k < count; k++) index[k] = w.getUint16(0xc0 + 2 * (first + k));
    out.meshes.push({ ...s, index, textures: mat ? textures(mat) : [], blocks: mat ? blocks(mat) : [], mat: v.getUint32(o), anim: mat ? moves(mat) : null, shader: mat && mat.length > 0x7c ? view(mat).getUint32(0x78) : 0, material: mat ? name(mat, 0x1c) : '' });
  }
  return out;
}
// Three streams: position (3 half floats), normal and tangent (11, 11 and 10 bits), and two texture coordinates with a colour.
// Some parts of karts have one texture coordinate (8 bytes, after the others). What bends with bones has the position (16 bits,
// 4096 a metre) with normal and tangent, then four bones and their weights, then one texture coordinate and the colour.
function vertices(list) {
  const code = list.map(b => view(b).getUint32(0x4c)), bent = code[0] === 16, P = bent ? list[0] : list[code.indexOf(6)], C = list[code.indexOf(12)] || (code[2] === 8 && (bent || code.filter(c => c === 8).length > 1) ? list[2] : null), T = bent ? P : list.find((b, i) => code[i] === 8 && b !== C), W = bent ? list[1] : null; if (!P) return null;
  const v = view(P), n = v.getUint32(0x50), pos = new Float32Array(n * 3), normal = new Float32Array(n * 3), tangent = new Float32Array(n * 3), uv = new Float32Array(n * 2), color = new Uint8Array(n * 4).fill(255), uv1 = C && view(C).getUint32(0x4c) === 12 ? new Float32Array(n * 2) : null;
  const ps = bent ? 16 : 6, ts = bent ? 16 : 8, to = bent ? 0xc8 : 0xc0, cs = C ? view(C).getUint32(0x4c) : 0;
  for (let i = 0; i < n; i++) for (let k = 0; k < 3; k++) { const o = 0xc0 + ps * i + 2 * k; pos[3 * i + k] = bent ? v.getInt16(o) / 4096 : half(v.getUint16(o)); }
  if (T) { const w = view(T); for (let i = 0; i < n; i++) for (const [a, o] of [[normal, 0], [tangent, 4]]) { const x = w.getUint32(to + ts * i + o); a[3 * i] = (x << 21 >> 21) / 1023; a[3 * i + 1] = (x << 10 >> 21) / 1023; a[3 * i + 2] = (x >> 22) / 511; } }
  if (C) { const w = view(C); for (let i = 0; i < n; i++) { const o = 0xc0 + cs * i; uv[2 * i] = half(w.getUint16(o)); uv[2 * i + 1] = half(w.getUint16(o + 2)); color.set(C.subarray(o + cs - 4, o + cs), 4 * i); if (uv1) { uv1[2 * i] = half(w.getUint16(o + 4)); uv1[2 * i + 1] = half(w.getUint16(o + 6)); } } }
  if (!W) return { pos, normal, tangent, uv, uv1, color };
  const bone = new Uint8Array(n * 4), weight = new Uint8Array(n * 4); for (let i = 0; i < n; i++) { const o = 0xc0 + 8 * i; bone.set(W.subarray(o, o + 4), 4 * i); weight.set(W.subarray(o + 4, o + 8), 4 * i); }
  return { pos, normal, tangent, uv, color, bone, weight };
}
/** The names of the bones a bent model's points count, in their order; null for a solid one. */
export function boneNames(p, uid) {
  const d = p.models.get(uid), q = d && p.palettes.get(view(d).getUint32(0x78)); if (!q) return null; const n = view(q).getUint32(0x44);
  return Array.from({ length: n }, (_, i) => name(q, 0xf0 + 0x40 * i));
}
/** How a picture is drawn, as its head says: solid, with holes, see-through (blended) or added on top (glows). */
const SEE = new Map([[0x2b068c0a, .42], [0xa3833fde, -1], [0x69dae2d1, -3]]), FORMAT = [0, 1, 3, 5];
/** Index of a ...TEXTUREPACK.PERM.BIN: id -> { name, w, h, mips, dxt, at, size }, without keeping the pack itself. */
export function texturePack(idx, bin) {
  const i = view(idx), b = view(bin), n = i.getUint32(0x54), pixels = new Map(), heads = [];
  for (let k = 0; k < n; k++) {
    const o = i.getUint32(0x58 + 20 * k + 12); if (o + 0x100 > bin.length) continue; const t = b.getUint32(o);
    if (t === PIXELS) pixels.set(b.getUint32(o + 0x8c), { at: o + 0x100, size: b.getUint32(o + 4) - 0xf0 });
    else if (t === TEXTURE) heads.push({ id: b.getUint32(o + 0x1c), name: name(bin, o + 0x2c), w: b.getUint16(o + 0x5c), h: b.getUint16(o + 0x5e), mips: bin[o + 0x60], kind: bin[o + 0x55], dxt: FORMAT[bin[o + 0x54]] ?? 1, cut: SEE.get(b.getUint32(o + 0x64)) || 0, data: b.getUint32(o + 0x74), len: b.getUint32(o + 0x7c) });
  }
  const out = new Map();
  for (const h of heads) { const p = pixels.get(h.data); if (!p) continue; out.set(h.id, { name: h.name, w: h.w, h: h.h, mips: h.mips, kind: h.kind, dxt: h.dxt, cut: h.cut, ...p }); }
  return out;
}
/** Index of a ...TEXTUREPACK.BIN in two parts, the heads and one block with every picture: id -> { name, w, h, mips, dxt, at, size }. */
export function splitPack(perm, temp) {
  const v = view(perm), out = new Map();
  for (let o = 0; o + 0x100 <= perm.length; o += 16 + v.getUint32(o + 4)) { if (v.getUint32(o) !== TEXTURE) continue; const w = v.getUint16(o + 0x5c), h = v.getUint16(o + 0x5e), size = v.getUint32(o + 0x7c), at = v.getUint32(o + 0x78) + v.getUint32(o + 0x80); if (at + size <= temp.length) out.set(v.getUint32(o + 0x1c), { name: name(perm, o + 0x2c), w, h, mips: perm[o + 0x60], kind: perm[o + 0x55], dxt: FORMAT[perm[o + 0x54]] ?? 1, cut: SEE.get(v.getUint32(o + 0x64)) || 0, at, size }); }
  return out;
}
/** Unpacks one DXT1 or DXT5 picture to RGBA. `src` starts at the first block. */
export function unpackDxt(src, w, h, dxt) {
  const out = new Uint8Array(w * h * 4), c = new Uint8Array(16), al = new Uint8Array(8); let p = 0;
  for (let y = 0; y < h; y += 4) for (let x = 0; x < w; x += 4) {
    let bits = null, flat = 0;
    if (dxt === 3) { flat = p; p += 8; }
    if (dxt === 5) {
      const a = al[0] = src[p], b = al[1] = src[p + 1]; if (a > b) for (let i = 1; i < 7; i++) al[i + 1] = ((7 - i) * a + i * b) / 7; else { for (let i = 1; i < 5; i++) al[i + 1] = ((5 - i) * a + i * b) / 5; al[6] = 0; al[7] = 255; }
      bits = [src[p + 2] | src[p + 3] << 8 | src[p + 4] << 16, src[p + 5] | src[p + 6] << 8 | src[p + 7] << 16]; p += 8;
    }
    const a = src[p] | src[p + 1] << 8, b = src[p + 2] | src[p + 3] << 8; let q = (src[p + 4] | src[p + 5] << 8 | src[p + 6] << 16 | src[p + 7] << 24) >>> 0; p += 8;
    for (const [v, o] of [[a, 0], [b, 4]]) { c[o] = (v >> 11) * 255 / 31; c[o + 1] = (v >> 5 & 63) * 255 / 63; c[o + 2] = (v & 31) * 255 / 31; c[o + 3] = 255; }
    const four = a > b || dxt > 1; for (let k = 0; k < 3; k++) { c[8 + k] = four ? (2 * c[k] + c[4 + k]) / 3 : (c[k] + c[4 + k]) / 2; c[12 + k] = four ? (c[k] + 2 * c[4 + k]) / 3 : 0; } c[11] = 255; c[15] = four ? 255 : 0;
    for (let j = 0; j < 4; j++) for (let i = 0; i < 4; i++, q >>>= 2) if (x + i < w && y + j < h) { const o = ((y + j) * w + x + i) * 4, s = (q & 3) * 4; out[o] = c[s]; out[o + 1] = c[s + 1]; out[o + 2] = c[s + 2]; out[o + 3] = dxt === 3 ? (src[flat + 2 * j + (i >> 1)] >> 4 * (i & 1) & 15) * 17 : bits ? al[bits[j >> 1] >> 3 * (4 * (j & 1) + i) & 7] : c[s + 3]; }
  }
  return out;
}
