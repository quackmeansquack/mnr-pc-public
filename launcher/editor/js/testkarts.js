// Test karts: they drive the open track in the editor, the first one with the player's own kart and character. How everybody looks and
// sits comes from the newest race the launcher has a replay of, and the others also from the one with the most racers.
import { Replay, STATE, NSTATE } from './replay.js';
import { Cars, Res } from './cars.js';
import * as M from './doc.js';
const { hypot, sin, cos, atan2, sqrt, min, max, abs, sign, round, PI } = Math, clamp = M.clamp, mod = M.mod, mix = M.mix, AT = NSTATE, ONE = 4096, TURN = 16384, G = 22, TOP = 33, WHEEL = .2, HUB = -.05; // (a wheel's size, and how far below the kart's own middle its hub is)

export class TestKarts {
  constructor(A) { this.A = A; this.list = []; this.n = 0; }
  /** How many drive; 0 for none. */
  async want(n) {
    const { A } = this; this.n = n; if (!n) { this.list = []; A.gl.actors = []; return; } if (!this.src) this.src = this.read(); let q; try { q = await this.src; } catch (e) { this.src = null; this.n = 0; this.list = []; throw e; }
    if (this.n !== n) return; const me = q.racers.find(r => r?.type === 1) || q.racers.find(Boolean), rest = q.racers.filter(r => r && r !== me), who = Array.from({ length: n }, (_, i) => !i || !rest.length ? me : rest[(i - 1) % rest.length]);
    this.res ||= new Res(A.gl); this.res.track = id => A.game.texture(id, A.game.packOf(A.D.theme)).catch(() => null); this.cars = new Cars(A.gl, this.res, { racers: who, pictures: q.pictures });
    this.list = who.map((r, i) => { const w = q.ways.get(r), copy = f => ({ r, n: r.n, v: f.slice() }), k = this.list[i]; return { i, r, name: !i ? A.game.info.player || r.name : tidy(r.name) + (i > rest.length && rest.length ? ' ' + Math.ceil(i / rest.length) : ''), w, a: copy(w.on), b: copy(w.right), s: k?.s ?? 0, v: k?.v ?? 0, off: 0, y: null, vy: 0, spin: 0, turn: 0, slip: 0, set: k ? true : false }; }); await this.cars.load(); A.V.paint();
  }
  /** The newest replay for the player, and with fewer than seven others in it, the one with the most racers for the rest. */
  async read() {
    const q = await this.one('newest'), key = r => tidy(r.name); if (q.racers.length < 8) try { const p = await this.one('fullest'), has = new Set(q.racers.map(key)); for (const r of p.racers) if (r.type !== 1 && !has.has(key(r))) { has.add(key(r)); q.racers.push(r); q.ways.set(r, p.ways.get(r)); } for (const [k, v] of p.pictures) if (!q.pictures.has(k)) q.pictures.set(k, v); } catch { /* (then some drive twice) */ } return q;
  }
  /** Who raced in a replay, and for each a frame going straight on, one turning left and one turning right. */
  async one(file) {
    const r = await fetch('/api/replay?file=' + file); if (!r.ok) throw new Error('Test karts look like the ones in your last race. Finish a race in the game first, with Replays on.'); const q = await Replay.open(await r.arrayBuffer(), null, true); q.ways = new Map(); const n = q.blocks.length, l = await Promise.all([.25, .45, .65, .85].map(f => q.block(min(n - 1, Math.floor(n * f)))));
    for (const r of q.racers) if (r) { let on, left, right, best = [1e9, 0, 0]; for (const b of l) { const c = b.racers.find(x => x.r === r); if (!c) continue; const F = b.t.length, p = (f, k) => c.v[f * c.n + k];
      for (let f = 8; f < F - 8; f += 4) { if (!p(f, 0) || p(f, STATE.flags) & 15) continue; const d = k => [p(f + k, AT) - p(f + k - 8, AT), p(f + k, AT + 1) - p(f + k - 8, AT + 1)], [x, y] = d(0), [z, w] = d(8), v = hypot(x, y), u = hypot(z, w); if (v < 4096 * .8 || u < 4096 * .8 || v > 4096 * 9) continue; const t = (x * w - y * z) / (v * u), row = () => c.v.slice(f * c.n, (f + 1) * c.n); if (abs(t) < best[0]) { best[0] = abs(t); on = row(); } if (t > best[1] && t < .2) { best[1] = t; left = row(); } if (t < best[2] && t > -.2) { best[2] = t; right = row(); } } }
      if (!on) { const c = l[0].racers.find(x => x.r === r); if (c) on = c.v.slice(0, c.n); } if (on) q.ways.set(r, { on, left: left || on, right: right || on }); }
    q.racers = q.racers.filter(r => q.ways.has(r)); if (!q.racers.length) throw new Error('Your last replay has no karts in it.'); return q;
  }
  /** Somewhere on the road: d metres round the lap, off metres to the right. */
  road(d, off = 0) { const g = this.A.g, a = M.atS(g, d), b = g.S[g.wrap(a.i + 1)], t = clamp((mod(d, g.L) - a.s) / (a.d || 1), 0, 1), f = k => mix(a[k], b[k], t); const x = f('x'), z = f('z'), tx = f('tx'), tz = f('tz'), l = hypot(tx, tz) || 1; return { x: x - tz / l * off, z: z + tx / l * off, y: mix(M.roadY(a, off), M.roadY(b, off), t), tx: tx / l, tz: tz / l, w: f('w'), b: f('b'), k: f('ks') }; }
  /** Everybody goes on by dt seconds. */
  step(dt) {
    const g = this.A.g, L = g?.L; if (!this.list.length || !this.cars || !(L > 40) || g.M < 5) { this.A.gl.actors = []; return; } const round_ = this.A.D.closed;
    for (const [i, c] of this.list.entries()) {
      if (!c.set) { c.s = round_ ? mod(-6 - 5 * i, L) : max(2, 30 - 4 * i); c.v = 0; c.set = true; c.y = null; } if (!round_ && c.s > L - 6) { c.s = 2; c.y = null; c.v = 0; }
      // as fast as the bends ahead allow, on a line that cuts them
      let top = TOP * (1 - .015 * i); for (let d = 0; d < 70; d += 5) { if (!round_ && c.s + d > L) break; const k = abs(M.atS(g, c.s + d).ks); top = min(top, sqrt(17 / (k + 1e-4) + 2 * 11 * d)); }
      const front = this.list.find(o => o !== c && abs(o.off - c.off) < 1.3 && mod(o.s - c.s, L) < 3.4 && mod(o.s - c.s, L) > 0); if (front) top = min(top, front.v * .97); c.v += clamp(top - c.v, -13 * dt, (12 - c.v * .22) * dt); c.s = round_ ? mod(c.s + c.v * dt, L) : min(L - 1, c.s + c.v * dt);
      const p = this.road(c.s), n = this.road(round_ ? c.s + 14 : min(L - 1, c.s + 14)), room = max(0, p.w / 2 - 1.6), lane = ((i % 3) - (this.list.length > 1 ? 1 : 0)) * min(1.7, room * .45) * (i % 2 ? 1 : .8); c.off += (clamp(lane + sign(n.k) * min(1, abs(n.k) * 40) * room * .5, -room, room) - c.off) * min(1, dt * 1.4);
      const q = this.road(c.s, c.off), e = this.road(c.s + (round_ || c.s < L - 3 ? 1.6 : -1.6), c.off), way = round_ || c.s < L - 3 ? 1 : -1, slope = (e.y - q.y) / 1.6 * way; if (c.y === null) { c.y = q.y; c.vy = 0; }
      c.vy -= (c.y - q.y < .7 ? 3 * G : G) * dt; /* (karts are held to the road over crests) */ c.y += c.vy * dt; c.air = c.y > q.y + .06; if (c.y <= q.y) { c.y = q.y; c.vy = max(c.vy, slope * c.v); }
      // the way it looks: along the road, out a little in tight bends, leaning with the road
      const bend = clamp(q.k * 9, -1, 1); c.turn += (bend - c.turn) * min(1, dt * 7); c.slip += (clamp(q.k * c.v * .55, -.3, .3) - c.slip) * min(1, dt * 5); c.spin = mod(c.spin + c.v * dt / WHEEL, 2 * PI);
      const rise = c.air ? c.vy / max(8, c.v) * .5 : slope, h = atan2(q.tz, q.tx) + c.slip; let f = [cos(h), rise, sin(h)]; const lf = hypot(...f); f = f.map(v => v / lf); const s = [-sin(h), c.air ? 0 : -Math.tan(q.b * M.RAD), cos(h)], ls = hypot(...s), r = s.map(v => v / ls), u = [r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]], lu = hypot(...u) || 1; c.f = f; c.u = u.map(v => v / lu); c.p = [q.x, c.y, q.z]; this.put(c);
    }
    const block = k => ({ block: { racers: this.list.map(c => c[k]) }, f: 0 }); this.cars.show(block('a'), block('b'), 0); this.lean();
  }
  /** Writes a kart's place into its two frames, and turns its wheels. */
  put(c) {
    const to = v => [v[0], -v[2], v[1]], f = to(c.f), u = to(c.u), y = [u[1] * f[2] - u[2] * f[1], u[2] * f[0] - u[0] * f[2], u[0] * f[1] - u[1] * f[0]], q = quat(f, y, u), k = abs(c.turn), from = c.w.on, side = c.turn > 0 ? c.w.right : c.w.left, a = c.a.v, p = to(c.p);
    // straight on and turning, mixed by how much it turns; the places and turns of all parts are whole numbers
    a.set(from); const mixq = (o, w) => { const s = from[o] * side[o] + from[o + 1] * side[o + 1] + from[o + 2] * side[o + 2] + from[o + 3] * side[o + 3] < 0 ? -w : w; for (let j = 0; j < 4; j++) a[o + j] = round(from[o + j] * (1 - w) + side[o + j] * s); };
    for (let n = 6; n < 11; n++) mixq(AT + 8 * n + 3, k); for (let o = AT + 88; o + 7 <= a.length; o += 7) { for (let j = 0; j < 3; j++) a[o + j] = round(from[o + j] * (1 - k) + side[o + j] * k); mixq(o + 3, k); }
    for (let j = 0; j < 3; j++) a[AT + j] = round((p[j] + u[j] * (WHEEL - HUB)) * ONE); for (let j = 0; j < 4; j++) a[AT + 3 + j] = round(q[j] * TURN); a[AT + 7] = from[AT + 7] || ONE; a[0] = 1; a[STATE.gas] = -100;
    for (let w = 2; w < 6; w++) { const o = AT + 8 * w; a[o + 2] = round(HUB * ONE); const z = from[o] > 0 ? -c.turn * .42 : 0, r = times([0, 0, sin(z / 2), cos(z / 2)], [0, sin(c.spin / 2), 0, cos(c.spin / 2)]), m = [0, 1, 2, 3].map(j => from[o + 3 + j]), l = hypot(...m) || 1, t = times(r, m.map(v => v / l)); for (let j = 0; j < 4; j++) a[o + 3 + j] = round(t[j] * TURN); }
    c.b.v = a;
  }
  lean() { this.at = this.list.map(c => ({ name: c.name, x: c.p[0], y: c.p[1], z: c.p[2], first: !c.i })); }
  /** Where the first kart is round the lap, 0 to 1, and putting it somewhere else. */
  get far() { const c = this.list[0]; return c && this.A.g?.L ? c.s / this.A.g.L : 0; }
  jump(f) { const L = this.A.g?.L || 1, by = f * L - (this.list[0]?.s || 0); for (const c of this.list) { c.s = mod(c.s + by, L); c.y = null; } }
  start() { for (const c of this.list) c.set = false; }
}
const tidy = n => String(n || '').replace(/^T\d+_/, '').replace(/([a-z])([A-Z0-9])/g, '$1 $2').replace(/_/g, ' ');
const times = (a, b) => [a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0], a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]];
/** The turn whose axes are these three. */
function quat(x, y, z) {
  const t = x[0] + y[1] + z[2]; let q; if (t > 0) { const s = sqrt(t + 1) * 2; q = [(y[2] - z[1]) / s, (z[0] - x[2]) / s, (x[1] - y[0]) / s, s / 4]; } else if (x[0] > y[1] && x[0] > z[2]) { const s = sqrt(1 + x[0] - y[1] - z[2]) * 2; q = [s / 4, (y[0] + x[1]) / s, (z[0] + x[2]) / s, (y[2] - z[1]) / s]; } else if (y[1] > z[2]) { const s = sqrt(1 + y[1] - x[0] - z[2]) * 2; q = [(y[0] + x[1]) / s, s / 4, (z[1] + y[2]) / s, (z[0] - x[2]) / s]; } else { const s = sqrt(1 + z[2] - x[0] - y[1]) * 2; q = [(z[0] + x[2]) / s, (z[1] + y[2]) / s, s / 4, (x[1] - y[0]) / s]; }
  const l = hypot(...q); return q.map(v => v / l);
}
