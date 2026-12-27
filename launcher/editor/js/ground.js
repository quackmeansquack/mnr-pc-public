// The ground, worked out the way the game does it: every brush dab and every piece of road is stamped onto one height map.
import { hashU } from './pack.js';
import { readModel, unpackDxt } from './models.js';

const RANGE = 200, LOW = -50; // the game's height map runs from -50 m to 150 m, sculpting strength is a part of that
/** Shapes and pictures of the game's brushes, looked up by the id a track uses. */
export class Brushes {
  /** model(name) -> model or null, picture(name) -> { w, h, a: Float32Array 0..1 } or null */
  constructor(parts, model, picture) { this.parts = new Map(); this.kept = new Map(); this.model = model; this.picture = picture; for (const p of parts) if (p.a.HeightModel || p.a.DiffuseTexture || p.a.DiffuseModel || p.a.Brush) { this.parts.set(p.id, p); this.parts.set(hashU(p.name + '_CHUNK'), p); } }
  /** The brush a prop or road piece brings with it. */
  of(id) { const p = this.parts.get(id); return p && p.a.Brush ? this.get(hashU(p.a.Brush)) : null; }
  get(id) {
    if (this.kept.has(id)) return this.kept.get(id);
    const p = this.parts.get(id); let b = null;
    if (p && p.a.HeightModel) {
      const m = this.model(p.a.HeightModel); if (m && m.meshes[0]) {
        const q = m.meshes[0], flat = m.max[2] - m.min[2] < .01, quad = flat && q.pos.length === 12, sh = p.a.HeightShader || '';
        b = { part: p, pos: q.pos, uv: q.uv, index: q.index, min: m.min, max: m.max, quad, mode: /AdvNoise/.test(sh) ? 'noise' : /Noise/.test(sh) ? 'add' : /Blur/.test(sh) ? 'blur' : 'level', blend: p.a.HeightBlendMode || '', tex: this.picture(p.a.HeightTexture || '', /AdvNoise/.test(sh) ? 1 : 0), noise: hashU(p.a.NOISEMAP1 || ''), reach: Math.hypot(Math.max(-m.min[0], m.max[0]), Math.max(-m.min[1], m.max[1])) };
        if (b.quad) { // position -> picture coordinates, solved from three corners
          const P = q.pos, U = q.uv, ax = P[3] - P[0], ay = P[4] - P[1], bx = P[6] - P[0], by = P[7] - P[1], d = ax * by - ay * bx, s = k => { const u = U[2 + k] - U[k], v = U[4 + k] - U[k], x = (u * by - v * ay) / d, y = (v * ax - u * bx) / d; return [x, y, U[k] - x * P[0] - y * P[1]]; };
          b.u = s(0); b.v = s(1);
        }
      }
    }
    this.kept.set(id, b); return b;
  }
}
export const NOISE = { size: 26, base: 0, gain: 1 };
const look = (t, u, v) => { if (!t) return 1; const x = Math.min(t.w - 1.001, Math.max(0, u * t.w - .5)), y = Math.min(t.h - 1.001, Math.max(0, v * t.h - .5)), i = x | 0, j = y | 0, f = x - i, g = y - j, o = j * t.w + i, a = t.a; return (a[o] * (1 - f) + a[o + 1] * f) * (1 - g) + (a[o + t.w] * (1 - f) + a[o + t.w + 1] * f) * g; };
const h1 = (x, y) => { let n = Math.imul(x, 374761393) + Math.imul(y, 668265263) | 0; n = Math.imul(n ^ n >>> 13, 1274126177); return ((n ^ n >>> 16) >>> 0) / 4294967295; };
const vn = (x, y) => { const i = Math.floor(x), j = Math.floor(y); let f = x - i, g = y - j; f = f * f * (3 - 2 * f); g = g * g * (3 - 2 * g); return (h1(i, j) * (1 - f) + h1(i + 1, j) * f) * (1 - g) + (h1(i, j + 1) * (1 - f) + h1(i + 1, j + 1) * f) * g; };

export class Ground {
  constructor(half, cell) { this.half = half; this.cell = cell; this.n = Math.round(2 * half / cell); this.w = this.n + 1; this.H = new Float32Array(this.w * this.w); }
  clear() { this.H.fill(0); }
  at(x, y) { const n = this.n, a = Math.min(n - .001, Math.max(0, (x + this.half) / this.cell)), b = Math.min(n - .001, Math.max(0, (y + this.half) / this.cell)), i = a | 0, j = b | 0, u = a - i, v = b - j, o = j * this.w + i, H = this.H, w = this.w; return (H[o] * (1 - u) + H[o + 1] * u) * (1 - v) + (H[o + w] * (1 - u) + H[o + w + 1] * u) * v; }
  /** Stands in for the game's noise pictures. */
  rough(x, y, seed) { const k = seed % 97; x = x / NOISE.size + k; y /= NOISE.size; return NOISE.base + NOISE.gain * (vn(x, y) * .6 + vn(x * 2.1, y * 2.1) * .28 + vn(x * 4.3, y * 4.3) * .12); }
  /** One brush stroke of the track. */
  stroke(b, s) { if (b) for (const d of s.dabs) this.dab(b, d[0], d[1], d[2], s.size, s.turn, s.mode); }
  dab(b, x, y, value, size, turn = 0, mode = 0) {
    const { H, w, n, half, cell } = this, R = b.reach * size, x0 = Math.max(0, Math.ceil((x - R + half) / cell)), x1 = Math.min(n, Math.floor((x + R + half) / cell)), y0 = Math.max(0, Math.ceil((y - R + half) / cell)), y1 = Math.min(n, Math.floor((y + R + half) / cell)), c = Math.cos(turn) / size, s = Math.sin(turn) / size;
    const round = !b.quad, r2 = (b.max[0] * .98) ** 2; let avg = 0;
    if (b.mode === 'blur') { let k = 0; for (let j = y0; j <= y1; j += 2) for (let i = x0; i <= x1; i += 2) { avg += H[j * w + i]; k++; } avg /= k || 1; }
    for (let j = y0; j <= y1; j++) for (let i = x0; i <= x1; i++) {
      const dx = i * cell - half - x, dy = j * cell - half - y, p = dx * c + dy * s, q = dy * c - dx * s; let a;
      if (round) { if (p * p + q * q > r2) continue; a = 1; } else { const u = b.u[0] * p + b.u[1] * q + b.u[2], v = b.v[0] * p + b.v[1] * q + b.v[2]; if (u < 0 || v < 0 || u > 1 || v > 1) continue; a = look(b.tex, u, v); }
      const o = j * w + i;
      if (b.mode === 'level') { const z = b.pos[2] + value; if (b.blend === 'Max') H[o] = Math.max(H[o], z); else if (b.blend === 'Min') H[o] = Math.min(H[o], z); else H[o] += (z - H[o]) * a; }
      else if (b.mode === 'add') H[o] += value * RANGE * a;
      else if (b.mode === 'noise') H[o] += value * RANGE * a * this.rough((i * cell - half), (j * cell - half), b.noise);
      else H[o] += (avg - H[o]) * a * .5;
    }
  }
  /** Any mesh with its points already in place: used for the ground under road pieces and pinned props. */
  mesh(P, index, blend = '', tex = null, uv = null) {
    const { H, w, n, half, cell } = this;
    for (let k = 0; k < index.length; k += 3) {
      const a = index[k], b = index[k + 1], c = index[k + 2], ax = (P[3 * a] + half) / cell, ay = (P[3 * a + 1] + half) / cell, bx = (P[3 * b] + half) / cell, by = (P[3 * b + 1] + half) / cell, cx = (P[3 * c] + half) / cell, cy = (P[3 * c + 1] + half) / cell, d = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax); if (Math.abs(d) < 1e-9) continue;
      const x0 = Math.max(0, Math.ceil(Math.min(ax, bx, cx))), x1 = Math.min(n, Math.floor(Math.max(ax, bx, cx))), y0 = Math.max(0, Math.ceil(Math.min(ay, by, cy))), y1 = Math.min(n, Math.floor(Math.max(ay, by, cy)));
      for (let j = y0; j <= y1; j++) for (let i = x0; i <= x1; i++) {
        const u = ((i - ax) * (cy - ay) - (j - ay) * (cx - ax)) / d, v = ((bx - ax) * (j - ay) - (by - ay) * (i - ax)) / d; if (u < -1e-6 || v < -1e-6 || u + v > 1.000001) continue;
        const z = P[3 * a + 2] * (1 - u - v) + P[3 * b + 2] * u + P[3 * c + 2] * v, o = j * w + i;
        if (blend === 'Max') H[o] = Math.max(H[o], z); else if (blend === 'Min') H[o] = Math.min(H[o], z);
        else if (tex) H[o] += (z - H[o]) * look(tex, uv[2 * a] * (1 - u - v) + uv[2 * b] * u + uv[2 * c] * v, uv[2 * a + 1] * (1 - u - v) + uv[2 * b + 1] * u + uv[2 * c + 1] * v); else H[o] = z;
      }
    }
  }
}
const smooth = t => { t = Math.min(1, Math.max(0, t)); return t * t * (3 - 2 * t); };

/**
 * Bends a 20 m long road mesh along one piece of the road.
 * lanes: the five lanes, i: which piece. Points at x = -10..10 are road, up to 14 the shoulder, further out goes straight on.
 */
export function bend(pos, lanes, tan, i, out = new Float32Array(pos.length), mirror = false) {
  const j = i + 1, C = [0, 1, 2, 3, 4].map(l => [lanes[l][i], lanes[l][j], tan[l][i], tan[l][j]]), p = [[], [], [], [], []];
  for (let k = 0; k < pos.length; k += 3) {
    const x = mirror ? -pos[k] : pos[k], t = pos[k + 1] / 20, z = pos[k + 2], t2 = t * t, t3 = t2 * t, a = 2 * t3 - 3 * t2 + 1, b = 3 * t2 - 2 * t3, c = t3 - 2 * t2 + t, d = t3 - t2;
    const lane = l => { const q = C[l]; for (let n = 0; n < 3; n++) p[l][n] = q[0][n] * a + q[1][n] * b + q[2][n] * c + q[3][n] * d; return p[l]; };
    const m = Math.abs(x), e = lane(x >= 0 ? 1 : 2), u = m <= 10 ? lane(0) : e, v = m <= 10 ? e : lane(x >= 0 ? 3 : 4), f = m <= 10 ? m / 10 : (m - 10) / 4;
    for (let n = 0; n < 3; n++) out[k + n] = u[n] + (v[n] - u[n]) * f; out[k + 2] += z;
  }
  return out;
}
/** Brush picture for Brushes: the game's texture as one channel. */
export const channel = (t, bin, k = 0) => { const d = unpackDxt(bin.subarray(t.at, t.at + t.size), t.w, t.h, t.dxt), a = new Float32Array(t.w * t.h); for (let i = 0; i < a.length; i++) a[i] = d[4 * i + k] / 255; return { w: t.w, h: t.h, a }; };
export { LOW, RANGE, readModel };
