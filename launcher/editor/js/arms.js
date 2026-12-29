// The weapons of the editor's test karts: a pickup gives one of the four kinds, more likely the strong ones the further back (iPodFrequencies in the game's
// LUA/ITEMSETUP), the next pickups raise it to level two and three. Speeds, times and sizes are after LUA/ITEMPARAMETERS, how long a hit lasts after StunStateParams.
import { KINDS } from './weapons.js';
import { rnd } from './fx.js';
import * as M from './doc.js';
const { min, max, hypot, abs, sin, cos, atan2, round, floor, sign } = Math, clamp = M.clamp, mod = M.mod, K = n => KINDS.indexOf(n);
const CHANCE = [[40, 37, 37, 35, 32, 30, 30, 25, 25, 18, 10, 5], [40, 37, 35, 35, 31, 25, 25, 25, 25, 17, 15, 5], [20, 25, 25, 25, 25, 30, 30, 25, 10, 5, 5, 0], [0, 1, 3, 5, 12, 15, 15, 25, 40, 60, 70, 90]];
/** What a hit of each kind does, by the game's own table (StunStateParams): the drivers' move for it, its number, seconds for the levels, and how fast it throws the kart up (its impulse, for 300 kg). */
const HIT = { gun: ['ExplodeStunned', 12, [1, 1.5, 2], [3000, 4000, 7000]], bolt: ['ElectoStunned', 6, [1, 1.5, 2], [0, 0, 0]], sonic: ['SonicStunned', 9, [1, 1.5, 2], [2500, 3000, 4000]], ram: ['Stunned', 1, [1.8, 1.8, 1.8], [0, 0, 0]] };
/** How the kart slows down after: in the air it keeps its speed, and it skids to a stop when it is down again (m/s each second); lightning and a ram let it roll out. As measured in races. */
const SKID = 42, ROLL = 13;

export class Arms {
  constructor(karts) { this.T = karts; this.shots = []; this.n = 0; }
  clear() { this.shots = []; for (const c of this.T.list) this.reset(c); }
  reset(c) { c.held = null; c.shield = c.rest = c.warp = c.ram = 0; c.act = null; }
  chance(k) { return rnd(++this.n * 7919 + k * 31 + round(this.T.t * 90)); }
  /** A pickup: another weapon, or the one it has gets stronger. */
  give(c) {
    const T = this.T, n = T.list.length, h = c.held; if (h) { h.level = min(3, h.level + 1); h.wait = max(h.wait, T.t + .8); return; } const place = max(0, T.order?.indexOf(c) ?? 0), col = n > 1 ? round(place / (n - 1) * 11) : floor(this.chance(1) * 6), w = CHANCE.map(l => l[col]); let r = this.chance(c.i) * w.reduce((a, b) => a + b, 0), k = 0; while (k < 3 && (r -= w[k]) >= 0) k++;
    c.held = { kind: k + 1, level: 1, since: T.t, wait: T.t + 1.5 + 4 * this.chance(c.i + 9), goal: [1, 1, 2, 2, 3][floor(this.chance(c.i + 5) * 5)] }; // (some save it up)
  }
  /** How far ahead of a place along the road a kart is. */
  gap(way, o) { const L = this.T.A.g.L, d = o.s - (this.T.A.D.closed ? mod(way, L) : way); return this.T.A.D.closed ? d - round(d / L) * L : d; }
  ahead(way, far, not = []) { return this.T.list.map(o => ({ o, d: this.gap(way, o) })).filter(e => !not.includes(e.o) && e.d > 1 && e.d < far && e.o.p).sort((a, b) => a.d - b.d); }
  /** Everybody's weapons go on by h seconds. */
  step(h) { const T = this.T; if (!h) return; for (const c of T.list) this.think(c, h); for (const S of this.shots) if (S.died === null) this.fly(S, h); this.shots = this.shots.filter(S => S.died === null || T.t - S.died < 1.2 && T.t >= S.died); }
  think(c, h) {
    const T = this.T, t = T.t; if (c.ram > t) for (const o of T.list) if (o !== c && o.p && abs(this.gap(c.s, o)) < 1.5 && abs(o.off - c.off) < 1 && abs(o.y - c.y) < 1.5) this.hit(o, 'ram', 1, c);
    // whoever sees something coming puts up a shield, if it can and is quick enough
    if (!c.stun && !(c.shield > t)) for (const S of this.shots) { if (S.died !== null || S.by === c || S.target !== c || (S.warned ||= new Set()).has(c)) continue; const d = this.gap(S.way, c); if (d < 0 || d > 24) continue; S.warned.add(c); c.act = 'incomingweapon\\' + (S.off > c.off ? 'right' : 'left'); if (t > (c.rest || 0) && this.chance(c.i) < .35) { c.shield = t + 1.4; c.rest = t + 9; } }
    const g = c.held; if (!g || c.stun || c.warp > t || c.air || t < g.wait || c.v < 5 || t < c.wait + 3) return; const l = this.ahead(c.s, 130), a = l[0], late = t > g.wait + (g.level < g.goal ? 16 : 7); let go = false; // (nobody to hit for a while, or no more pickups: away with it all the same)
    if (g.level < g.goal && !late) return;
    if (g.kind === 4) go = g.level < 3 ? abs(T.road(c.s + 20, 0).k) < .012 && !c.boost : !!a || late; else if (g.kind === 3 && g.level === 1) go = T.list.some(o => o !== c && o.p && hypot(o.p[0] - c.p[0], o.p[2] - c.p[2]) < 24); else go = !!a && a.d > 5 && a.d < (g.kind === 1 ? [0, 40, 60, 110][g.level] : g.level === 1 ? 70 : 110); if (go || late) { this.fire(c, l); c.held = null; }
  }
  add(kind, c, o = {}) { const S = { id: ++this.n * 7 + 1, kind: K(kind), by: c, born: this.T.t, died: null, way: c.s + 1.3, off: c.off, up: .7, v: 90, h: [], life: 3, target: null, had: [], ...o }; S.at = u => at(S, u); this.shots.push(S); this.set(S); return S; }
  fire(c, l) {
    const T = this.T, { kind, level } = c.held, a = l[0]?.o || null, q = T.road(c.s, c.off); let face = c.dir + c.slip; if (a) { const w = (l[0].d) / 100, x = a.p[0] + cos(a.dir) * a.v * w - c.p[0], z = a.p[2] + sin(a.dir) * a.v * w - c.p[2], g = atan2(z, x) - face, d = atan2(sin(g), cos(g)); if (abs(d) < .35) face += d; } // (they aim a little)
    if (kind === 1) { if (level === 1) this.add('Straight_MkII', c, { v: 100, up: 1.1, life: 1.7, ang: face - atan2(q.tz, q.tx), target: a }); else if (level === 2) for (let i = 0; i < 3; i++) this.add('Seekr', c, { v: max(53, c.v + 16), off: c.off + (i - 1) * .8, side: (i - 1) * .5, up: .9 + .25 * (i % 2), life: 5, target: (l[i] || l[l.length - 1])?.o || null }); else this.add('HydraBase', c, { v: 75, up: 1.4, rise: 6.5, life: 3, target: a }); }
    else if (kind === 2) { if (level === 1) this.add('BoltSeek', c, { v: 95, up: .8, life: 2.6, target: a }); else if (level === 2) this.add('BoltChain', c, { v: 85, up: .9, life: 4.2, hops: 4, target: a }); else this.add('BoltStorm', c, { v: 60, up: 2, rise: 14, life: 8, storm: T.t + 1.4, target: a }); }
    else if (kind === 3) { if (level === 1) { this.add('SonicBomb', c, { v: 0, way: c.s, up: .2, life: .85 }); for (const o of T.list) if (o !== c && o.p) { const d = hypot(o.p[0] - c.p[0], o.p[2] - c.p[2]); if (d < 30) this.hit(o, 'sonic', 1, c, c.p); } } else if (level === 2) this.add('SonicCannon', c, { v: 110, up: 1.3, life: 2.6, blast: T.t + .35, target: a }); else this.add('SonicQuake', c, { v: 70, up: 2, rise: 5, life: 5.5, target: a }); }
    else if (level < 3) { c.boost = level === 1 ? 2 : 3.4; c.ram = T.t + c.boost; } else { this.add('TetheredPortal', c, { v: 0, way: c.s + 9, off: c.off, up: .3, life: 2.5 }); c.warp = T.t + 2.2; c.boost = 2.2; }
  }
  /** One of them goes on. */
  fly(S, h) {
    const T = this.T, t = T.t, a = t - S.born, k = KINDS[S.kind], L = T.A.g.L; if (S.target && (S.target.stun && S.target.stun.at < S.born || !T.list.includes(S.target))) S.target = null;
    if (a > S.life || !T.A.D.closed && S.way > L - 3) { if (k === 'HydraBase') this.drones(S); return this.end(S); }
    if (S.v) {
      if (S.ang !== undefined) { S.way += cos(S.ang) * S.v * h; S.off += sin(S.ang) * S.v * h; const q = this.on(S, S.off); if (S.dir === undefined) S.dir = S.ang + atan2(q.tz, q.tx); else S.ang = atan2(sin(S.dir - atan2(q.tz, q.tx)), cos(S.dir - atan2(q.tz, q.tx))); if (abs(S.off) > q.w / 2 + .6) return this.end(S); }
      else {
        let v = S.v; const o = S.target, d = o ? this.gap(S.way, o) : 99; if (k === 'SonicQuake' && d < 14) v = o.v + d - 2; if (k === 'BoltStorm' && a > .5) v = S.by.v + 14; S.way += v * h; const q = this.on(S, S.off), to = (o ? o.off : 0) + (S.side || 0) * min(1, max(0, d) / 8); S.off += clamp(to - S.off, -14 * h, 14 * h); S.off = clamp(S.off, -q.w / 2, q.w / 2); if (S.rise) S.up += (S.rise - S.up) * min(1, h * 2.5); else if (o && d < 9) S.up += (.5 + (o.over > .5 ? o.over : 0) - S.up) * min(1, h * 6);
        if (k === 'HydraBase' && (o && d < 26 || a > 1.6)) { this.drones(S); return this.end(S); }
      }
    }
    if (k === 'BoltStorm') { if (t > S.storm) { const e = this.ahead(S.by.s, 170, [S.by, ...S.had])[0]; if (!e || S.had.length > 7) return a > 3 && this.end(S); S.had.push(e.o); this.hit(e.o, 'bolt', 3, S.by); S.storm = t + .35; } return; }
    if (k === 'SonicCannon' || k === 'SonicQuake') { const quake = k === 'SonicQuake', P = this.spot(S), far = quake ? 16 : 9; if (quake || t > S.blast) { if (!quake) S.blast = t + .35; for (const o of T.list) { if (o === S.by || !o.p || S.had.includes(o)) continue; const x = P.p[0] - o.p[0], z = P.p[2] - o.p[2], d = hypot(x, z); if (d < far && abs(P.p[1] - o.p[1]) < 12) { S.had.push(o); this.hit(o, 'sonic', quake ? 3 : 2, S.by, P.p); } else if (quake && d < 40 && !(o.shield > t)) T.haz.shove(o, x / d * 5 * h, z / d * 5 * h, o.q); } } return; }
    if (!S.v || !/^(Str|Seek|HydraD|Bolt)/.test(k)) return; const P = this.spot(S).p, bolt = S.kind === K('BoltSeek') || S.kind === K('BoltChain');
    for (const o of T.list) { if (o === S.by || !o.p || S.had.includes(o)) continue; const d = hypot(o.p[0] - P[0], o.p[1] + .4 - P[1], o.p[2] - P[2]); if (d > (bolt ? 2 : 1.7)) continue; S.had.push(o); this.hit(o, bolt ? 'bolt' : 'gun', k === 'BoltChain' || k === 'Seekr' ? 2 : k === 'HydraDrone' ? 3 : 1, S.by, P); if (k === 'BoltChain' && --S.hops > 0) { S.target = this.ahead(S.way, 90, S.had)[0]?.o || null; if (S.target) continue; } return this.end(S); }
  }
  /** The big missile falls apart into little ones, one or two for each kart ahead. */
  drones(S) { const l = this.ahead(S.way - 12, 110, [S.by]), n = l.length ? min(8, l.length * 2) : 5; for (let i = 0; i < n; i++) this.add('HydraDrone', S.by, { way: S.way - .3 * i, off: S.off + (i / max(1, n - 1) - .5) * 4, up: S.up, v: 58 + 3 * (i % 3), life: l.length ? 4 : .7 + .1 * i, side: i % 2 ? .6 : -.6, target: l.length ? l[i % l.length].o : null }); }
  end(S) { S.died = this.T.t; }
  /** A hit, unless a shield is up. */
  hit(c, what, level, by) {
    const T = this.T, [move, number, times, hard] = HIT[what]; if (c.shield > T.t || c.warp > T.t || c.ram > T.t && what === 'ram') return false; if (!T.haz.stun(c, move, times[level - 1])) return false; Object.assign(c.stun, { code: what === 'ram' ? number : number + level - 1, at: T.t }); const up = hard[level - 1] / 300; c.stun.is = { ...c.stun.is, brake: up ? SKID : ROLL, least: up ? 0 : 4, flies: !!up }; c.held = null; c.ram = 0; if (up) { c.vy = max(c.vy, 0) + up; c.y += .05; c.free = c.air = true; c.fly = false; } if (by && by !== c && !by.stun) by.act = 'attacksuccess'; return true;
  }
  /** The road under one that flies. */
  on(S, off) { const T = this.T, L = T.A.g.L; return T.road(T.A.D.closed ? S.way : clamp(S.way, 0, L - 1), off); }
  spot(S) { const q = this.on(S, S.off); if (q.gap && S.y0 !== undefined) q.y = S.y0; S.y0 = q.y; const g = atan2(q.tz, q.tx) + (S.ang || 0); return { p: [q.x, q.y + S.up, q.z], f: [cos(g), 0, sin(g)] }; }
  /** Keeps where it was, for its trail. */
  set(S) { const { p, f } = this.spot(S), e = S.h[S.h.length - 1], t = this.T.t; if (e && t - e.t < 1 / 200) return; if (e && S.v) { const d = p.map((v, i) => v - e.p[i]), l = hypot(...d); if (l > .05 && l < 12) f.splice(0, 3, ...d.map(v => v / l)); } S.h.push({ t, p, f }); while (S.h.length > 2 && S.h[1].t < t - 1.4) S.h.shift(); }
  track() { for (const S of this.shots) if (S.died === null) this.set(S); }
  /** What of them shows on the karts. */
  karts() { const T = this.T; return T.list.filter(c => c.p && c.f).map(c => ({ p: c.p, f: c.f, u: c.u, seed: c.i, shield: c.shield > T.t, hit: c.stun?.code || 0, since: c.stun?.code ? T.t - c.stun.at : 0 })); }
  /** On through a portal: along the road, much too fast to steer. Gives how far. */
  tow(c, h) { c.off *= 1 - min(1, h * 3); c.v = min(75, c.v + 90 * h); c.x = null; c.drift = c.slip = c.slipping = 0; if (this.T.t + h >= c.warp) { this.add('TetheredPortal', c, { v: 0, way: c.s + 2, off: c.off, up: .3, life: 1.2 }); c.v = this.T.pace.top; c.warp = 0; } return c.v * h; }
}
/** Where it was at a time: { p, f, u }. */
function at(S, u) { const h = S.h; let i = h.length - 1; if (i < 0) return null; while (i > 0 && h[i].t > u) i--; const a = h[i], b = h[i + 1] || a, k = b === a ? 0 : clamp((u - a.t) / (b.t - a.t || 1), 0, 1), p = a.p.map((v, j) => v + (b.p[j] - v) * k), f = a.f, x = hypot(f[0], f[2]) || 1; return { p, f, u: [-f[0] * f[1] / x, x, -f[2] * f[1] / x] }; }
