// Turns the open track into something gl.js can draw: road pieces bent along the road, props, painted ground, small pictures.
import { hashU } from './pack.js';
import { bend } from './ground.js';
import { unpackDxt } from './models.js';
import { matrix, makeGL, look } from './gl.js';
import { clamp } from './doc.js';

const COLOUR = 0xdce06689, GROUP = 6, LOAD = 6, FLASH = 0x19410f73; // (FLASH: a picture that only lights up for a moment, like cameras in the crowd)
export class Scene {
  constructor(game, gl, changed) { this.g = game; this.gl = gl; this.changed = changed; this.models = new Map(); this.tex = new Map(); this.road = []; this.busy = 0; this.queue = []; this.paintSeq = []; this.stamps = new Map(); }
  // ---- models ----
  run(fn) { return new Promise((ok, no) => { this.queue.push(() => fn().then(ok, no)); this.next(); }); }
  next() { while (this.busy < LOAD && this.queue.length) { this.busy++; this.queue.shift()().finally(() => { this.busy--; this.next(); if (!this.busy && !this.queue.length) this.changed('loaded'); }); } }
  async texture(id, pack) {
    if (!id) return null; let t = this.tex.get(id); if (!t) { t = (async () => { return this.load(this.gl, id, pack); })(); this.tex.set(id, t); } return t;
  }
  /** A game texture, or the paint of a dirt road ("colour|mask"), for one of the two views. */
  async load(gl, id, pack) {
    if (typeof id !== 'string') { const q = await this.g.texture(id, pack); return q && { t: gl.texture(q), cut: cutOf(q), name: q.name }; }
    const [a, b] = id.split('|'), c = await this.g.texture(hashU(a), pack), m = await this.g.texture(hashU(b), 'GLOBAL'); if (!c) return null; const N = 256, d = rgba(c), k = m && rgba(m), x = document.createElement('canvas'); x.width = x.height = N; const q = x.getContext('2d'), im = q.createImageData(N, N), full = /DirtRoad$/i.test(b);
    for (let j = 0; j < N; j++) for (let i = 0; i < N; i++) { const o = 4 * (j * N + i), p = 4 * ((j * c.h / N | 0) * c.w + (i * c.w / N | 0)); im.data[o] = d[p]; im.data[o + 1] = d[p + 1]; im.data[o + 2] = d[p + 2]; im.data[o + 3] = k ? k[4 * (((full ? .5 : j / N) * m.h | 0) * m.w + (i * m.w / N | 0))] : 255; }
    q.putImageData(im, 0, 0); return { t: gl.picture(x), cut: -2, name: a };
  }
  /** A model on the card, or null while it is still being read. */
  model(name, pack) {
    const k = pack + '|' + name; let m = this.models.get(k); if (m !== undefined) return m.meshes ? m : null; m = {}; this.models.set(k, m);
    m.p = this.run(async () => { const q = await this.g.model(name, pack); if (!q) { m.none = true; return m; } const list = []; for (const x of q.meshes) { if (/shadow/i.test(x.material) || /collision/i.test(x.material) && x.textures.length < 2 || !x.index.length) continue; const c = x.textures.find(t => t.slot === COLOUR), t = await this.texture(c && c.id, q.pack); if (c && !t && x.textures.some(t => t.slot === FLASH)) continue; list.push(this.gl.mesh(x, t && t.t, t ? t.cut : 0)); } m.min = q.min; m.max = q.max; m.raw = q; m.meshes = list; this.changed('model'); return m; }).catch(e => { m.none = true; console.warn(name, e); return m; });
    return null;
  }
  /** Size of a prop in its own axes, for picking and for the outline. */
  box(k) {
    if (k.box) return k.box; const b = [1e9, 1e9, 1e9, -1e9, -1e9, -1e9]; let all = true;
    for (const q of k.pieces) { const m = this.model(q.model, this.packFor(k, q)); if (!m) { all = this.models.get(this.packFor(k, q) + '|' + q.model)?.none && all; continue; } const p = q.pos || [0, 0, 0], s = q.size || 1, r = q.turn ? Math.max(...[0, 1].map(i => Math.max(Math.abs(m.min[i]), Math.abs(m.max[i])))) * s : 0; for (let i = 0; i < 3; i++) { b[i] = Math.min(b[i], p[i] + (r && i < 2 ? -r : m.min[i] * s)); b[3 + i] = Math.max(b[3 + i], p[i] + (r && i < 2 ? r : m.max[i] * s)); } }
    if (b[0] > b[3]) return [-2, -2, 0, 2, 2, 4]; if (all) k.box = b; return b;
  }
  packFor(k, q) { return q.theme !== undefined && q.theme !== k.theme ? this.g.packOf(q.theme) || k.pack : k.pack; }
  // ---- props ----
  props(name, list, y, o = {}) {
    const by = new Map(); for (const p of list) { const k = p.kind || this.g.kind(p.type); if (k) (by.get(k) || by.set(k, []).get(k)).push(p); } const seen = new Set();
    for (const [k, l] of by) k.pieces.forEach((q, i) => { const key = name + k.id + '_' + i; seen.add(key); const m = this.model(q.model, this.packFor(k, q)); if (!m) return this.gl.put(key, [], null); const a = new Float32Array(12 * l.length); l.forEach((p, j) => matrix(a, 12 * j, p, y ? y(p) : p.y, k.group ? q : null)); this.gl.put(key, m.meshes, a, /TriggerVolume/.test(k.part.name) ? { ...o, ghost: true, al: .3, shadow: false } : o); }); // (invisible regions are see-through here)
    for (const k of this.gl.sets.keys()) if (k.startsWith(name) && !seen.has(k)) this.gl.put(k, [], null);
  }
  // ---- road ----
  /** Only the stretches that changed are bent again. */
  async bends(D, g, pieces) {
    const n = g.segs, groups = Math.ceil(n / GROUP), run = this.roadRun = (this.roadRun || 0) + 1, need = new Set(); let wait = [];
    for (let i = 0; i < n; i++) for (const q of pieces[i] || []) { const p = this.g.pieces.byId.get(q.part); if (p) need.add(p); }
    for (const p of need) { const a = this.g.byId.get(p.id).a, pack = this.g.packOf(p.theme) || 'GLOBAL'; p.pack = pack; p.model = a.Model; if (!p.src) wait.push(this.g.roadModel(this.g.byId.get(p.id), pack).then(m => { p.src = m; })); }
    if (wait.length) { await Promise.all(wait); if (run !== this.roadRun) return; }
    for (let k = 0; k < Math.max(groups, this.road.length); k++) {
      const key = []; if (k < groups) for (let i = k * GROUP; i < Math.min(n, (k + 1) * GROUP); i++) { key.push((pieces[i] || []).map(q => q.part + ':' + (q.flags & 1)).join()); for (let l = 0; l < 5; l++) key.push(g.lanes[l][i], g.lanes[l][i + 1], g.tangents[l][i], g.tangents[l][i + 1]); } const s = key.join(';'), old = this.road[k];
      if (old && old.key === s) continue; if (k >= groups) { this.gl.put('road' + k, [], null); if (old) old.meshes.forEach(m => this.gl.drop(m)); this.road[k] = null; continue; }
      const by = new Map(); for (let i = k * GROUP; i < Math.min(n, (k + 1) * GROUP); i++) for (const q of pieces[i] || []) { const p = this.g.pieces.byId.get(q.part); if (!p || !p.src) continue; for (const m of p.src.meshes) { const c = m.textures.find(t => t.slot === COLOUR), id = c ? c.id : 0, soft = /_trans/i.test(m.material), key = soft + '|' + id; if (/shadow/i.test(m.material)) continue; (by.get(key) || by.set(key, { id, soft, pack: p.src.pack || p.pack, list: [] }).get(key)).list.push([m, i, !!(q.flags & 1)]); } }
      const meshes = []; for (const b of by.values()) { let nv = 0, ni = 0; for (const [m] of b.list) { nv += m.pos.length / 3; ni += m.index.length; } const P = new Float32Array(nv * 3), N = new Float32Array(nv * 3), U = new Float32Array(nv * 2), C = new Uint8Array(nv * 4), I = new Uint32Array(ni); let v = 0, w = 0;
        for (const [m, i, mir] of b.list) { const c = m.pos.length / 3; bend(m.pos, g.lanes, g.tangents, i, P.subarray(3 * v), mir); const e = new Float32Array(m.pos.length); for (let j = 0; j < e.length; j++) e[j] = m.pos[j] + m.normal[j] * .3; bend(e, g.lanes, g.tangents, i, e, mir); for (let j = 0; j < c; j++) { const o = 3 * (v + j), x = e[3 * j] - P[o], y = e[3 * j + 1] - P[o + 1], z = e[3 * j + 2] - P[o + 2], l = Math.hypot(x, y, z) || 1; N[o] = x / l; N[o + 1] = y / l; N[o + 2] = z / l; } U.set(m.uv, 2 * v); C.set(m.color, 4 * v); for (let j = 0; j < m.index.length; j++) I[w + j] = m.index[j] + v; v += c; w += m.index.length; }
        const t = await this.texture(b.id, b.pack); if (run !== this.roadRun) { meshes.forEach(m => this.gl.drop(m)); return; } meshes.push(this.gl.mesh({ pos: P, normal: N, uv: U, color: C, index: I }, t && t.t, b.soft ? -2 : t ? t.cut : 0)); }
      this.road[k] = { key: s, meshes }; this.gl.still('road' + k, meshes, { lift: this.lift ?? .14, dim: .74 }); if (old) old.meshes.forEach(m => this.gl.drop(m));
    }
    this.changed('road');
  }
  // ---- sky and ground of a theme ----
  async theme(t, size = 1024) {
    const scale = size / 1024; if (this.pano?.length && this.themeNow === t && this.panoScale !== scale) this.gl.still('pano', this.pano, { shadow: false, cull: true, dim: .5, scale }); this.panoScale = scale;
    if (this.themeNow === t) return; this.themeNow = t; this.pano = null; const pack = this.g.packOf(t), id = n => hashU(n), first = async l => { for (const n of l) { const x = await this.texture(id(n), pack); if (x) return x; } return null; };
    this.gl.put('pano', [], null); const m = await this.g.model('PanoramaTheme' + t, pack).catch(() => null) || await this.g.model('PANORAMATHEME' + t, pack).catch(() => null), l = []; if (m) for (const x of m.meshes) { const c = x.textures.find(q => q.slot === COLOUR), q = await this.texture(c && c.id, m.pack); l.push(this.gl.mesh(x, q && q.t, q ? q.cut : 0)); }
    const base = await this.g.texture(id('TRN_ColB_T' + t + '_Default'), pack), cliff = await first([`TRN_Cliffs_Thm_${t}_D`, `TRN_CLIFFS_THM${t}_D`]), detail = await this.g.texture(id(`TRN_THEME${t}_DETAILMAP`), pack);
    if (this.themeNow !== t) return; this.pano = l; if (l.length) this.gl.still('pano', l, { shadow: false, cull: true, dim: .5, scale: this.panoScale }); this.look = { base: base ? average(base) : null, cliff: cliff && cliff.t, detail: detail && this.gl.texture(detail) }; this.changed('theme');
  }
  // ---- painting ----
  async stamp(id) {
    let s = this.stamps.get(id); if (s) return s.c ? s : s.p; s = {}; this.stamps.set(id, s);
    s.p = (async () => { const p = this.g.brushes.parts.get(id), n = p && p.a.DiffuseTexture; if (!n) return s.c = false, s; const pack = this.g.packOf(Math.floor(p.a.Theme ?? 0)) || 'GLOBAL', t = await this.g.texture(hashU(n), pack), m = await this.g.texture(hashU(p.a.MaskTexture || ''), 'GLOBAL'); if (!t) return s; const d = rgba(t); const c = document.createElement('canvas'), z = 64; c.width = c.height = z; const x = c.getContext('2d'), im = x.createImageData(z, z), k = m && rgba(m);
      for (let j = 0; j < z; j++) for (let i = 0; i < z; i++) { const o = 4 * (j * z + i), a = 4 * ((j * t.h / z | 0) * t.w + (i * t.w / z | 0)); for (let q = 0; q < 3; q++) im.data[o + q] = d[a + q]; const r = Math.hypot(i / z - .5, j / z - .5) * 2; let w = clamp((1 - r) * 3, 0, 1); if (t.dxt === 5) w = Math.min(w * 1.5, d[a + 3] / 255); else if (k) w = Math.min(w, k[4 * ((j * m.h / z | 0) * m.w + (i * m.w / z | 0))] / 255 + .2); im.data[o + 3] = 255 * w; }
      x.putImageData(im, 0, 0); s.c = c; s.col = average(t); return s; })(); return s.p;
  }
  /** Colour strokes onto one picture laid over the ground. */
  async paint(D) {
    const N = 2048, list = D.strokes.filter(s => this.g.brushes.parts.get(s.brush)?.a.DiffuseTexture), seq = this.paintSeq; if (this.canvas && seq.length === list.length && seq.every((s, i) => s === list[i]) && this.paintSize === D.size) return;
    await Promise.all([...new Set(list.map(s => s.brush))].map(b => this.stamp(b))); if (!this.canvas) { this.canvas = document.createElement('canvas'); this.canvas.width = this.canvas.height = N; this.cx = this.canvas.getContext('2d', { willReadFrequently: false }); }
    let k = 0; if (this.paintSize === D.size && seq.length <= list.length && seq.every((s, i) => s === list[i])) k = seq.length; else this.cx.clearRect(0, 0, N, N); for (; k < list.length; k++) for (const d of list[k].dabs) this.dab(D, list[k], d); this.paintSeq = list; this.paintSize = D.size; this.upload();
  }
  /** Grass, flowers and stones where ground cover was painted, in the mix and sizes the game uses for the theme.
      floor(x, z): height of the ground there. A sample of what the game grows, which is denser near the kart. */
  cover(D, G, floor) {
    const theme = Math.floor(D.theme), N = 256, cell = D.size / N, map = new Uint8Array(N * N), kinds = new Map(this.g.brushList.filter(b => b.cat === 'E3GroundCover').map(b => [b.id, b.part.name])); let any = false;
    for (const s of D.strokes) { const n = kinds.get(s.brush); if (!n) continue; const m = /Channel(\d)/i.exec(n), v = m ? +m[1] + 1 : 0, r = 17 * s.size / cell; for (const d of s.dabs) { const x = (d[0] + D.size / 2) / cell, y = (d[1] + D.size / 2) / cell; for (let j = Math.max(0, Math.ceil(y - r)); j <= Math.min(N - 1, y + r); j++) for (let i = Math.max(0, Math.ceil(x - r)); i <= Math.min(N - 1, x + r); i++) if ((i - x) ** 2 + (j - y) ** 2 < r * r) { map[j * N + i] = v; if (v) any = true; } } }
    const seen = new Set(); if (any) {
      for (const q of G.S || []) { const r = ((q.w || 20) / 2 + 9) / cell, x = (q.x + D.size / 2) / cell, y = (D.size / 2 - q.z) / cell; for (let j = Math.max(0, Math.ceil(y - r)); j <= Math.min(N - 1, y + r); j++) for (let i = Math.max(0, Math.ceil(x - r)); i <= Math.min(N - 1, x + r); i++) if ((i - x) ** 2 + (j - y) ** 2 < r * r) map[j * N + i] = 0; }
      const mix = [0, 1, 2].map(c => { const a = this.g.parts.find(p => p.name === `GroundCoverTheme${theme}_${c}`)?.a; if (!a) return null; const w = ['1076be5f', '14b7a3e8', '19f48531'], lo = ['c55415fd', 'c195084a', 'ccd62e93'], hi = ['509852de', '54594f69', '591a69b0'], l = [a['7f9853f8'], a.Model1, a.Model2].map((n, i) => n && { n, w: a[w[i]] || 0, lo: a[lo[i]] || 1, hi: a[hi[i]] || 1 }).filter(Boolean), t = l.reduce((s, x) => s + x.w, 0) || 1; let k = 0; for (const x of l) x.to = k += x.w / t; return { l, many: a.MaxInstances || 500 }; });
      let full = 0; for (const v of map) if (v && mix[v - 1]) full += mix[v - 1].many; const each = Math.min(cell * cell / 1000 * .3, 45000 / Math.max(1, full)), out = new Map(); let seed = 7; const rnd = () => (seed = Math.imul(seed ^ seed >>> 15, 2246822519) + 0x6D2B79F5 | 0, ((seed ^ seed >>> 13) >>> 0) / 4294967296);
      for (let c = 0; c < map.length; c++) { const m = map[c] && mix[map[c] - 1]; if (!m || !m.l.length) continue; let n = m.many * each; n = Math.floor(n) + (rnd() < n % 1 ? 1 : 0); while (n-- > 0) { const r = rnd(), k = m.l.find(x => r <= x.to) || m.l[0], x = (c % N + rnd() - .5) * cell - D.size / 2, z = D.size / 2 - ((c / N | 0) + rnd() - .5) * cell; (out.get(k.n) || out.set(k.n, []).get(k.n)).push([x, z, rnd() * 360, k.lo + (k.hi - k.lo) * rnd()]); } }
      for (const [n, l] of out) { const key = 'cover_' + n; seen.add(key); const m = this.model(n, this.g.packOf(theme)); if (!m) { if (!this.models.get(this.g.packOf(theme) + '|' + n)?.none) this.again = true; this.gl.put(key, [], null); continue; } const a = new Float32Array(12 * l.length); l.forEach(([x, z, rot, s], i) => matrix(a, 12 * i, { x, z, rot, tx: 0, tz: 0, s }, floor(x, z), null)); this.gl.put(key, m.meshes, a, { shadow: false }); }
    }
    for (const k of this.gl.sets.keys()) if (k.startsWith('cover_') && !seen.has(k)) this.gl.put(k, [], null);
  }
  dab(D, s, d) { const c = this.stamps.get(s.brush)?.c, N = 2048, k = N / D.size, x = this.cx; if (!c || !x) return; const r = 40 * s.size * k; x.save(); x.translate((d[0] + D.size / 2) * k, (D.size / 2 - d[1]) * k); x.rotate(-s.turn); x.drawImage(c, -r / 2, -r / 2, r, r); x.restore(); }
  upload() { const N = 2048, gl = this.gl.gl; this.gl.paint(new Uint8Array(this.cx.getImageData(0, 0, N, N).data.buffer), N, N); this.changed('paint'); }
}
const rgba = t => { if (t.dxt) return unpackDxt(t.data, t.w, t.h, t.dxt); const n = t.w * t.h, d = new Uint8Array(4 * n); for (let i = 0; i < n; i++) { d[4 * i] = t.data[4 * i + 1]; d[4 * i + 1] = t.data[4 * i + 2]; d[4 * i + 2] = t.data[4 * i + 3]; d[4 * i + 3] = t.data[4 * i]; } return d; };
const average = t => { const d = rgba(t), c = [0, 0, 0]; let n = 0; for (let i = 0; i < d.length; i += 16) { for (let k = 0; k < 3; k++) c[k] += (d[i + k] / 255) ** 2; n++; } return c.map(v => v / n); };
/** How a picture uses its alpha: holes, see-through, or not at all. */
export const cutOf = q => /TRANSPARENT/i.test(q.name) ? -1 : q.dxt === 5 && leafy(q) ? .42 : 0;
/** Pictures with holes in them (leaves, fences): alpha is nearly always all or nothing. */
function leafy(t) { let lo = 0, hi = 0, n = 0; const d = t.data, e = Math.min(d.length, t.w * t.h); for (let o = 0; o + 16 <= e; o += 16 * 3) { const a = d[o], b = d[o + 1], m = Math.max(a, b), k = Math.min(a, b); n++; if (m < 24) lo++; else if (k > 225) hi++; else if (m > 225 && k < 24) { lo += .5; hi += .5; } } return lo / n > .04 && hi / n > .08 && (lo + hi) / n > .72; }

/** Small pictures of props for the library, drawn once with a second, small view. */
export class Shots {
  constructor(scene) { this.s = scene; this.done = new Map(); this.q = []; const c = this.c = document.createElement('canvas'); c.width = 168; c.height = 132; this.gl = makeGL(c); this.t = new Map(); this.m = new Map(); }
  get(k, use) { const d = this.done.get(k.id); if (d) return use(d); this.q.push([k, use]); this.go(); }
  forget() { this.q = []; }
  async go() { if (this.on || !this.gl) return; this.on = true; while (this.q.length) { const [k, use] = this.q.shift(); try { if (!this.done.has(k.id)) this.done.set(k.id, await this.shot(k)); use(this.done.get(k.id)); } catch (e) { console.warn(k.name, e); } } this.on = false; }
  async shot(k) {
    const b = [1e9, 1e9, 1e9, -1e9, -1e9, -1e9]; this.gl.clear(/./); let i = 0; const drop = [];
    for (const q of k.pieces) { const m = await (k.road ? this.s.g.roadModel(k.road, k.pack) : this.s.g.model(q.model, this.s.packFor(k, q))); if (!m) continue; const l = []; for (const x of m.meshes) { if (/shadow|collision/i.test(x.material)) continue; const c = x.textures.find(t => t.slot === COLOUR); let t = null; if (c) { t = this.t.get(c.id); if (!t) { t = await this.s.load(this.gl, c.id, m.pack) || {}; this.t.set(c.id, t); } if (!t.t && x.textures.some(t => t.slot === FLASH)) continue; } const y = this.gl.mesh(x, t && t.t, /_trans/i.test(x.material) ? -2 : t && t.cut || 0); l.push(y); drop.push(y); }
      const a = new Float32Array(12), p = q.pos || [0, 0, 0], s = q.size || 1; matrix(a, 0, { x: 0, y: 0, z: 0, rot: 0, tx: 0, tz: 0, s: 1 }, 0, k.group ? q : null); this.gl.put('s' + i++, l, a, { shadow: false }); for (let j = 0; j < 3; j++) { b[j] = Math.min(b[j], p[j] + m.min[j] * s); b[j + 3] = Math.max(b[j + 3], p[j] + m.max[j] * s); } }
    if (b[0] > b[3]) return null; const c = [(b[0] + b[3]) / 2, (b[2] + b[5]) / 2, -(b[1] + b[4]) / 2], r = Math.hypot(b[3] - b[0], b[4] - b[1], b[5] - b[2]) / 2 || 1, d = r * 2.55; this.gl.draw({ e: [c[0] + d * .62, c[1] + d * .42, c[2] + d * .72], t: c, fov: .8, near: r * .05, far: r * 20, sr: r * 2 }, { sun: [.35, .8, .5], noLand: true });
    if (this.t.size > 160) { for (const t of this.t.values()) if (t.t) this.gl.gl.deleteTexture(t.t); this.t.clear(); } const o = document.createElement('canvas'); o.width = 168; o.height = 132; o.getContext('2d').drawImage(this.c, 0, 0); drop.forEach(m => this.gl.drop(m)); return o;
  }
}
