// What comes off a kart that is blown up. By the game's own code (KartExplodeComponent, KartExplodeParams in LUA/GAMEPLAYPARAMETERS): the wheels and what is bolted on
// each become a thing of their own, start in one place above the kart, fly up and out in a ring and lie around for a while. The body is gone meanwhile; the driver
// tumbles over the bare frame, and when the kart is put back on the road it is whole again and blinks. Places are in the game's axes (z up), as everything in cars.js.
import { rnd } from './fx.js';
const { min, max, abs, floor, hypot, sin, cos, asin, exp, PI } = Math;
const HIGH = .4, UP = [30, 50], OUT = [10, 20], MASS = 3, KEEP = .9, MOST = 10, H = 1 / 60, G = 9.81;
/** Seconds: how long the pieces are there, from the end of a hit until the kart is back on the road, and how long it blinks then, on and off once each. */
export const LIFE = 5, AGAIN = .65, BLINK = 2.5, EACH = .3;
/** The numbers of the hits that do it: explosions, being crushed, and the missiles. */
export const BLOWN = [3, 4, 12, 13, 14];
/** How far above the road a kart is let go when it is put back. */
export const DROP = .75;
/** Whether it can't be seen just now, so long after it was put back. */
export const blinks = a => a >= 0 && a < BLINK && cos(a / EACH * 2 * PI) > 0;
/** What becomes of a part: 1 it flies off, 0 it stays on the frame, -1 it is just gone. node: which wheel or body, bone: where on the kart it is bolted on. */
export const fate = (node, bone) => node >= 2 && node < 6 ? 1 : bone === undefined ? 0 : /^Marker_(Engine|Seat|Steering|Spoiler|Ornament|RearPlate)/i.test(bone) ? 1 : -1;

export class Burst {
  /** at: when, p: where the kart was, v: how fast it went, u: which way is up for it (all in the game's axes), low: (x, y, z) => height of the ground there. */
  constructor(at, p, v, u, seed, low) { this.at = at; this.p = p; this.v = v; this.u = u; this.seed = seed; this.low = low; this.ways = []; }
  /** Puts piece i of n into o, 12 numbers, a seconds after. box: [least, most] of its model. False once it isn't there any more. */
  put(o, i, n, box, a) {
    if (a < 0 || a > LIFE || i >= MOST) return false; const w = this.ways[i] ||= this.start(i, min(n, MOST), box), k = a / H, j = floor(k); while (w.n <= j + 1) this.on(w); const A = 7 * j, B = A + 7, P = w.P, f = k - j, m = l => P[A + l] + (P[B + l] - P[A + l]) * f;
    const s = P[A + 3] * P[B + 3] + P[A + 4] * P[B + 4] + P[A + 5] * P[B + 5] + P[A + 6] * P[B + 6] < 0 ? -f : f, q = l => P[A + l] * (1 - f) + P[B + l] * s; axes(o, q(3), q(4), q(5), q(6)); o[3] = m(0); o[7] = m(1); o[11] = m(2); return true;
  }
  start(i, n, box) {
    const { p, v, u } = this, r = k => rnd(this.seed * 131 + i * 17 + k), g = PI / n * i, side = i > n >> 1 ? -1 : 1, out = side * (OUT[0] + (OUT[1] - OUT[0]) * r(1)) / MASS, up = (UP[0] + (UP[1] - UP[0]) * r(2)) / MASS, b = box || [[-.2, -.2, -.2], [.2, .2, .2]];
    const w = { n: 1, P: new Float32Array(7 * (LIFE / H + 3)), x: [p[0], p[1], p[2] + HIGH], v: [cos(g) * out + u[0] * up + v[0] * KEEP, sin(g) * out + u[1] * up + v[1] * KEEP, u[2] * up + v[2] * KEEP], q: [0, 0, 0, 1], w: [0, 0, 0], half: [0, 1, 2].map(k => (b[1][k] - b[0][k]) * .45), mid: [0, 1, 2].map(k => (b[1][k] + b[0][k]) / 2), ground: null, M: new Float32Array(12), odd: r(3) - .5 }; w.P.set(w.x); w.P[6] = 1; return w;
  }
  /** One small step on. */
  on(w) {
    const { x, v, q, M } = w; v[2] -= G * H; for (let j = 0; j < 3; j++) x[j] += v[j] * H; const l = hypot(...w.w); if (l > 1e-3) { const s = sin(l * H / 2) / l, c = cos(l * H / 2), [a, b, d] = w.w.map(k => k * s), [e, f, g, h] = q; q[0] = c * e + a * h + b * g - d * f; q[1] = c * f + b * h + d * e - a * g; q[2] = c * g + d * h + a * f - b * e; q[3] = c * h - a * e - b * f - d * g; const n = hypot(...q); for (let j = 0; j < 4; j++) q[j] /= n; }
    axes(M, ...q); const deep = abs(M[8]) * w.half[0] + abs(M[9]) * w.half[1] + abs(M[10]) * w.half[2] - (M[8] * w.mid[0] + M[9] * w.mid[1] + M[10] * w.mid[2]);
    if (w.ground === null || w.n % 3 === 0) { const y = this.low(x[0], x[1], x[2]); if (w.ground === null || y < x[2] + 1.2) w.ground = y; } // (what it flies past or under isn't ground)
    if (x[2] - deep <= w.ground) {
      x[2] = w.ground + deep; const fell = v[2]; v[2] = fell < -1.2 ? -fell * .32 : 0; const k = fell < -1.2 ? .72 : exp(-4 * H); v[0] *= k; v[1] *= k; const r = max(.15, (w.half[0] + w.half[1] + w.half[2]) / 3), go = hypot(v[0], v[1]); let s = [-v[1] / r, v[0] / r, w.odd * go * 2];
      if (go < .8 && !v[2]) { v[0] = v[1] = 0; let a = 0; for (let j = 1; j < 3; j++) if (abs(M[8 + j]) > abs(M[8 + a])) a = j; const e = M[8 + a] < 0 ? -1 : 1, c = [M[4 + a] * e, -M[a] * e], n = hypot(...c); s = n > .01 ? [c[0] / n * asin(min(1, n)) * 9, c[1] / n * asin(min(1, n)) * 9, 0] : [0, 0, 0]; } // (it comes to lie on a side)
      const z = hypot(...s), t = z > 14 ? 14 / z : 1; w.w = s.map(k => k * t);
    }
    const o = 7 * w.n++; w.P.set(x, o); w.P.set(q, o + 3);
  }
}
function axes(o, x, y, z, w) { const l = hypot(x, y, z, w) || 1; x /= l; y /= l; z /= l; w /= l; o[0] = 1 - 2 * (y * y + z * z); o[1] = 2 * (x * y - z * w); o[2] = 2 * (x * z + y * w); o[4] = 2 * (x * y + z * w); o[5] = 1 - 2 * (x * x + z * z); o[6] = 2 * (y * z - x * w); o[8] = 2 * (x * z - y * w); o[9] = 2 * (y * z + x * w); o[10] = 1 - 2 * (x * x + y * y); return o; }
