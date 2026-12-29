// The ground, worked out the way the game does it: every brush dab and every piece of road is stamped onto one height map.
import { hashU } from './pack.js';
import { readModel, unpackDxt } from './models.js';

const BRUSHES = ['Brush', 'Brush1', 'Brush2', 'Brush3', 'Brush4'];
const RANGE = 200, LOW = -50, DEEP = -49.5, FLAT = 63 / 255 * RANGE + LOW; // the game's height map runs from -50 m to 150 m, sculpting strength is a part of that
/** Shapes and pictures of the game's brushes, looked up by the id a track uses. */
export class Brushes {
  /** model(name) -> model or null, picture(name, channel) -> { w, h, a: Float32Array 0..1 } or null. mask: how strongly brushes work across the map. */
  constructor(parts, model, picture, mask = null) { this.mask = mask; this.parts = new Map(); this.kept = new Map(); this.cut = new Map(); this.model = model; this.picture = picture; for (const p of parts) if (p.a.HeightModel || p.a.DiffuseTexture || p.a.DiffuseModel || p.a.GeoMaskModel || BRUSHES.some(k => p.a[k])) { this.parts.set(p.id, p); this.parts.set(hashU(p.name + '_CHUNK'), p); } }
  /** The brushes a road piece brings with it that shape the ground. */
  of(id) { return this.own(id).map(b => this.get(hashU(b))).filter(Boolean); }
  own(id) { const p = this.parts.get(id); return p ? BRUSHES.map(k => p.a[k]).filter(Boolean) : []; }
  /** The shapes a road piece cuts out of the ground: tunnels. */
  cuts(id) {
    let l = this.cut.get(id); if (l) return l; l = [];
    for (const b of this.own(id)) { const n = this.parts.get(hashU(b))?.a.GeoMaskModel, m = n && this.model(n); if (m) l.push(...m.meshes); } this.cut.set(id, l); return l;
  }
  get(id) {
    if (this.kept.has(id)) return this.kept.get(id);
    const p = this.parts.get(id); let b = null;
    if (p && p.a.HeightModel) {
      const m = this.model(p.a.HeightModel); if (m && m.meshes[0]) {
        const q = m.meshes[0], flat = m.max[2] - m.min[2] < .01, quad = flat && q.pos.length === 12, sh = p.a.HeightShader || '';
        b = { part: p, pos: q.pos, uv: q.uv, index: q.index, min: m.min, max: m.max, quad, solid: !flat, mode: /AdvNoise/.test(sh) ? 'noise' : /Noise/.test(sh) ? 'add' : /Blur/.test(sh) ? 'blur' : 'level', blend: p.a.HeightBlendMode || '', tex: this.picture(p.a.HeightTexture || '', /AdvNoise/.test(sh) ? 1 : 0), noise: /AdvNoise/.test(sh) ? [p.a.NOISEMAP1 || '', p.a.NoiseMap2 || ''] : null, picture: this.picture, mask: this.mask, reach: Math.hypot(Math.max(-m.min[0], m.max[0]), Math.max(-m.min[1], m.max[1])) };
        if (b.quad) { // position -> picture coordinates, solved from three corners
          const P = q.pos, U = q.uv, ax = P[3] - P[0], ay = P[4] - P[1], bx = P[6] - P[0], by = P[7] - P[1], d = ax * by - ay * bx, s = k => { const u = U[2 + k] - U[k], v = U[4 + k] - U[k], x = (u * by - v * ay) / d, y = (v * ax - u * bx) / d; return [x, y, U[k] - x * P[0] - y * P[1]]; };
          b.u = s(0); b.v = s(1);
        }
      }
    }
    this.kept.set(id, b); return b;
  }
}
const look = (t, u, v) => { if (!t) return 1; const x = Math.min(t.w - 1.001, Math.max(0, u * t.w - .5)), y = Math.min(t.h - 1.001, Math.max(0, v * t.h - .5)), i = x | 0, j = y | 0, f = x - i, g = y - j, o = j * t.w + i, a = t.a; return (a[o] * (1 - f) + a[o + 1] * f) * (1 - g) + (a[o + t.w] * (1 - f) + a[o + t.w + 1] * f) * g; };
export class Ground {
  constructor(half, cell) { this.half = half; this.cell = cell; this.n = Math.round(2 * half / cell); this.w = this.n + 1; this.H = new Float32Array(this.w * this.w).fill(FLAT); this.fields = new Map(); }
  clear() { this.H.fill(FLAT); }
  at(x, y) { const n = this.n, a = Math.min(n - .001, Math.max(0, (x + this.half) / this.cell)), b = Math.min(n - .001, Math.max(0, (y + this.half) / this.cell)), i = a | 0, j = b | 0, u = a - i, v = b - j, o = j * this.w + i, H = this.H, w = this.w; return (H[o] * (1 - u) + H[o + 1] * u) * (1 - v) + (H[o + w] * (1 - u) + H[o + w + 1] * u) * v; }
  /** A picture laid over the whole map, at every point of the ground: the mask, or the eight layers of a noise brush added up. */
  field(key, tex, sum) {
    let f = this.fields.get(key); if (f) return f; if (tex.every(q => !q[0])) return null; const { w, n } = this; f = new Float32Array(w * w); this.fields.set(key, f);
    for (const [t, k] of tex) {
      if (!t) continue; const W = t.w, H = t.h, a = t.a;
      for (let j = 0; j < w; j++) {
        const y = j / n * H - .5, y0 = Math.floor(y), v = y - y0, p = sum ? (y0 + H) % H * W : Math.min(H - 1, Math.max(0, y0)) * W, q = sum ? (y0 + 1) % H * W : Math.min(H - 1, y0 + 1) * W;
        for (let i = 0; i < w; i++) { const x = i / n * W - .5, x0 = Math.floor(x), u = x - x0, l = sum ? (x0 + W) % W : Math.min(W - 1, Math.max(0, x0)), r = sum ? (x0 + 1) % W : Math.min(W - 1, x0 + 1); f[j * w + i] += k * ((a[p + l] * (1 - u) + a[p + r] * u) * (1 - v) + (a[q + l] * (1 - u) + a[q + r] * u) * v); }
      }
    }
    if (sum) for (let o = 0; o < f.length; o++) f[o] *= f[o]; return f;
  }
  masked(b) { return b.mask ? this.field(b.mask, [[b.mask, 1]], false) : null; }
  noisy(b) { return this.fields.get(b.noise.join()) || this.field(b.noise.join(), b.noise.flatMap((n, k) => [0, 1, 2, 3].map(c => [b.picture(n, c), .5 ** (4 * k + c)])), true); }
  /** One brush stroke of the track. */
  stroke(b, s) { if (b) for (const d of s.dabs) this.put(b, s, d); }
  /** One dab of a stroke. What it holds comes on top of the stroke's strength, or for levelling of the height the stroke is at. */
  put(b, s, d) { this.dab(b, d[0], d[1], d[2] + (b.mode === 'level' ? s.pos[2] : s.power), s.size, s.turn, s.mode, s.tilt); }
  dab(b, x, y, value, size, turn = 0, mode = 0, tilt = null) {
    const { H, w, n, half, cell } = this, R = b.reach * size, x0 = Math.max(0, Math.ceil((x - R + half) / cell)), x1 = Math.min(n, Math.floor((x + R + half) / cell)), y0 = Math.max(0, Math.ceil((y - R + half) / cell)), y1 = Math.min(n, Math.floor((y + R + half) / cell)), c = Math.cos(turn) / size, s = Math.sin(turn) / size;
    const mask = mode & 1 ? null : this.masked(b), rough = b.mode === 'noise' ? this.noisy(b) : null, round = !b.quad, mx = (b.min[0] + b.max[0]) / 2, my = (b.min[1] + b.max[1]) / 2, r2 = ((b.max[1] - b.min[1]) / 2 * .995) ** 2; /* (the round shape isn't quite in the middle) */ let avg = 0; const lx = tilt ? -Math.tan(tilt[1]) * size : 0, ly = tilt ? Math.tan(tilt[0]) * size : 0; // (a brush that leans makes a slope)
    if (b.solid) { // a shape with heights of its own, like a ridge
      const P = new Float32Array(b.pos.length); for (let k = 0; k < P.length; k += 3) { const p = b.pos[k], q = b.pos[k + 1]; P[k] = x + (p * c - q * s) * size * size; P[k + 1] = y + (p * s + q * c) * size * size; P[k + 2] = Math.min(-LOW * 3, Math.max(DEEP, b.pos[k + 2] * size + value + lx * p + ly * q)); }
      return this.mesh(P, b.index, b.blend, b.tex, b.uv, mask);
    }
    if (b.mode === 'blur') { let k = 0; for (let j = y0; j <= y1; j += 2) for (let i = x0; i <= x1; i += 2) { avg += H[j * w + i]; k++; } avg /= k || 1; }
    for (let j = y0; j <= y1; j++) for (let i = x0; i <= x1; i++) {
      const dx = i * cell - half - x, dy = j * cell - half - y, p = dx * c + dy * s, q = dy * c - dx * s; let a;
      if (round) { if ((p - mx) ** 2 + (q - my) ** 2 > r2) continue; a = 1; } else { const u = b.u[0] * p + b.u[1] * q + b.u[2], v = b.v[0] * p + b.v[1] * q + b.v[2]; if (u < 0 || v < 0 || u > 1 || v > 1) continue; a = look(b.tex, u, v); }
      const o = j * w + i; if (mask) a *= mask[o];
      if (b.mode === 'level') { const z = Math.min(-LOW * 3, Math.max(DEEP, b.pos[2] * size + value + lx * p + ly * q)); if (b.blend === 'Max') H[o] = Math.max(H[o], z); else if (b.blend === 'Min') H[o] = Math.min(H[o], z); else H[o] += (z - H[o]) * a; }
      else if (b.mode === 'add') H[o] += value * RANGE * a;
      else if (b.mode === 'noise') H[o] += value * RANGE * a * (rough ? rough[o] : .25);
      else H[o] += (avg - H[o]) * a * .5;
      if (H[o] < LOW) H[o] = LOW; else if (H[o] > -LOW * 3) H[o] = -LOW * 3;
    }
  }
  /** The game's last step: the whole ground a little softer, first across, then along. */
  soften() {
    const { H, w } = this, T = this.tmp ||= new Float32Array(H.length), e = w - 1, at = i => i < 0 ? 0 : i > e ? e : i;
    for (let j = 0, r = 0; j < w; j++, r += w) { for (let i = 2; i < w - 2; i++) { const o = r + i; T[o] = (H[o - 2] + H[o + 2] + 2 * (H[o - 1] + H[o + 1]) + 4 * H[o]) * .1; } for (const i of [0, 1, e - 1, e]) T[r + i] = (H[r + at(i - 2)] + H[r + at(i + 2)] + 2 * (H[r + at(i - 1)] + H[r + at(i + 1)]) + 4 * H[r + i]) * .1; }
    for (let j = 0; j < w; j++) { const r = j * w, a = at(j - 2) * w, b = at(j - 1) * w, c = at(j + 1) * w, d = at(j + 2) * w; for (let i = 0; i < w; i++) H[r + i] = (T[a + i] + T[d + i] + 2 * (T[b + i] + T[c + i]) + 4 * T[r + i]) * .1; }
  }
  /** Any mesh with its points already in place: used for the ground under road pieces and pinned props. */
  mesh(P, index, blend = '', tex = null, uv = null, mask = null) {
    const { H, w, n, half, cell } = this;
    for (let k = 0; k < index.length; k += 3) {
      const a = index[k], b = index[k + 1], c = index[k + 2], ax = (P[3 * a] + half) / cell, ay = (P[3 * a + 1] + half) / cell, bx = (P[3 * b] + half) / cell, by = (P[3 * b + 1] + half) / cell, cx = (P[3 * c] + half) / cell, cy = (P[3 * c + 1] + half) / cell, d = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax); if (Math.abs(d) < 1e-9) continue;
      const x0 = Math.max(0, Math.ceil(Math.min(ax, bx, cx))), x1 = Math.min(n, Math.floor(Math.max(ax, bx, cx))), y0 = Math.max(0, Math.ceil(Math.min(ay, by, cy))), y1 = Math.min(n, Math.floor(Math.max(ay, by, cy)));
      for (let j = y0; j <= y1; j++) for (let i = x0; i <= x1; i++) {
        const u = ((i - ax) * (cy - ay) - (j - ay) * (cx - ax)) / d, v = ((bx - ax) * (j - ay) - (by - ay) * (i - ax)) / d; if (u < -1e-6 || v < -1e-6 || u + v > 1.000001) continue;
        const z = P[3 * a + 2] * (1 - u - v) + P[3 * b + 2] * u + P[3 * c + 2] * v, o = j * w + i;
        if (blend === 'Max') H[o] = Math.max(H[o], z); else if (blend === 'Min') H[o] = Math.min(H[o], z);
        else H[o] += (z - H[o]) * (mask ? mask[o] : 1) * (tex ? look(tex, uv[2 * a] * (1 - u - v) + uv[2 * b] * u + uv[2 * c] * v, uv[2 * a + 1] * (1 - u - v) + uv[2 * b + 1] * u + uv[2 * c + 1] * v) : 1);
      }
    }
  }
}
/** Where tunnels open the ground: for every square metre the heights between which there is none. */
export class Cuts {
  constructor(half) { this.half = half; this.w = 2 * half; this.R = null; this.key = ''; this.box = null; }
  /** list: [{ mesh, i, s }] with the road and the piece of it each shape belongs to. Returns the part of the map that changed, or null. */
  set(list) {
    const seen = new Map(), near = []; for (const { i, s } of list) for (let k = i - 1; k < i + 3; k++) { const j = s.closed ? (k + s.segs) % s.segs : Math.min(s.segs, Math.max(0, k)), l = seen.get(s) || seen.set(s, new Set()).get(s); if (!l.has(j)) { l.add(j); near.push(s.lanes.map(l => l[j]).join()); } } const key = list.map(q => q.i).join() + '|' + near.join(';');
    if (key === this.key) return null; this.key = key; if (!list.length && !this.R) return null; const { half, w } = this, R = this.R ||= new Float32Array(2 * w * w).fill(0), was = this.box, b = [w, w, -1, -1];
    if (was) for (let y = was[1]; y <= was[3]; y++) R.fill(0, 2 * (y * w + was[0]), 2 * (y * w + was[2] + 1));
    for (const { mesh, i, s: { lanes, tangents: tan, segs, closed } } of list) {
      // these shapes reach into the pieces before and after
      const P = new Float32Array(mesh.pos.length), one = new Float32Array(3);
      for (let k = 0; k < P.length; k += 3) { const at = i + mesh.pos[k + 1] / 20; let j = Math.floor(at + 1e-6); if (!closed) j = Math.min(segs - 1, Math.max(0, j)); one[0] = mesh.pos[k]; one[1] = (at - j) * 20; one[2] = mesh.pos[k + 2]; bend(one, lanes, tan, closed ? (j + segs) % segs : j, one); P.set(one, k); }
      const X = mesh.index;
      for (let k = 0; k < X.length; k += 3) {
        const p = 3 * X[k], q = 3 * X[k + 1], r = 3 * X[k + 2], ax = P[p] + half, ay = P[p + 1] + half, bx = P[q] + half, by = P[q + 1] + half, cx = P[r] + half, cy = P[r + 1] + half, d = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax); if (Math.abs(d) < 1e-6) continue;
        const x0 = Math.max(0, Math.ceil(Math.min(ax, bx, cx) - .5)), x1 = Math.min(w - 1, Math.floor(Math.max(ax, bx, cx) - .5)), y0 = Math.max(0, Math.ceil(Math.min(ay, by, cy) - .5)), y1 = Math.min(w - 1, Math.floor(Math.max(ay, by, cy) - .5));
        for (let y = y0; y <= y1; y++) for (let x = x0; x <= x1; x++) {
          const u = ((x + .5 - ax) * (cy - ay) - (y + .5 - ay) * (cx - ax)) / d, v = ((bx - ax) * (y + .5 - ay) - (by - ay) * (x + .5 - ax)) / d; if (u < -1e-6 || v < -1e-6 || u + v > 1.000001) continue;
          const z = P[p + 2] * (1 - u - v) + P[q + 2] * u + P[r + 2] * v, o = 2 * (y * w + x); if (R[o] === R[o + 1]) { R[o] = z; R[o + 1] = z + 1e-3; } else { R[o] = Math.min(R[o], z); R[o + 1] = Math.max(R[o + 1], z); }
          b[0] = Math.min(b[0], x); b[1] = Math.min(b[1], y); b[2] = Math.max(b[2], x); b[3] = Math.max(b[3], y);
        }
      }
    }
    this.box = b[2] < 0 ? null : b; return !was ? this.box : !this.box ? was : [Math.min(b[0], was[0]), Math.min(b[1], was[1]), Math.max(b[2], was[2]), Math.max(b[3], was[3])];
  }
  /** Whether there is a hole at that place and height. */
  open(x, y, z) { const R = this.R; if (!R || !this.box) return false; const i = Math.floor(x + this.half), j = Math.floor(y + this.half); if (i < 0 || j < 0 || i >= this.w || j >= this.w) return false; const o = 2 * (j * this.w + i); return z > R[o] && z < R[o + 1]; }
}
const smooth = t => { t = Math.min(1, Math.max(0, t)); return t * t * (3 - 2 * t); };

/**
 * Bends a 20 m long road mesh along one piece of the road.
 * lanes: the five lanes, i: which piece. Points at x = -10..10 are road, up to 14 the shoulder, further out keeps its size however wide the shoulder is, level.
 */
export function bend(pos, lanes, tan, i, out = new Float32Array(pos.length), mirror = false) {
  const j = i + 1, C = [0, 1, 2, 3, 4].map(l => [lanes[l][i], lanes[l][j], tan[l][i], tan[l][j]]), p = [[], [], [], [], []];
  for (let k = 0; k < pos.length; k += 3) {
    const x = mirror ? -pos[k] : pos[k], t = pos[k + 1] / 20, z = pos[k + 2], t2 = t * t, t3 = t2 * t, a = 2 * t3 - 3 * t2 + 1, b = 3 * t2 - 2 * t3, c = t3 - 2 * t2 + t, d = t3 - t2;
    const lane = l => { const q = C[l]; for (let n = 0; n < 3; n++) p[l][n] = q[0][n] * a + q[1][n] * b + q[2][n] * c + q[3][n] * d; return p[l]; };
    const m = Math.abs(x), e = lane(x >= 0 ? 1 : 2), u = m <= 10 ? lane(0) : e, v = m <= 10 ? e : lane(x >= 0 ? 3 : 4), f = m <= 10 ? m / 10 : (m - 10) / 4;
    if (m <= 14) for (let n = 0; n < 3; n++) out[k + n] = u[n] + (v[n] - u[n]) * f;
    else { const o = lane(0), X = e[0] - o[0], Y = e[1] - o[1], w = (m - 14) / (Math.hypot(X, Y) || 1); out[k] = v[0] + X * w; out[k + 1] = v[1] + Y * w; out[k + 2] = v[2]; }
    out[k + 2] += z;
  }
  return out;
}
/** Brush picture for Brushes: the game's texture as one channel. */
export const channel = (t, bin, k = 0) => { const d = unpackDxt(bin.subarray(t.at, t.at + t.size), t.w, t.h, t.dxt), a = new Float32Array(t.w * t.h); for (let i = 0; i < a.length; i++) a[i] = d[4 * i + k] / 255; return { w: t.w, h: t.h, a }; };
export { LOW, RANGE, FLAT, readModel };
