// A ModSpot of one's own, as the eight files the game loads. Everything of the game comes from the player's own files; nothing here needs
// more than arrays of bytes, so it runs in the editor's page on every system.
import { hash, hashU, records, view as V, toHalf } from '../pack.js';
import { read, save, ids, copyProp, ID as TRK } from '../track.js';
import { checkTree, searchTree } from './solid.js';
import { problem } from './needs.js';

const TS = 'WORLD/TRACKSTUDIO/', T99 = TS + 'THEME99/';
export const FILES = { track: 'ROM/TRACK/0000014A_T99_MODSPOT.TRK', chunks: T99 + 'CHUNKS.BIN', physics: T99 + 'PHYSICS.BIN', scenes: T99 + 'SCENECHUNKS.BIN', models: T99 + 'THEME99MODELPACKSTREAMING.BIN', modelsIdx: T99 + 'THEME99MODELPACKSTREAMING.IDX', pictures: T99 + 'THEME99TEXTUREPACK.PERM.BIN', picturesIdx: T99 + 'THEME99TEXTUREPACK.PERM.IDX' };
export const themePack = t => `${TS}THEME${String(t).padStart(2, '0')}/THEME${String(t).padStart(2, '0')}`;

const id = hashU, hex = x => (x >>> 0).toString(16);
const CRC = [...Array(256)].map((_, i) => { let c = i << 24 >>> 0; for (let k = 0; k < 8; k++) c = (c & 0x80000000 ? c << 1 ^ 0x4c11db7 : c << 1) >>> 0; return c; });
const zeros = (c, n) => { for (; n > 0; n--) c = (c << 8 ^ CRC[c >>> 24]) >>> 0; return c >>> 0; }, key = (u, n, c) => (zeros(u, n) ^ c) >>> 0;
const NODE = 0x5b9bf81e, OBJECT = 0x9b17fede, SHAPE = 0x6dfc7c08, TAGS = 0x0c41460b, MATERIAL = 0xf5f8516f, BUFFER = 0x7a971479, MODEL = 0x6df963b3, PIXELS = 0x5e73cdd7, PICTURE = 0xcdbfa090;
const COLOUR = 0xdce06689;
const rec = b => [...records(b)];
export const join = l => { let n = 0; for (const b of l) n += b.length; const o = new Uint8Array(n); n = 0; for (const b of l) { o.set(b, n); n += b.length; } return o; };
const wrap = (t, d) => { if (d.length % 4) throw new Error('A record of ' + d.length + ' bytes.'); const o = new Uint8Array(16 + d.length), v = V(o); v.setUint32(0, t); v.setUint32(4, d.length); v.setUint32(8, d.length); o.set(d, 16); return o; };
const text = (d, o, n, s) => { d.fill(0, o, o + n); for (let i = 0; i < Math.min(n - 1, s.length); i++) d[o + i] = s.charCodeAt(i); };
const textAt = (d, o) => { let s = ''; for (; d[o] > 31 && d[o] < 127; o++) s += String.fromCharCode(d[o]); return s; }, nameOf = d => textAt(d, 0x1c);
const swap = (d, a, b) => { const v = V(d); for (let o = 0; o + 4 <= d.length; o += 4) if (v.getUint32(o) === a) v.setUint32(o, b); };
const rowsOf = d => { const v = V(d); return [...Array(v.getUint32(0x54))].map((_, i) => [0, 1, 2, 3, 4].map(k => v.getUint32(0x58 + 20 * i + 4 * k))); };
const packIndex = (d, rows) => {
  rows.sort((a, b) => a[0] - b[0]); const o = new Uint8Array(0x58 + 20 * rows.length), v = V(o); o.set(d.subarray(0, 0x58)); v.setUint32(0x54, rows.length); v.setUint32(4, o.length - 16); v.setUint32(8, o.length - 16);
  rows.forEach((r, i) => r.forEach((x, k) => v.setUint32(0x58 + 20 * i + 4 * k, x))); for (let i = 1; i < rows.length; i++) if (rows[i][0] === rows[i - 1][0]) throw new Error('The id ' + hex(rows[i][0]) + ' is there twice.'); return o;
};
const words = l => { const d = new Uint8Array(4 * l.length), v = V(d); l.forEach((x, i) => v.setUint32(4 * i, x)); return d; };
const F = new DataView(new ArrayBuffer(4)), floatBits = x => { F.setFloat32(0, x); return F.getUint32(0); };
/** A direction in one word: 11, 11 and 10 bits. */
const direction = (x, y, z) => { const q = (a, m) => Math.max(-m, Math.min(m, Math.round(a * m))); return ((q(x, 1023) & 0x7ff) | (q(y, 1023) & 0x7ff) << 11 | (q(z, 511) & 0x3ff) << 22) >>> 0; };
const slots = d => { const v = V(d), l = []; for (let o = 0x60; o + 32 <= d.length; o += 32) if ([0x8b43fabf, 0x3bc715e0].includes(v.getUint32(o + 28))) l.push([v.getUint32(o), v.getUint32(o + 24), o]); return l; };

/**
 * files: what of the game is needed, by the names in FILES, and the packs of other themes that a picture or a model comes from.
 * hub: { track, meshes, solids, ground: { MS_GROUND_BG: [...], ... }, whole: [{ model, theme, at, axes }], grass... } (see export.js)
 * Returns { files: Map(name -> bytes), pictures: [where each added picture came from], notes: [...] }.
 */
export function packHub(files, hub, { nextId = null, wall = null, tile = 48, dim: DIM = .68, note = () => { } } = {}) {
  const need = n => { const b = files.get(n); if (!b) throw new Error('The game file ' + n + ' is missing.'); return b; }, out = new Map(), from = [];
  const mats = new Map(), bufs = new Map(), mods = new Map(); for (const r of rec(need(FILES.models))) (r.id === MATERIAL ? mats : r.id === BUFFER ? bufs : mods).set(V(r.data).getUint32(12), r.data);
  const named = n => { for (const d of mats.values()) if (nameOf(d) === n) return d; throw new Error('The material ' + n + ' is missing.'); };
  const trk = read(hub.track), GROUND = id('MS_Ground'), ground = trk.props.find(p => p.type >>> 0 === id('MS_Ground_CHUNK')); if (!ground) throw new Error('The ground of the ModSpot is missing.'); const lacks = problem(trk.props.map(p => p.type)); if (lacks) throw new Error(lacks); const O = ground.pos;

  // ---- models ----
  const like = mods.get(id('RC_Dock')), LM = 0xd0, AT = [0x2c, 0x3c, 0x4c, 0x5c], heads = AT.map(o => bufs.get(V(like).getUint32(LM + o))), KEYS = [[12, 0xaae88782], [36, 0xb91cd905], [36, 0xbdddc4b2], [36, 0xb09ee26b]];
  function model(name, meshes, tag) {
    const u = id(name), nv = meshes.reduce((n, m) => n + m.pos.length / 3, 0), ni = meshes.reduce((n, m) => n + m.index.length, 0); if (nv > 65535) throw new Error(name + ' has too many points: ' + nv);
    const B = [2 * ni, 8 * nv, 6 * nv, 12 * nv].map((s, i) => { const d = new Uint8Array(0xc0 + (s + 15 & ~15)); d.set(heads[i].subarray(0, 0xc0)); const v = V(d); v.setUint32(12, key(u, ...KEYS[i])); text(d, 0x1c, 36, name + (i ? '.VertexBuffer.VertexDecl.Kart' : '.IndexBuffer')); v.setUint32(0x44, s); v.setUint32(0x50, i ? nv : ni); return d; }), [I, A, Q, C] = B.map(V);
    const d = new Uint8Array((0xc0 + 4 * meshes.length + 15 & ~15) + 0x90 * meshes.length), v = V(d), first = d.length - 0x90 * meshes.length; d.set(like.subarray(0, 0xc0)); v.setUint32(12, u); text(d, 0x1c, 36, name); v.setUint32(0x80, meshes.length); let vo = 0, io = 0; const lo = [1e9, 1e9, 1e9], hi = [-1e9, -1e9, -1e9];
    meshes.forEach((m, k) => {
      const a = first + 0x90 * k, n = m.pos.length / 3; v.setUint32(0xc0 + 4 * k, a - 0xc0 - 4 * k); d.set(like.subarray(LM, LM + 0x90), a); v.setUint32(a + 12, m.mat); B.forEach((b, i) => v.setUint32(a + AT[i], V(b).getUint32(12))); v.setUint32(a + 0x74, io); v.setUint32(a + 0x78, m.index.length / 3); v.setUint16(a + 0x7c, 0xffff); v.setUint16(a + 0x7e, k);
      for (const i of m.index) I.setUint16(0xc0 + 2 * io++, vo + i);
      for (let i = 0; i < n; i++, vo++) {
        for (let q = 0; q < 3; q++) { const x = m.pos[3 * i + q]; lo[q] = Math.min(lo[q], x); hi[q] = Math.max(hi[q], x); Q.setUint16(0xc0 + 6 * vo + 2 * q, toHalf(x)); }
        const N = [0, 1, 2].map(q => m.normal[3 * i + q]), l = Math.hypot(...N) || 1, t = m.tangent ? [0, 1, 2].map(q => m.tangent[3 * i + q]) : Math.abs(N[2] / l) > .9 ? [1, 0, 0] : [-N[1], N[0], 0], tl = Math.hypot(...t) || 1;
        A.setUint32(0xc0 + 8 * vo, direction(N[0] / l, N[1] / l, N[2] / l)); A.setUint32(0xc4 + 8 * vo, direction(t[0] / tl, t[1] / tl, t[2] / tl));
        for (let q = 0; q < 2; q++) { C.setUint16(0xc0 + 12 * vo + 2 * q, toHalf(m.uv[2 * i + q])); C.setUint16(0xc4 + 12 * vo + 2 * q, toHalf(m.uv1 ? m.uv1[2 * i + q] : .5)); } for (let q = 0; q < 4; q++) C.setUint8(0xc8 + 12 * vo + q, m.color ? m.color[4 * i + q] : 255);
      }
    });
    for (let q = 0; q < 3; q++) { v.setFloat32(0x40 + 4 * q, lo[q]); v.setFloat32(0x50 + 4 * q, hi[q]); } v.setUint32(0x4c, ni / 3); keepPoints(u, nv, B);
    return { name, u, lo, hi, tris: ni / 3, data: [...B.map(b => wrap(BUFFER, b)), wrap(MODEL, d)], mats: meshes.map(m => m.mat), shape: tag?.shape || 0, solid: !!tag?.solid };
  }
  /** A piece of the ModSpot that was cut: every point the original has too keeps the original's own bytes. */
  function keepPoints(u, nv, B) {
    const was = mods.get(u); if (!was) return; const w = V(was), seen = new Map(), at = (d, o) => d[o] * 2 ** 40 + (d[o + 1] << 24 >>> 0) * 256 + ((d[o + 2] << 24 | d[o + 3] << 16 | d[o + 4] << 8 | d[o + 5]) >>> 0);
    for (let k = 0; k < w.getUint32(0x80); k++) { const q = 0xc0 + 4 * k + w.getUint32(0xc0 + 4 * k), [, a8, p6, c12] = AT.map(o => bufs.get(w.getUint32(q + o))); if (!a8 || !p6 || !c12) continue; for (let i = 0, n = V(p6).getUint32(0x50); i < n; i++) { const g = at(p6, 0xc0 + 6 * i); (seen.get(g) || seen.set(g, []).get(g)).push({ a: a8.subarray(0xc0 + 8 * i, 0xc8 + 8 * i), c: c12.subarray(0xc0 + 12 * i, 0xcc + 12 * i) }); } }
    const un = d => { const x = V(d).getUint32(0), s = (v, b) => (v << 32 - b >> 32 - b) / ((1 << b - 1) - 1); return [s(x & 0x7ff, 11), s(x >>> 11 & 0x7ff, 11), s(x >>> 22, 10)]; };
    for (let i = 0; i < nv; i++) {
      const l = seen.get(at(B[2], 0xc0 + 6 * i)); if (!l) continue; const a = B[1].subarray(0xc0 + 8 * i, 0xc8 + 8 * i), c = B[3].subarray(0xc0 + 12 * i, 0xcc + 12 * i), n = un(a);
      const cost = e => { let d = 0; for (let q = 0; q < 8; q += 2) d += Math.abs(V(e.c).getUint16(q) - V(c).getUint16(q)); const m = un(e.a); return d + 2000 * (Math.abs(m[0] - n[0]) + Math.abs(m[1] - n[1]) + Math.abs(m[2] - n[2])); }, e = l.reduce((p, q) => cost(q) < cost(p) ? q : p); if (cost(e) > 60) continue; a.set(e.a); c.set(e.c);
    }
  }

  // ---- materials: a wall of the ModSpot's harbour building with another picture ----
  const newMats = new Map(), wanted = new Set(), PLAIN = named('ARC_BUILDINGMARINA01G.ARC_BuildingM'), LEAF = [...mats.values()].find(d => /^TREECOCONUTLEAVES/.test(nameOf(d))), FLAT = id('PARK_FLATNORMAL'), WHITE = id('PARK_WHITE'), GREY = id('PARK_GREY'), BLACK = id('PARK_BLACK'), WATER = id('PARK_WATER'), GOLD = id('PARK_GOLD');
  const OTHER = { [0xecadc789]: FLAT, [0x5b6955ea]: GREY, [0xc52c555f]: BLACK, [0xae326ea0]: 0x4b9a7b87, [0xcb460ec7]: 0x4b9a7b87 };
  function material(tex, leaf) { const name = 'PARKMAT_' + hex(tex) + (leaf ? '_L' : ''), u = id(name); if (newMats.has(u)) return u; const d = (leaf ? LEAF : PLAIN).slice(), v = V(d); v.setUint32(12, u); text(d, 0x1c, 36, name); for (const [s, , o] of slots(d)) { const t = s === COLOUR ? tex : OTHER[s]; if (t !== undefined) v.setUint32(o + 24, t); } newMats.set(u, d); wanted.add(tex >>> 0); return u; }

  // ---- what is drawn, in tiles ----
  const tiles = new Map(), Q32 = v => Math.round(v * 32) / 32;
  for (const m of hub.meshes) {
    const mat = material((m.tex.find(t => t[0] === COLOUR) || m.tex[0])[1], m.leaf), low = m.flat ? 'g' : 'o', P0 = Float32Array.from(m.pos, (v, i) => Q32(v - O[i % 3]));
    for (let i = 0; i + 2 < m.index.length; i += 3) {
      const t = [m.index[i], m.index[i + 1], m.index[i + 2]], mid = q => (P0[3 * t[0] + q] + P0[3 * t[1] + q] + P0[3 * t[2] + q]) / 3, k = Math.floor(mid(0) / tile) + ',' + Math.floor(mid(1) / tile) + ',' + low; let a = tiles.get(k); if (!a) tiles.set(k, a = new Map());
      let e = a.get(mat); if (!e) a.set(mat, e = { mat, pos: [], normal: [], uv: [], uv1: [], face: [], color: [], index: [], seen: new Map() }); let q = e.seen.get(m); if (!q) e.seen.set(m, q = { map: new Map(), off: [Math.floor(m.uv[2 * t[0]]), Math.floor(m.uv[2 * t[0] + 1])] });
      const e1 = [0, 1, 2].map(c => P0[3 * t[1] + c] - P0[3 * t[0] + c]), e2 = [0, 1, 2].map(c => P0[3 * t[2] + c] - P0[3 * t[0] + c]), n = [e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]], ax = [0, 1, 2].sort((a, b) => Math.abs(n[b]) - Math.abs(n[a]))[0], face = 2 * ax + (n[ax] < 0 ? 0 : 1);
      for (const j of t) { const g = 6 * j + face; let w = q.map.get(g); if (w === undefined) { w = e.pos.length / 3; q.map.set(g, w); for (let c = 0; c < 3; c++) { e.pos.push(P0[3 * j + c]); e.normal.push(m.normal[3 * j + c]); } e.uv.push(m.uv[2 * j] - q.off[0], m.uv[2 * j + 1] - q.off[1]); e.uv1.push(0, 0); e.face.push(face); if (m.link) for (let c = 0; c < 4; c++) e.color.push(m.color[4 * j + c]); else e.color.push(255, 255, 255, 255); } e.index.push(w); }
    }
  }
  /** The second texture place is where the game bakes a piece's shadow: one picture, 0 to 1, cut off at its edges. Ground: seen from above (a side takes the shadow at its foot, an underside a corner nobody paints). Things: the six sides of a box. */
  const shadowPlace = (part, flat) => {
    const lo = [1e9, 1e9, 1e9], hi = [-1e9, -1e9, -1e9]; for (const e of part) for (let i = 0; i < e.pos.length; i++) { lo[i % 3] = Math.min(lo[i % 3], e.pos[i]); hi[i % 3] = Math.max(hi[i % 3], e.pos[i]); } const size = [0, 1, 2].map(c => Math.max(.01, hi[c] - lo[c])), big = Math.max(size[0], size[1]), E = 3 / 256;
    for (const e of part) for (let i = 0; i < e.face.length; i++) { const f = e.face[i], p = [0, 1, 2].map(c => e.pos[3 * i + c] - lo[c]); if (flat) { if (f === 4) { e.uv1[2 * i] = e.uv1[2 * i + 1] = .998; continue; } e.uv1[2 * i] = E + p[0] / big * (1 - 3 * E); e.uv1[2 * i + 1] = E + p[1] / big * (1 - 3 * E); continue; } const ax = f >> 1, a = (ax + 1) % 3, b = (ax + 2) % 3; e.uv1[2 * i] = (f % 3 + .03 + .94 * p[a] / size[a]) / 3; e.uv1[2 * i + 1] = ((f / 3 | 0) + .03 + .94 * p[b] / size[b]) / 2; }
  };
  const seen = [], solids = [];
  for (const [k, a] of [...tiles].sort()) {
    const [x, y] = k.split(',').map(Number), low = k.slice(-1), C = [(x + .5) * tile, (y + .5) * tile, Math.round([...a.values()][0].pos[2])]; let part = [], n = 0, c = 0;
    const flush = () => { if (!part.length) return; shadowPlace(part, low === 'g'); const g = model('TP_' + low.toUpperCase() + '_' + (x + 20) + '_' + (y + 20) + '_' + c++, part); g.at = C; g.low = low === 'g'; seen.push(g); part = []; n = 0; };
    for (const e of [...a.values()].sort((p, q) => q.index.length - p.index.length)) { const nn = e.pos.length / 3; if (nn > 65000) throw new Error('Too much detail in one place of the map (' + C.slice(0, 2).join(', ') + ').'); if (n + nn > 65000 || part.length === 8) flush(); for (let i = 0; i < e.pos.length; i++) e.pos[i] -= C[i % 3]; part.push(e); n += nn; } flush();
  }

  // ---- whole models of another theme, which cannot be listed in the ModSpot ----
  const whole = new Map(), packs = new Map();
  const themeOf = t => { let q = packs.get(t); if (q) return q; const F7 = themePack(t), perm = need(F7 + 'TEXTUREPACK.PERM.BIN'), pv = V(perm), heads = new Map(), pixels = new Map(); q = { parts: new Map(rec(need(F7 + 'MODELPACKSTREAMING.BIN')).map(r => [r.id + ':' + V(r.data).getUint32(12), r.data])), perm, pv, heads, pixels }; for (const r of rowsOf(need(F7 + 'TEXTUREPACK.PERM.IDX'))) { const n = pv.getUint32(r[3]); if (n === PICTURE) heads.set(pv.getUint32(r[3] + 0x1c), r[3]); else if (n === PIXELS) pixels.set(pv.getUint32(r[3] + 0x8c), r[3]); } packs.set(t, q); return q; };
  for (const a of hub.whole || []) {
    const { parts, perm, pv, heads, pixels } = themeOf(a.theme), u = id(a.model), m = parts.get(MODEL + ':' + u), v = V(m), l = [], had = new Set(), ms = [];
    for (let k = 0; k < v.getUint32(0x80); k++) {
      const q = 0xc0 + 4 * k + v.getUint32(0xc0 + 4 * k); for (const o of AT) { const b = v.getUint32(q + o); if (!had.has(b)) { had.add(b); l.push(wrap(BUFFER, parts.get(BUFFER + ':' + b))); } } const mt = v.getUint32(q + 12), md = parts.get(MATERIAL + ':' + mt); ms.push(mt); newMats.set(mt, md);
      for (const [, t] of slots(md)) if (heads.has(t)) { const h = heads.get(t), p = pixels.get(pv.getUint32(h + 0x74)); whole.set(t, { name: textAt(perm, h + 0x2c), w: pv.getUint16(h + 0x5c), h: pv.getUint16(h + 0x5e), mips: perm[h + 0x60], dxt: perm[h + 0x54], data: perm.subarray(p + 0x100, p + 0x100 + pv.getUint32(h + 0x7c)) }); }
    }
    l.push(wrap(MODEL, m)); seen.push({ name: a.model.toUpperCase().slice(0, 30), u, lo: [0, 1, 2].map(q => v.getFloat32(0x40 + 4 * q)), hi: [0, 1, 2].map(q => v.getFloat32(0x50 + 4 * q)), tris: v.getUint32(0x4c), data: l, mats: ms, shape: 0, solid: false, low: false, at: a.at.map((x, i) => x - O[i]), ax: a.axes });
  }

  // ---- what is solid ----
  const physics = rec(need(FILES.physics)), pTags = physics.findIndex(r => r.id === TAGS), shapes = physics.filter(r => r.id === SHAPE), DRIVE = shapes.find(r => nameOf(r.data) === 'PROP_MS_Ramp_CL').data, WALL = wall || shapes.find(r => nameOf(r.data) === 'PROP_PlanterBed03_CL').data, wallMat = V(mods.get(id('MS_Ground_CL'))).getUint32(LM + 12);
  const tiny = () => ({ mat: wallMat, pos: [0, 0, 0, .02, 0, 0, 0, .02, 0], normal: [0, 0, 1, 0, 0, 1, 0, 0, 1], uv: [0, 0, 0, 0, 0, 0], index: [0, 1, 2] });
  const box = (g, v) => { for (let q = 0; q < 3; q++) { v.setFloat32(0x40 + 4 * q, g.lo[q]); v.setFloat32(0x50 + 4 * q, g.hi[q]); } };
  for (const r of hub.solids) {
    const c = [0, 1, 2].map(k => { let a = 1e9, b = -1e9; for (let i = k; i < r.pos.length; i += 3) { a = Math.min(a, r.pos[i]); b = Math.max(b, r.pos[i]); } return (a + b) / 2; }), pos = Array.from(r.pos, (v, i) => v - c[i % 3]), ix = r.index, nt = ix.length / 3, nv = pos.length / 3, lo = [1e9, 1e9, 1e9], hi = [-1e9, -1e9, -1e9]; pos.forEach((v, i) => { lo[i % 3] = Math.min(lo[i % 3], v); hi[i % 3] = Math.max(hi[i % 3], v); });
    const tree = searchTree(nt, lo, hi, r.name), name = 'TPC' + solids.length + '_' + r.name.replace(/[^A-Za-z0-9]/g, '').slice(-14) + '_CL', u = id(name), x = 0x174 + 2 * ix.length + 15 & ~15, tr = x + 12 * nv + 15 & ~15, d = new Uint8Array(tr + tree.length), v = V(d);
    d.set((r.drive ? DRIVE : WALL).subarray(0, 0x174)); v.setUint32(12, u); v.setUint32(0x40, u); text(d, 0x1c, 36, name); v.setUint32(0x48, nv); v.setUint32(0x4c, ix.length); v.setUint32(0x50, 1); v.setUint32(0x54, nt); v.setUint32(0x11c, tree.length);
    ix.forEach((k, i) => v.setUint16(0x174 + 2 * i, k)); pos.forEach((p, i) => v.setFloat32(x + 4 * i, p)); d.set(tree, tr); const bad = checkTree(tree, nt); if (bad) throw new Error('The solid piece ' + r.name + ' is broken: ' + bad);
    const g = model(name, [tiny()], { shape: u, solid: true }); for (let q = 0; q < 3; q++) { g.lo[q] = Math.min(g.lo[q], lo[q]); g.hi[q] = Math.max(g.hi[q], hi[q]); } box(g, V(g.data[4].subarray(16))); Object.assign(g, { at: c.map((v, k) => v - O[k]), ax: [[1, 0, 0], [0, 1, 0], [0, 0, 1]], record: wrap(SHAPE, d) }); solids.push(g);
  }
  // pieces of the ModSpot's own ground that were cut (an emptied one keeps its place, with a triangle of no size)
  const cut = Object.entries(hub.ground || {}).map(([n, l]) => { for (const m of l) if (!mats.has(m.mat)) throw new Error('The material ' + hex(m.mat) + ' of ' + n + ' is missing.'); return model(n, l.map(m => m.index.length ? m : { ...m, index: new Uint32Array(3) })); });

  // ---- scenes: one prop for each quarter ----
  const scn = rec(need(FILES.scenes)), node = (n, size) => (scn.find(r => nameOf(r.data) === n && r.data.length === size) || scn.find(r => nameOf(r.data) === n)).data, rootN = scn.find(r => r.id === NODE && nameOf(r.data) === 'MS_Ground').data, rootT = node('MS_Ground.TransformNode'), rootS = node('MS_Ground.SceneModel'), kidT = node('MS_Ground.RC_Dock.TransformNode'), kidS = node('MS_Ground.RC_Dock.SceneModel'), object = scn.find(r => r.id === OBJECT && nameOf(r.data) === 'MS_Ground').data, DOCK = id('RC_Dock');
  const all = [...seen, ...solids], scenes = [], roots = [], quarter = g => { const s = q => g.solid ? (g.ax[0][q] * (g.lo[0] + g.hi[0]) + g.ax[1][q] * (g.lo[1] + g.hi[1])) / 2 : 0; return (g.at[0] + s(0) > -10 ? 1 : 0) + (g.at[1] + s(1) < -290 ? 2 : 0); };
  for (let q = 0; q < 4; q++) {
    const mine = all.filter(g => quarter(g) === q), name = 'TP_Group' + 'ABCD'[q], u = id(name), nodes = [], R = model(name, [tiny()], { solid: true }); R.lo = [1e9, 1e9, 1e9]; R.hi = [-1e9, -1e9, -1e9];
    for (const g of mine) for (let c = 0; c < 8; c++) { const p = [c & 1 ? g.hi[0] : g.lo[0], c & 2 ? g.hi[1] : g.lo[1], c & 4 ? g.hi[2] : g.lo[2]]; for (let i = 0; i < 3; i++) { const w = g.ax ? g.at[i] + p[0] * g.ax[0][i] + p[1] * g.ax[1][i] + p[2] * g.ax[2][i] : p[i] + g.at[i]; R.lo[i] = Math.min(R.lo[i], w); R.hi[i] = Math.max(R.hi[i], w); } }
    if (!mine.length) { R.lo = [0, 0, 0]; R.hi = [.02, .02, 0]; } box(R, V(R.data[4].subarray(16))); R.root = true; roots.push(R);
    const copy = (src, full) => { const d = src.slice(); text(d, 0x1c, 36, full); V(d).setUint32(12, id(full)); return d; }, far = (d, g) => ['_LOD1', '_LOD2', '_LOD3'].forEach((s, i) => V(d).setUint32(0xdc + 4 * i, id(g + s)));
    { const d = rootN.slice(); text(d, 0x1c, 36, name); swap(d, GROUND, u); nodes.push(d); } { const d = copy(rootT, name + '.TransformNode'); swap(d, GROUND, u); nodes.push(d); } { const d = copy(rootS, name + '.SceneModel'); swap(d, GROUND, u); far(d, name); nodes.push(d); }
    for (const g of mine) { const t = copy(kidT, name + '.' + g.name + '.TransformNode'), s = copy(kidS, name + '.' + g.name + '.SceneModel'); swap(t, GROUND, u); swap(t, DOCK, g.u); swap(s, GROUND, u); swap(s, DOCK, g.u); far(s, g.name); const v = V(t), a = g.ax || [[1, 0, 0], [0, 1, 0], [0, 0, 1]];[...a[0], 0, ...a[1], 0, ...a[2], 0, ...g.at, 1].forEach((x, i) => v.setFloat32(t.length - 64 + 4 * i, x)); nodes.push(t, s); }
    const o = new Uint8Array(0x58 + 16 * (nodes.length - 1) + 4), v = V(o); o.set(object.subarray(0, 0x58)); v.setUint32(12, u); text(o, 0x1c, 0x24, name); o.set(object.subarray(0x28, 0x40), 0x28); v.setUint32(0x44, nodes.length); nodes.forEach((d, i) => v.setUint32(0x58 + 16 * i, V(d).getUint32(12))); for (const d of nodes) scenes.push(wrap(NODE, d)); scenes.push(wrap(OBJECT, o));
  }
  out.set(FILES.scenes, join([need(FILES.scenes), ...scenes]));

  // ---- tables: what belongs to which model ----
  const models = [...seen, ...solids, ...roots], HEAD = 0x64;
  function table(d, add) {
    const v = V(d), n = v.getUint32(0x48), start = HEAD + 80 * n, size = v.getUint32(0x4c); let off = size; const rows = [], data = []; for (const [k, parent, m, kind, b] of add) { rows.push([k, parent, m, kind, off]); data.push(b); off += b.length; }
    const count = n + rows.length, o = new Uint8Array(HEAD + 80 * count + off), w = V(o); o.set(d.subarray(0, HEAD)); w.setUint32(0x48, count); w.setUint32(0x4c, off); while (w.getUint32(0x40) < count) w.setUint32(0x40, w.getUint32(0x40) + 128); while (w.getUint32(0x44) < off) w.setUint32(0x44, w.getUint32(0x44) + 1048);
    let at = HEAD; for (let t = 0; t < 4; t++) { o.set(d.subarray(HEAD + 20 * n * t, HEAD + 20 * n * (t + 1)), at); at += 20 * n; for (const r of rows) { const x = r.slice(); x[0] = r[[0, 3, 2, 1][t]]; x.forEach((y, k) => w.setUint32(at + 4 * k, y)); at += 20; } } o.set(d.subarray(start, start + size), at); at += size; for (const b of data) { o.set(b, at); at += b.length; } return o;
  }
  const chunks = rec(need(FILES.chunks)), ct = chunks.find(r => r.id === TAGS).data, cv = V(ct), cn = cv.getUint32(0x48), crow = [...Array(cn)].map((_, i) => [0, 1, 2, 3, 4].map(k => cv.getUint32(HEAD + 20 * i + 4 * k))), cdat = HEAD + 80 * cn, PICS = 0x9b289319;
  const picKey = (() => { const l = crow.filter(r => r[3] === PICS); for (let a = 0; a < 60; a++) for (let b = 0; b < a; b++) { const c = (l[0][0] ^ zeros(l[0][2], a) ^ zeros(l[0][2], b)) >>> 0; if (l.every(r => ((r[0] ^ zeros(r[2], a) ^ zeros(r[1], b)) >>> 0) === c)) return u => (zeros(u, a) ^ zeros(u, b) ^ c) >>> 0; } return u => id('PARKTEX_' + hex(u)); })();
  const owner = g => { const n = g.name.length + 2 + 3 & ~3, d = new Uint8Array(n + 16), v = V(d); d[0] = g.name.length; for (let i = 0; i < g.name.length; i++) d[1 + i] = g.name.charCodeAt(i); v.setUint32(n, g.u); v.setUint32(n + 4, g.shape); v.setUint32(n + 8, g.solid ? 0 : 0x02000000); v.setUint32(n + 12, g.solid ? 0x00030000 : g.low ? 0x00050000 : 0x00070000); return d; };
  const gr = crow.find(r => r[3] === 0xceedec06 && r[2] === GROUND), rootData = g => { const d = ct.slice(cdat + gr[4], cdat + gr[4] + 52); for (let i = 0; i < 9; i++) d[4 + i] = g.name.charCodeAt(i); V(d).setUint32(d[3], g.u); V(d).setUint32(d[3] + 4, 0); return d; };
  const pics = g => { const l = g.mats.flatMap(m => slots(newMats.get(m) || mats.get(m)).filter(s => s[1] !== 0xffffffff).map(s => s[1])); return words([g.u, l.length, ...[0, 1, 2].map(i => floatBits(Math.max(.1, g.hi[i] - g.lo[i]))), ...l]); };
  const tags = table(ct, models.flatMap(g => [g.root ? [key(g.u, 10, 0x5f04423e), 0xffffffff, g.u, 0xceedec06, rootData(g)] : [key(g.u, 12, 0x422a2fe2), 0xffffffff, g.u, 0x4bb67bc3, owner(g)], [picKey(g.u), g.u, g.u, PICS, pics(g)]])); out.set(FILES.chunks, join(chunks.map(r => wrap(r.id, r.id === TAGS ? tags : r.data))));
  { // the ModSpot shuts its bridge with an unseen wall, 29 m high: its two triangles become doubles of the side walls next to it
    const r = shapes.find(r => nameOf(r.data) === 'MS_Ground_CL'), d = r.data = r.data.slice(), v = V(d), nx = v.getUint32(0x4c), x = 0x174 + 2 * nx + 15 & ~15, ys = [0, 1, 2, 3, 4, 5].map(i => v.getFloat32(x + 12 * v.getUint16(0x174 + 2 * i) + 4)); if (Math.max(...ys) - Math.min(...ys) > .1) throw new Error('The wall at the bridge is not where it was.'); for (const [a, b] of [[0, 5], [1, 9]]) for (let k = 0; k < 3; k++) v.setUint16(0x174 + 6 * a + 2 * k, v.getUint16(0x174 + 6 * b + 2 * k));
    const t = table(physics[pTags].data, models.map(g => [key(g.u, 11, 0xf8273e5a), 0xffffffff, g.u, 0x30552073, words([...g.lo, ...g.hi].map(floatBits))])); out.set(FILES.physics, join([...physics.slice(0, pTags).map(r => wrap(r.id, r.data)), ...solids.map(g => g.record), wrap(TAGS, t), ...physics.slice(pTags + 1).map(r => wrap(r.id, r.data))]));
  }

  // ---- the packs with their lists ----
  {
    const b = need(FILES.models), ix = need(FILES.modelsIdx), rows = rowsOf(ix), first = rows.find(r => r[3] === 0), at0 = first[1], add = join([...newMats.values()].map(d => wrap(MATERIAL, d))); let at = b.length + add.length; const l = [b.subarray(0, at0), add, b.subarray(at0)]; for (const r of rows) if (r === first) r[1] += add.length; else r[3] += add.length;
    for (const g of [...models, ...cut]) { const s = g.data.reduce((n, d) => n + d.length, 0), old = rows.find(r => r[0] === g.u); if (old) { if (!cut.includes(g)) throw new Error('The name ' + g.name + ' is taken.'); old[1] = s; old[3] = at; } else rows.push([g.u, s, 0, at, 0]); l.push(...g.data); at += s; } out.set(FILES.models, join(l)); out.set(FILES.modelsIdx, packIndex(ix, rows));
  }
  {
    const b = need(FILES.pictures), v = V(b), ix = need(FILES.picturesIdx), rows = rowsOf(ix), heads = rows.filter(r => v.getUint32(r[3]) === PICTURE), have = new Set(heads.map(r => v.getUint32(r[3] + 0x1c))), l = [b]; let at = b.length; const plain = heads.find(r => b[r[3] + 0x54] === 1 && b[r[3] + 0x55] === 0), pixels0 = rows.find(r => v.getUint32(r[3]) === PIXELS);
    const put = (u, name, w, h, mips, data, dxt, src) => {
      const th = dxt === 1 ? plain : heads.find(r => b[r[3] + 0x54] === dxt), hd = b.slice(th[3], th[3] + 256), pd = new Uint8Array(0x100 + data.length + 127 & ~127), link = id('PARKLINK_' + hex(u)), a = V(hd), p = V(pd); hd[0x55] = 0; a.setUint32(0x1c, u); text(hd, 0x2c, 36, name); a.setUint16(0x5c, w); a.setUint16(0x5e, h); hd[0x60] = mips; a.setUint32(0x74, link); a.setUint32(0x78, 0x40); a.setUint32(0x7c, data.length); a.setUint32(0x80, 0x50); pd.set(b.subarray(pixels0[3], pixels0[3] + 0x100)); p.setUint32(4, pd.length - 16); p.setUint32(8, pd.length - 16); p.setUint32(0x8c, link); pd.set(data, 0x100);
      for (const [k, d] of [[key(u, 9, 0x6b9c2da1), pd], [key(u, 9, 0xc93e12d8), hd]]) { if (at % 128) { const f = 128 - at % 128; l.push(new Uint8Array(f)); at += f; } if (d === pd && src) from.push({ at: at + 0x100, len: data.length, ...src }); rows.push([k, d.length, 0, at, 0]); l.push(d); at += d.length; }
    };
    for (const [u, t] of whole) if (!have.has(u)) put(u, t.name, t.w, t.h, t.mips, t.data, t.dxt);
    for (const u of wanted) { if (have.has(u)) continue; const t = hub.pictures?.get(u); if (!t) throw new Error('The picture ' + hex(u) + ' is not in the game files.'); const half = t.dxt === 5; put(u, t.name, t.w, t.h, t.mips, darker(half ? opaque(t.data) : t.data, 1, DIM), 1, { raw: t.data, half, dxt: 1, G: DIM, theme: t.theme }); }
    const s = []; for (let w = 64; w >= 4; w >>= 1) for (let i = 0; i < w * w / 16; i++) s.push(0x1f, 0x84, 0x1f, 0x84, 0, 0, 0, 0); const one = c => new Uint8Array(s.map((x, i) => i % 8 > 3 ? 0 : i % 2 ? c >> 8 : c & 255)), rgb = (r, g, b) => r >> 3 << 11 | g >> 2 << 5 | b >> 3, small = (u, n, d) => put(u, n, 64, 64, 5, d, 1);
    small(FLAT, 'PARK_FLATNORMAL', new Uint8Array(s)); small(WHITE, 'PARK_WHITE', new Uint8Array(s.map((x, i) => i % 8 < 4 ? 255 : 0)));
    { const wave = (x, y, n) => { const a = 2 * Math.PI / n, v = Math.sin(a * (2 * x + y) + 1.5 * Math.sin(a * 2 * y)) + Math.sin(a * (x - 3 * y) + 1.2 * Math.sin(a * 3 * x)); return v > 1.1 ? 0 : v > .3 ? 2 : v > -.6 ? 3 : 1; }, c0 = rgb(140, 200, 225), c1 = rgb(40, 110, 160), w = []; for (let n = 64; n >= 4; n >>= 1) for (let y = 0; y < n; y += 4) for (let x = 0; x < n; x += 4) { w.push(c0 & 255, c0 >> 8, c1 & 255, c1 >> 8); for (let r = 0; r < 4; r++) { let q = 0; for (let k = 0; k < 4; k++) q |= wave(x + k, y + r, n) << 2 * k; w.push(q); } } small(WATER, 'PARK_WATER', new Uint8Array(w)); }
    small(GOLD, 'PARK_GOLD', one(rgb(225, 160, 40))); small(GREY, 'PARK_GREY', one(rgb(255, 255, 255))); small(BLACK, 'PARK_BLACK', new Uint8Array(s.length)); out.set(FILES.pictures, join(l)); out.set(FILES.picturesIdx, packIndex(ix, rows));
  }

  // ---- the track ----
  {
    const word = (size, o) => V(ground.parts.find(r => r.data.length === size).data).getUint32(o), objectId = word(212, 132), regionId = word(144, 132), next = nextId || steadyIds(trk);
    for (const R of roots) { const p = copyProp(ground, next); for (const r of p.parts) { swap(r.data, GROUND, R.u); swap(r.data, id('MS_Ground_CHUNK'), id(R.name + '_CHUNK')); swap(r.data, objectId, id(R.name + '_Prop')); swap(r.data, regionId, id(R.name + '_Region')); } p.type = id(R.name + '_CHUNK'); trk.props.push(p); } out.set(FILES.track, save(trk));
  }
  note({ models: seen.length, solids: solids.length, triangles: seen.reduce((n, g) => n + g.tris, 0), props: trk.props.length, strokes: trk.strokes.length, dabs: trk.strokes.reduce((n, s) => n + s.dabs.length, 0) });
  return { files: out, pictures: from };
}

/** New ids that are the same every time, so that the same hub always gives the same files. */
export function steadyIds(t) { const used = new Set(); for (const p of t.props) for (const r of p.parts) used.add(V(r.data).getUint32(12)); for (const s of t.strokes) used.add(s.uid); let n = 0; return () => { let u; do u = hash('hub_' + n++); while (!u || used.has(u)); used.add(u); return u; }; }

/** A DXT5 picture as DXT1, without its alpha. */
export function opaque(src) { const d = new Uint8Array(src.length / 2); for (let o = 0, q = 0; o + 16 <= src.length; o += 16, q += 8) { d.set(src.subarray(o + 8, o + 16), q); const x = d[q] | d[q + 1] << 8, y = d[q + 2] | d[q + 3] << 8; if (x < y) { d[q] = y & 255; d[q + 1] = y >> 8; d[q + 2] = x & 255; d[q + 3] = x >> 8; for (let i = 4; i < 8; i++) d[q + i] ^= 0x55; } else if (x === y) d.fill(0, q + 4, q + 8); } return d; }
/** The same picture, darker: a theme's ground is painted brighter than the ModSpot's. */
export function darker(src, dxt, G) {
  const d = src.slice(), bs = dxt === 1 ? 8 : 16, q = c => Math.min(31, Math.round((c >> 11) * G)) << 11 | Math.min(63, Math.round((c >> 5 & 63) * G)) << 5 | Math.min(31, Math.round((c & 31) * G));
  for (let o = bs - 8; o + 8 <= d.length; o += bs) { const a = d[o] | d[o + 1] << 8, b = d[o + 2] | d[o + 3] << 8, four = a > b; let x = q(a), y = q(b); if (four !== x > y || x === y && four) { if (x === y) d.fill(0, o + 4, o + 8); else if (four) { [x, y] = [y, x]; for (let i = 4; i < 8; i++) d[o + i] ^= 0x55; } else y = x; } d[o] = x & 255; d[o + 1] = x >> 8; d[o + 2] = y & 255; d[o + 3] = y >> 8; } return d;
}
