// What the game paints onto the road and the ground instead of placing a model there: boost pads, pressure pads, puddles, the start line.
// EFFECTS.BIN says for each what it is painted with, how large and how it moves; as in the game, its shape is cut out of what lies beneath it.
import { hash, view } from './pack.js';

const KIND = 0xae323146, SLOT = ['texDiffuse', 'texDiffuse2', 'texNormal', 'texBump', 'texSpecular', 'texEmission'].map(hash), PAD = hash('DECALPAD'), LONG = 35; // (LONG: the names are cut off there)
/** All of them: name of the model it belongs to, in small letters -> what it takes to paint it. Sizes in metres, from the middle. */
export function readDecals(d) {
  const v = view(d), out = new Map(), f = (o, n) => Array.from({ length: n }, (_, i) => v.getFloat32(o + 4 * i));
  for (let o = 0; o + 0xf0 <= d.length; o += 4) {
    if (v.getUint32(o) !== KIND) continue; let name = ''; for (let q = o + 4; d[q] && q < o + 4 + LONG; q++) name += String.fromCharCode(d[q]); if (!/^\w+$/.test(name) || !/_D(e(c(al?)?)?)?$/.test(name)) continue;
    const [half, depth] = f(o + 0x74, 2), [tileX, tileY, wide, deep] = f(o + 0x80, 4), flip = f(o + 0xac, 1)[0], speed = f(o + 0xb0, 2), pages = [d[o + 0xb8] || 1, d[o + 0xb9] || 1], shader = v.getUint32(o + 0xa8);
    out.set(name.toLowerCase(), { name, w: half * wide, h: half * deep, depth, tile: [tileX, tileY], speed, pages, flip, shader, frame: shader === PAD, blocks: [], textures: SLOT.map((slot, i) => ({ slot, id: v.getUint32(o + 0x58 + 4 * i) })).filter(t => t.id),
      state: { SpecControls1: f(o + 0x28, 4), FresnelControls1: f(o + 0x38, 4), ReliefControls: f(o + 0x48, 4), UVSpeedAndUVNumPages: [...speed, ...pages], Flipbook: [flip, 0, 0, 0], Time: [0, 1e19, 0, 0] } });
  }
  return out;
}
/** The one that belongs to a model, or undefined. */
export const decalOf = (all, model) => all?.get((model + '_decal').toLowerCase().slice(0, LONG));
/** Models that only say where karts touch it; the game never shows them. */
export const unseen = x => /VOLMAT/i.test(x.material);
/** What it is painted with where the game's own shader isn't used: its picture, and the frame around it if it has one. */
export const layers = q => [{ id: q.textures[0].id, k: [1 / q.pages[0], 1 / q.pages[1]], anim: q.flip ? null : [...q.speed, 1, 1] }, ...q.frame ? [{ id: q.textures[1].id, k: [1, 1], anim: null }] : []];
/** A flat one, in its own axes: the top of the picture lies where the prop's x points, which is the way a boost pad sends you. */
export function flat(q, up = 0) { return { pos: new Float32Array([-q.h, q.w, up, -q.h, -q.w, up, q.h, -q.w, up, q.h, q.w, up]), normal: new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]), uv: new Float32Array([0, q.tile[1], q.tile[0], q.tile[1], q.tile[0], 0, 0, 0]), index: new Uint32Array([0, 1, 2, 0, 2, 3]) }; }
export const scaled = (g, k) => ({ ...g, uv: g.uv.map((v, i) => v * k[i & 1]) });

/** Cuts one out of triangles. m: where it is painted (12 numbers, the editor's axes), out: { pos, normal, uv, index } to add to, in the game's axes.
    near(box, use): calls use(a, b, c) for the triangles there, each corner x, y, z and the way it faces, in the game's axes. */
export function cut(q, m, near, out) {
  const s = Math.hypot(m[0], m[4], m[8]) || 1, ax = i => [m[i] / s, -m[8 + i] / s, m[4 + i] / s], X = ax(1).map(v => -v), Y = ax(0), Z = ax(2), O = [m[3], -m[11], m[7]], w = q.w * s, h = q.h * s, d = q.depth * s, R = [0, 1, 2].map(i => Math.abs(X[i]) * w + Math.abs(Y[i]) * h + Math.abs(Z[i]) * d);
  const dot = (a, x, y, z) => a[0] * x + a[1] * y + a[2] * z, side = [[0, 1, w], [0, -1, w], [1, 1, h], [1, -1, h], [2, 1, d], [2, -1, d]], start = out.index.length;
  near([O[0] - R[0], O[1] - R[1], O[2] - R[2], O[0] + R[0], O[1] + R[1], O[2] + R[2]], (...T) => {
    if (T.reduce((v, p) => v + dot(Z, p[3], p[4], p[5]), 0) < .3) return; let l = T.map(p => { const x = p[0] - O[0], y = p[1] - O[1], z = p[2] - O[2]; return [dot(X, x, y, z), dot(Y, x, y, z), dot(Z, x, y, z), ...p]; });
    for (const [i, g, e] of side) { const n = []; for (let k = 0; k < l.length; k++) { const a = l[k], b = l[(k + 1) % l.length], u = e - g * a[i], v = e - g * b[i]; if (u >= 0) n.push(a); if (u >= 0 !== v >= 0) { const t = u / (u - v); n.push(a.map((c, j) => c + (b[j] - c) * t)); } } l = n; if (l.length < 3) return; }
    const at = out.pos.length / 3; for (const p of l) { out.pos.push(p[3], p[4], p[5]); const e = Math.hypot(p[6], p[7], p[8]) || 1; out.normal.push(p[6] / e, p[7] / e, p[8] / e); out.uv.push((p[0] / w * .5 + .5) * q.tile[0], (.5 - p[1] / h * .5) * q.tile[1]); } for (let k = 2; k < l.length; k++) out.index.push(at, at + k - 1, at + k);
  });
  return out.index.length > start;
}
/** One that hangs in the air: the game paints nothing there, here it is shown flat so that it can be found. */
export function hang(q, m, out) { const g = flat(q), at = out.pos.length / 3, r = (i, p) => m[i] * p[0] + m[i + 1] * p[1] + m[i + 2] * p[2]; for (let k = 0; k < 4; k++) { const p = g.pos.subarray(3 * k, 3 * k + 3), n = g.normal.subarray(3 * k, 3 * k + 3); out.pos.push(r(0, p) + m[3], -r(8, p) - m[11], r(4, p) + m[7]); out.normal.push(r(0, n), -r(8, n), r(4, n)); out.uv.push(g.uv[2 * k], g.uv[2 * k + 1]); } for (const i of g.index) out.index.push(at + i); }
/** The triangles of a mesh, sorted into squares of 8 m the first time it is asked, so that a few can be found fast. */
export function finder(pos, normal, index) {
  let cells = null; const C = 8, key = (i, j) => i * 100003 + j, box = [1e9, 1e9, -1e9, -1e9]; for (let i = 0; i < pos.length; i += 3) { box[0] = Math.min(box[0], pos[i]); box[1] = Math.min(box[1], pos[i + 1]); box[2] = Math.max(box[2], pos[i]); box[3] = Math.max(box[3], pos[i + 1]); }
  const corner = i => [pos[3 * i], pos[3 * i + 1], pos[3 * i + 2], normal[3 * i], normal[3 * i + 1], normal[3 * i + 2]];
  return (b, use) => {
    if (b[0] > box[2] || b[3] < box[0] || b[1] > box[3] || b[4] < box[1]) return;
    if (!cells) { cells = new Map(); for (let t = 0; t < index.length; t += 3) { const [a, c, e] = [index[t], index[t + 1], index[t + 2]], X = [pos[3 * a], pos[3 * c], pos[3 * e]], Y = [pos[3 * a + 1], pos[3 * c + 1], pos[3 * e + 1]]; for (let i = Math.floor(Math.min(...X) / C); i <= Math.floor(Math.max(...X) / C); i++) for (let j = Math.floor(Math.min(...Y) / C); j <= Math.floor(Math.max(...Y) / C); j++) { const k = key(i, j), l = cells.get(k); if (l) l.push(t); else cells.set(k, [t]); } } }
    const seen = new Set(); for (let i = Math.floor(b[0] / C); i <= Math.floor(b[3] / C); i++) for (let j = Math.floor(b[1] / C); j <= Math.floor(b[4] / C); j++) for (const t of cells.get(key(i, j)) || []) { if (seen.has(t)) continue; seen.add(t); const [p, q, r] = [index[t], index[t + 1], index[t + 2]], z = [pos[3 * p + 2], pos[3 * q + 2], pos[3 * r + 2]]; if (Math.min(...z) > b[5] || Math.max(...z) < b[2]) continue; use(corner(p), corner(q), corner(r)); }
  };
}
/** The same for the ground, a grid of heights. */
export const soil = land => (b, use) => {
  const { H, w, half, cell, n } = land.g, a = v => Math.max(0, Math.min(n - 1, Math.floor((v + half) / cell))), h = (i, j) => H[Math.max(0, Math.min(w - 1, j)) * w + Math.max(0, Math.min(w - 1, i))], p = (i, j) => [i * cell - half, j * cell - half, h(i, j), h(i - 1, j) - h(i + 1, j), h(i, j - 1) - h(i, j + 1), 2 * cell];
  for (let j = a(b[1]); j <= a(b[4]); j++) for (let i = a(b[0]); i <= a(b[3]); i++) { const [A, B, C, D] = [p(i, j), p(i + 1, j), p(i, j + 1), p(i + 1, j + 1)]; if (land.cuts.open((A[0] + D[0]) / 2, (A[1] + D[1]) / 2, (A[2] + B[2] + C[2] + D[2]) / 4)) continue; use(A, B, C); use(B, D, C); }
};