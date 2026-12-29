// Test karts: they drive the open track in the editor, the first one with the player's own kart and character. How everybody looks and
// sits comes from the newest race the launcher has a replay of, and the others also from the one with the most racers. They drive as fast as
// karts of the chosen class do in the game (pace.js), drift, boost, and use what stands on the track: boost pads, pickups, ramps, launchers, things to knock over.
import { Replay, STATE, NSTATE } from './replay.js';
import { Cars, Res } from './cars.js';
import * as M from './doc.js';
import { matrix } from './gl.js';
import { speeds, limits, push, lap, BOOST, BRAKE } from './pace.js';
import { effects, wheels, follow, chase, MARKS } from './fx.js';
const { hypot, sin, cos, atan2, sqrt, min, max, abs, sign, round, floor, ceil, PI } = Math, clamp = M.clamp, mod = M.mod, mix = M.mix, AT = NSTATE, ONE = 4096, TURN = 16384, G = 29, WHEEL = .2, HUB = .022; // (a wheel's size, and how far above the kart's own middle its hub is, as in races)
/** What a prop does with karts. */
const USE = k => { const b = k.behaviour || '', c = k.cat || ''; return /^BoostPad/.test(b) ? 'pad' : b === 'Pickup' ? 'pick' : b === 'Launcher' ? 'launch' : /Ramps$|Platforms$/.test(c) ? 'deck' : b === 'Breakable' || /Smack|Barrel/.test(c) ? 'smack' : ''; };
/** Seconds until a pickup is back (from races), and until something knocked over is. */
const PICKED = 2, KNOCKED = 9;

export class TestKarts {
  constructor(A) { this.A = A; this.list = []; this.use = null; this.ramps = new Set(); this.n = 0; this.t = 0; this.gone = new Map(); }
  /** How many drive; 0 for none. */
  async want(n) {
    const { A } = this; this.n = n; if (!n) { this.list = []; this.quiet(); return; } if (!this.src) this.src = this.read(); let q; try { q = await this.src; } catch (e) { this.src = null; this.n = 0; this.list = []; this.quiet(); throw e; }
    if (this.n !== n) return; const me = q.racers.find(r => r?.type === 1) || q.racers.find(Boolean), rest = q.racers.filter(r => r && r !== me), who = Array.from({ length: n }, (_, i) => !i || !rest.length ? me : rest[(i - 1) % rest.length]);
    this.res ||= new Res(A.gl); this.res.track = id => A.game.texture(id, A.game.packOf(A.D.theme)).catch(() => null); this.cars = new Cars(A.gl, this.res, { racers: who, pictures: q.pictures });
    this.list = who.map((r, i) => { const w = q.ways.get(r), copy = f => ({ r, n: r.n, v: f.slice() }), k = this.list[i]; return { i, r, name: !i ? A.game.info.player || r.name : tidy(r.name) + (i > rest.length && rest.length ? ' ' + Math.ceil(i / rest.length) : ''), w, a: copy(w.on), b: copy(w.right), hist: [], ...(k ? { set: true, way: k.way, v: k.v, from: k.from, last: k.last, best: k.best, laps: k.laps } : { set: false, way: 0, v: 0 }), s: k?.s ?? 0, off: k?.off ?? 0, y: null, vy: 0, spin: 0, turn: 0, slip: 0, drift: 0, charge: 0, boost: 0, pads: 0 }; }); await this.cars.load(); A.V.paint();
  }
  /** The newest replay for the player, and with fewer than seven others in it, the one with the most racers for the rest. */
  async read() {
    const q = await this.one('newest'), key = r => tidy(r.name); if (q.racers.length < 8) try { const p = await this.one('fullest'), has = new Set(q.racers.map(key)); for (const r of p.racers) if (r.type !== 1 && !has.has(key(r))) { has.add(key(r)); q.racers.push(r); q.ways.set(r, p.ways.get(r)); } for (const [k, v] of p.pictures) if (!q.pictures.has(k)) q.pictures.set(k, v); } catch { /* (then some drive twice) */ } return q;
  }
  /** Who raced in a replay, and for each a frame going straight on, one turning left and one turning right. */
  async one(file) {
    const r = await fetch('/api/replay?file=' + file); if (!r.ok) throw new Error('Test karts look like the ones in your last race. Finish a race in the game first, with Replays on.'); const q = await Replay.open(await r.arrayBuffer(), null, true); q.ways = new Map(); q.racers.forEach((r, i) => { if (r) r.pipes = q.info?.racers?.[i]?.pipes; }); const n = q.blocks.length, l = await Promise.all([.25, .45, .65, .85].map(f => q.block(min(n - 1, Math.floor(n * f)))));
    for (const r of q.racers) if (r) { let on, left, right, best = [1e9, 0, 0]; for (const b of l) { const c = b.racers.find(x => x.r === r); if (!c) continue; const F = b.t.length, p = (f, k) => c.v[f * c.n + k];
      for (let f = 8; f < F - 8; f += 4) { if (!p(f, 0) || p(f, STATE.flags) & 15) continue; const d = k => [p(f + k, AT) - p(f + k - 8, AT), p(f + k, AT + 1) - p(f + k - 8, AT + 1)], [x, y] = d(0), [z, w] = d(8), v = hypot(x, y), u = hypot(z, w); if (v < 4096 * .8 || u < 4096 * .8 || v > 4096 * 9) continue; const t = (x * w - y * z) / (v * u), row = () => c.v.slice(f * c.n, (f + 1) * c.n); if (abs(t) < best[0]) { best[0] = abs(t); on = row(); } if (t > best[1] && t < .2) { best[1] = t; left = row(); } if (t < best[2] && t > -.2) { best[2] = t; right = row(); } } }
      if (!on) { const c = l[0].racers.find(x => x.r === r); if (c) on = c.v.slice(0, c.n); } if (on) q.ways.set(r, { on, left: left || on, right: right || on }); }
    q.racers = q.racers.filter(r => q.ways.has(r)); if (!q.racers.length) throw new Error('Your last replay has no karts in it.'); return q;
  }
  /** Somewhere on the road: d metres round the lap, off metres to the right, on the surface that is drawn. */
  road(d, off = 0) {
    const g = this.A.g, a = M.atS(g, d), b = g.S[g.wrap(a.i + 1)], t = clamp((mod(d, g.L) - a.s) / (a.d || 1), 0, 1), f = k => mix(a[k], b[k], t), tx = f('tx'), tz = f('tz'), l = hypot(tx, tz) || 1, to = b.seg === a.seg && b.t > a.t ? b.t : 1, [x, y, z] = g.on(a.seg, a.i === g.M - 1 && !g.d.closed ? 1 : mix(a.t, to, t), off);
    const skin = this.skin(a.seg), low = skin === null ? this.A.land.at(x, z) : 0, gap = skin === null && low < y - 2.5; /* (some roads are only ground) */ return { x, y: skin === null ? gap ? y : low : y + skin, z, gap, bare: skin === null, tx: tx / l, tz: tz / l, w: f('w'), b: f('b'), k: f('ks') };
  }
  /** How far the surface of a part of the road lies above its own line, a few centimetres for some styles, or null where nothing is drawn (a jump). */
  skin(i) {
    if (this.skins?.of !== this.A.pcs) this.skins = Object.assign([], { of: this.A.pcs }); let h = this.skins[i]; if (h !== undefined) return h; h = null; let wait = false; for (const q of this.A.pcs?.[i] || []) { const p = this.A.game.pieces.byId.get(q.part); if (!p) continue; if (!p.src) { wait = true; continue; } if (p.face === undefined) p.face = face(p.src); if (p.face !== null) h = max(h ?? -9, p.face); }
    if (wait) return 0; return this.skins[i] = h;
  }
  /** Where the road goes on after a jump, metres from here. */
  over(c) { let d = 0; while (d < 160 && this.road(c.way + d, c.off).gap) d += 2; return d + 3; }
  /** What is under a kart at a place: the road, or a ramp on it that isn't too high to drive onto. */
  under(q, from) {
    let y = q.y; for (const d of this.decks || []) { const T = d.T; for (let i = 0; i < T.length; i += 9) {
      const D = (T[i + 5] - T[i + 8]) * (T[i] - T[i + 6]) + (T[i + 6] - T[i + 3]) * (T[i + 2] - T[i + 8]); if (abs(D) < 1e-9) continue; const u = ((T[i + 5] - T[i + 8]) * (q.x - T[i + 6]) + (T[i + 6] - T[i + 3]) * (q.z - T[i + 8])) / D; if (u < 0 || u > 1) continue;
      const v = ((T[i + 8] - T[i + 2]) * (q.x - T[i + 6]) + (T[i] - T[i + 6]) * (q.z - T[i + 8])) / D; if (v < 0 || u + v > 1) continue; const h = u * T[i + 1] + v * T[i + 4] + (1 - u - v) * T[i + 7]; if (h > y && h < from + .7) y = h; } } return y;
  }
  /** What stands on the track that karts use, looked up again now and then since it can be edited while they drive. */
  things() {
    const { A } = this, now = performance.now(); if (this.use && now - this.looked < 500) return; this.looked = now; this.use = []; const ramps = new Set();
    for (const p of A.D.props) { const k = p.kind || A.game.kind(p.type); if (!k || k.group) continue; k.use ??= USE(k); if (!k.use) continue; const r = A.g.M > 4 ? M.nearRoad(A.g, p.x, p.z) : null, b = A.scene.box(k), size = hypot(b[3] - b[0], b[4] - b[1]) / 2 * p.s; if (!r || r.dist > r.s.w / 2 + size + 1) continue; if (k.use === 'smack' && size > 2.5) continue;
      if (k.use === 'deck') ramps.add(p); else { const m = new Float32Array(12); matrix(m, 0, p, p.y); this.use.push({ p, k, use: k.use, m, b, size }); } }
    this.ramps = ramps;
  }
  /** Everybody goes on by dt seconds. */
  step(dt) {
    const { A } = this, g = A.g, L = g?.L; if (!this.list.length || !this.cars || !(L > 40) || g.M < 5) { this.quiet(); return; } if (this.paused) dt = 0;
    if (g !== this.g) { this.g = g; const k = g.S.reduce((a, q) => a + q.x * 1.31 + q.z * 1.73 + q.h * 2.17 + q.b + q.w, 0) + (A.D.closed ? .5 : 0); if (k !== this.shape) { if (this.shape !== undefined) this.forget(); this.shape = k; this.lim = null; } }
    const cls = A.set.kclass, skill = A.set.kskill; if (!this.lim || this.for !== cls + '.' + skill) { this.for = cls + '.' + skill; this.pace = speeds(cls, skill); this.lim = limits(g, this.pace); this.guess = lap(g, cls, skill); }
    this.things(); this.decks = this.ramps.size ? A.scene.decks(this.ramps) : null; const n = max(1, ceil(dt * 90)), h = dt / n; for (let k = 0; k < n; k++) { this.t += h; this.list.forEach((c, i) => this.drive(c, i, h)); }
    for (const c of this.list) { this.put(c); c.hist.push({ t: this.t, x: c.p[0], y: c.p[1], z: c.p[2], f: c.f, u: c.u, g: (c.drift && !c.air ? 1 : 0) | (c.scrape > 0 ? 4 : 0), side: c.side || 1, air: c.air, fire: c.boost > 0 ? 1 : 0, v: c.v }); while (c.hist.length > 2 && c.hist[0].t < this.t - MARKS - .5) c.hist.shift(); }
    this.fly(dt); const block = k => ({ block: { racers: this.list.map(c => c[k]) }, f: 0 }); this.cars.show(block('a'), block('b'), 0); this.lean();
  }
  drive(c, i, h) {
    const { A } = this, g = A.g, L = g.L, loop = A.D.closed, P = this.pace, set = A.set, many = this.list.length;
    if (!c.set) { c.way = loop ? set.kstart === 'spread' ? L * (1 - (i + 1) / many) + 1 : -6 - 5 * i : max(2, 30 - 4 * i); c.v = 0; c.set = true; c.y = null; c.from = loop && set.kstart === 'spread' ? null : this.t; c.last = 0; c.best = 0; c.laps = 0; c.hist = []; c.boost = c.charge = c.drift = c.slip = c.turn = 0; }
    c.s = loop ? mod(c.way, L) : clamp(c.way, 0, L - 1); const p = this.road(c.s), at = M.atS(g, c.s), lim = min(this.lim[at.i] * 1.03, mix(this.lim[at.i], this.lim[g.wrap(at.i + 1)], clamp((c.s - at.s) / (at.d || 1), 0, 1))) * (1 - .008 * i), top = (c.boost > 0 ? P.burst : P.top) * (1 - .012 * i);
    // as fast as the bends ahead allow, on a line that cuts them, not into whoever is in front
    let v = min(top, lim); const front = this.list.find(o => o !== c && abs(o.off - c.off) < 1.3 && mod(o.s - c.s, L) < 3.4 && mod(o.s - c.s, L) > 0); if (front) v = min(v, front.v * .97); if (!c.fly) c.v = c.v > v ? max(v, c.v - BRAKE * 1.4 * h) : min(v, c.v + (c.boost > 0 ? 19 : push(c.v, top)) * h);
    const was = c.way, d = c.v * h / clamp(1 - p.k * c.off, .6, 1.5); c.way += d; if (loop) { const a = floor(was / L), b = floor(c.way / L); if (b > a) { const t = this.t - (c.way - b * L) / max(.01, d) * h; if (b > 0) this.done(c, t); c.from ??= t; if (b > 0) c.from = t; } } else if (c.way > L - 4) { this.done(c, this.t); c.way = 2; c.from = this.t; c.y = null; c.v = 0; c.boost = c.drift = 0; c.hist = []; }
    c.s = loop ? mod(c.way, L) : min(L - 1, c.way); const n = this.road(loop ? c.s + 14 : min(L - 1, c.s + 14)), room = max(0, p.w / 2 - 1.6), lane = ((i % 3) - (many > 1 ? 1 : 0)) * min(1.7, room * .45) * (i % 2 ? 1 : .8); c.off += (clamp(lane + sign(n.k) * min(1, abs(n.k) * 40) * room * .5, -room, room) - c.off) * min(1, h * 1.4);
    // drifts through what is tight enough for its speed, which fills up the next boost
    const q = this.road(c.s, c.off), hard = abs(n.k * .5 + q.k * .5) * c.v * c.v / P.grip, want = set.kdrift && !c.air && c.v > 13 && hard > (c.drift ? .5 : .85); c.hold = want === !!c.drift ? 0 : (c.hold || 0) + h; if (c.hold > (c.drift ? .22 : .08)) { c.drift = want ? sign(n.k + q.k) || 1 : 0; c.hold = 0; } if (c.drift && !c.air) c.charge = min(2, c.charge + h);
    c.boost = max(0, c.boost - h); if (set.kboost && c.charge > 1.5 && !c.drift && !c.boost && !c.air && hard < .2 && P.burst > P.top && lim > P.top * .98) { c.boost = BOOST.time / 2; c.charge = 0; }
    this.touch(c, q); c.scrape = max(0, (c.scrape || 0) - h);
    // up and down: karts are held to the road over crests, but fly off ramps and launchers
    if (c.y === null) { c.y = q.y; c.vy = 0; c.free = c.fly = false; } // (over a hole in the road the way was made with a launcher or a ramp in front of it: they fly to the other side)
    if (q.gap && (!c.fly || c.vy < 0 && c.y < q.y)) { const d = this.over(c), T = max(.2, d / max(8, c.v)), to = this.road(c.way + d, c.off); c.v = max(8, c.v); c.vy = (to.y + .1 - c.y) / T + 9.81 * T / 2; c.fly = c.air = true; c.drift = 0; }
    const y = q.gap ? -1e4 : this.under(q, c.y), deck = y > q.y + .02, way = loop || c.s < L - 3 ? 1.6 : -1.6, e = this.road(c.s + (deck ? -1 : way), c.off), slope = deck ? clamp(y - this.under(e, c.y), -1.2, 1.2) : (e.y - q.y) / way; if (!c.air && c.deck && c.y - y > .1) c.free = true;
    c.vy -= (c.fly ? 9.81 : !c.free && c.y - y < .7 ? 3 * G : G) * h; c.y += c.vy * h; c.air = c.y > y + .06; if (c.y <= y) { if (c.vy < -9) c.scrape = .12; c.y = y; c.free = c.fly = false; c.deck = deck; c.vy = max(c.vy, slope * c.v); if (deck) c.vy = slope * c.v; }
    // the way it looks: along the road, far out in a drift, leaning with the road
    const bend = clamp(q.k * 9 + c.drift * .7, -1, 1); c.turn += (bend - c.turn) * min(1, h * 7); c.slip += ((c.drift ? c.drift * clamp(.3 + hard * .3, .3, .72) : clamp(q.k * c.v * .4, -.16, .16)) - c.slip) * min(1, h * (c.drift ? 6 : 4.5)); c.spin = mod(c.spin + c.v * h / WHEEL, 2 * PI);
    const rise = c.air ? clamp(c.vy / max(8, c.v), -.5, .5) * .5 : slope; c.lie = c.lie === undefined || !c.hist.length ? rise : c.lie + (rise - c.lie) * min(1, h * 14); const a = atan2(q.tz, q.tx) + c.slip, across = c.air ? 0 : -Math.tan(q.b * M.RAD), dot = cos(c.slip), dip = sin(c.slip); // (turned out of its way it climbs less and tilts more)
    let f = [cos(a), c.lie * dot + across * dip, sin(a)]; const lf = hypot(...f); f = f.map(v => v / lf); const s = [-sin(a), across * dot - c.lie * dip, cos(a)], ls = hypot(...s), r = s.map(v => v / ls), u = [r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]], lu = hypot(...u) || 1; c.f = f; c.u = u.map(v => v / lu); c.q = q; c.over = c.y - q.y; c.p = [q.x, c.y + (q.bare || c.deck ? 0 : A.scene.lift ?? .14), q.z];
  }
  /** A lap is over at t. */
  done(c, t) { if (c.from === null || c.from === undefined) return; c.last = t - c.from; c.laps++; if (!c.best || c.last < c.best) c.best = c.last; }
  /** Times that are no longer worth anything, since the road is another one now. */
  forget() { for (const c of this.list) { c.from = null; c.last = c.best = c.laps = 0; } }
  /** What a kart runs into. */
  touch(c, q) {
    for (const o of this.use) {
      const p = o.p, dx = q.x - p.x, dz = q.z - p.z, R = o.size + 1.2; if (dx * dx + dz * dz > R * R) continue; const dy = c.y === null ? 0 : c.y - p.y, m = o.m, k = p.s * p.s, l = [0, 1, 2].map(j => (m[j] * dx + m[4 + j] * dy + m[8 + j] * dz) / k), b = o.b, e = .35 / p.s; if (o.use === 'smack' ? abs(dy) > 2 || dx * dx + dz * dz > (o.size + .55) ** 2 : l[0] < b[0] - e || l[0] > b[3] + e || l[1] < b[1] - e || l[1] > b[4] + e || l[2] < b[2] - 1 || l[2] > b[5] + 1) continue;
      if (o.use === 'pad') { if (!c.air) c.boost = BOOST.time; } else if (o.use === 'pick') { if (!this.gone.has(p)) this.gone.set(p, { until: this.t + PICKED }); }
      else if (o.use === 'launch') { const x = [m[0], m[8]], n = hypot(...x) || 1; if (c.air || c.fly || !c.f || (x[0] * c.f[0] + x[1] * c.f[2]) / n < .5) continue; const val = s => +this.A.game.value(p, o.k, s) || 0, H = max(1, val('MaxHeight')), T = 2 * sqrt(2 * H / 9.81); c.vy = sqrt(2 * 9.81 * H); c.y += .1; c.air = true; c.fly = true; c.drift = 0; c.v = max(8, val('LandingX') / T); }
      else if (!this.gone.has(p)) { const v = c.v * .55 + 2, side = sign(dx * -q.tz + dz * q.tx) || 1; c.scrape = .15; c.side = -side; c.v *= .97; const mid = [0, 4, 8].map(r => m[r] * (b[0] + b[3]) / 2 + m[r + 1] * (b[1] + b[4]) / 2 + m[r + 2] * (b[2] + b[5]) / 2 + m[r + 3]); this.gone.set(p, { until: this.t + KNOCKED, m: m.slice(), at: mid, mid: mid.slice(), v: [q.tx * v + q.tz * side * 3, 3.5 + v * .12, q.tz * v - q.tx * side * 3], ax: [q.tz, 0, -q.tx], turn: 0, spin: -(5 + v * .3), low: min(o.size, (b[5] - b[2]) / 2 * p.s) * .6 }); }
    }
  }
  /** Things that were knocked over fly and roll until they lie still, and are back a while later, like pickups. */
  fly(dt) {
    const now = new Map(); for (const [p, o] of this.gone) {
      if (this.t > o.until || !this.A.D.props.includes(p)) { this.gone.delete(p); continue; } if (!o.m) { now.set(p, null); continue; } if (o.until - this.t < KNOCKED - 5) { now.set(p, null); continue; }
      if (dt && !o.still) { o.v[1] -= 14 * dt; for (let i = 0; i < 3; i++) o.at[i] += o.v[i] * dt; o.turn += o.spin * dt; const y = this.A.V.floor(o.at[0], o.at[2]) + o.low; if (o.at[1] < y) { o.at[1] = y; o.v[1] = abs(o.v[1]) * .38; if (o.v[1] < .8) o.v[1] = 0; o.v[0] *= .72; o.v[2] *= .72; o.spin *= .7; if (hypot(...o.v) < .4) o.still = true; } }
      const [x, y, z] = o.ax, a = cos(o.turn), s = sin(o.turn), k = 1 - a, R = [k * x * x + a, k * x * y - s * z, k * x * z + s * y, k * x * y + s * z, k * y * y + a, k * y * z - s * x, k * x * z - s * y, k * y * z + s * x, k * z * z + a], m = o.m, w = new Float32Array(12), d = [m[3] - o.mid[0], m[7] - o.mid[1], m[11] - o.mid[2]];
      for (let r = 0; r < 3; r++) { for (let j = 0; j < 3; j++) w[4 * r + j] = R[3 * r] * m[j] + R[3 * r + 1] * m[4 + j] + R[3 * r + 2] * m[8 + j]; w[4 * r + 3] = o.at[r] + R[3 * r] * d[0] + R[3 * r + 1] * d[1] + R[3 * r + 2] * d[2]; } now.set(p, w);
    }
    this.A.scene.stir(now);
  }
  /** Nobody drives (any more): everything back in its place. */
  quiet() { this.A.gl.actors = []; this.gone.clear(); this.A.scene?.stir(null); this.at = null; }
  /** Where a kart was at t, or null. */
  was(c, t) { const h = c.hist; let l = 0, r = h.length - 1; if (r < 0 || t < h[0].t - .02) return null; while (l < r) { const m = l + r + 1 >> 1; h[m].t <= t ? l = m : r = m - 1; } const a = h[l], b = h[l + 1]; if (!b || hypot(a.x - b.x, a.z - b.z) > 6) return a; const k = clamp((t - a.t) / (b.t - a.t || 1), 0, 1), f = i => ['x', 'y', 'z'].includes(i) ? mix(a[i], b[i], k) : a[i].map((v, j) => mix(v, b[i][j], k)); return { ...a, x: f('x'), y: f('y'), z: f('z'), f: f('f'), u: f('u') }; }
  /** Flames, smoke, sparks and tyre marks of everybody near enough to see them. */
  around(eye, fov) {
    const out = { fire: [], smoke: [], marks: [] }; this.list.forEach((c, i) => {
      if (!c.hist.length) return; const p = c.hist.at(-1), near = hypot(p.x - eye[0], p.y - eye[1], p.z - eye[2]) * fov; if (near > 110) return; const car = this.cars.cars[i], end = c.hist.length - 1; let trail = null; if (near < 80) { trail = []; for (let j = 0; j <= end; j += j > end - 6 ? 1 : 3) trail.push(c.hist[j].g & 1 ? [c.hist[j].t, c.hist[j]] : null); }
      effects(out, { seed: i, p, four: wheels(p, car?.on ? car.nodes : null), pipes: c.r.pipes, burn: c.boost > 0, start: c.hist[0].t, trail, side: t => this.was(c, t)?.side || 1, at: t => { const q = this.was(c, t); return q && q.g ? [q, q.g] : null; } }, this.t, eye);
    }); return out;
  }
  /** The game's view of one of them. */
  camera(i) { const c = this.list[i] || this.list[0]; if (!c?.hist.length) return null; const get = i => { const q = this.was(c, this.t + i / 30); return q && { ...q, drift: q.g & 1 }; }; return chase(follow(get, i => get(i)?.v || 0), c.hist.at(-1)); }
  /** Writes a kart's place into its two frames, and turns its wheels. */
  put(c) {
    const to = v => [v[0], -v[2], v[1]], f = to(c.f), u = to(c.u), y = [u[1] * f[2] - u[2] * f[1], u[2] * f[0] - u[0] * f[2], u[0] * f[1] - u[1] * f[0]], q = quat(f, y, u), k = abs(c.turn), from = c.w.on, side = c.turn > 0 ? c.w.right : c.w.left, a = c.a.v, p = to(c.p);
    // straight on and turning, mixed by how much it turns; the places and turns of all parts are whole numbers
    a.set(from); const mixq = (o, w) => { const s = from[o] * side[o] + from[o + 1] * side[o + 1] + from[o + 2] * side[o + 2] + from[o + 3] * side[o + 3] < 0 ? -w : w; for (let j = 0; j < 4; j++) a[o + j] = round(from[o + j] * (1 - w) + side[o + j] * s); };
    for (let n = 6; n < 11; n++) mixq(AT + 8 * n + 3, k); for (let o = AT + 88; o + 7 <= a.length; o += 7) { for (let j = 0; j < 3; j++) a[o + j] = round(from[o + j] * (1 - k) + side[o + j] * k); mixq(o + 3, k); }
    for (let j = 0; j < 3; j++) a[AT + j] = round((p[j] + u[j] * (WHEEL - HUB)) * ONE); for (let j = 0; j < 4; j++) a[AT + 3 + j] = round(q[j] * TURN); a[AT + 7] = from[AT + 7] || ONE; a[0] = 1; a[STATE.gas] = -100;
    // every wheel stands on the road under it, as far as its spring lets it; in the air they hang
    for (let w = 2; w < 6; w++) {
      const o = AT + 8 * w, x = from[o] / ONE, l = from[o + 1] / ONE, d = [0, 1, 2].map(j => c.f[j] * x + (c.u[(j + 1) % 3] * c.f[(j + 2) % 3] - c.u[(j + 2) % 3] * c.f[(j + 1) % 3]) * l), R = c.q; let drop = -.05;
      if (!c.air) { const t = this.road(clamp(c.s + d[0] * R.tx + d[2] * R.tz, this.A.D.closed ? -9 : 0, this.A.g.L + (this.A.D.closed ? 9 : -1)), c.off - d[0] * R.tz + d[2] * R.tx); drop = clamp((c.deck ? 0 : t.y - (c.q.y + d[1])) * c.u[1], -.1, .1); }
      a[o + 2] = round((HUB + drop) * ONE); const z = from[o] > 0 ? c.slip * .8 - c.turn * .42 : 0, r = times([0, 0, sin(z / 2), cos(z / 2)], [0, sin(c.spin / 2), 0, cos(c.spin / 2)]), m = [0, 1, 2, 3].map(j => from[o + 3 + j]), n = hypot(...m) || 1, t = times(r, m.map(v => v / n)); for (let j = 0; j < 4; j++) a[o + 3 + j] = round(t[j] * TURN);
    }
    c.b.v = a;
  }
  lean() { const far = c => c.laps * 1e6 + c.way; this.at = this.list.map(c => ({ name: c.name, x: c.p[0], y: c.p[1], z: c.p[2], first: !c.i, i: c.i })); this.order = [...this.list].sort((a, b) => far(b) - far(a)); }
  /** Where a kart is round the lap, 0 to 1, and putting everybody somewhere else, which ends the laps they were on. */
  far(i = 0) { const c = this.list[i]; return c && this.A.g?.L ? c.s / this.A.g.L : 0; }
  jump(f, i = 0) { const L = this.A.g?.L || 1, by = f * L - (this.list[i]?.s || 0); for (const c of this.list) { c.way = this.A.D.closed ? c.way + by : clamp(c.way + by, 0, L - 5); c.from = null; c.y = null; c.hist = []; c.boost = c.drift = 0; } }
  start() { this.t = 0; this.gone.clear(); for (const c of this.list) c.set = false; }
}
/** The height of a road piece's surface, or null if it has none. */
function face(src) {
  const l = []; for (const x of [-6, -3, .1, 3, 6]) for (const y of [2, 6, 10, 14, 18]) { let b = null; for (const m of src.meshes) { const P = m.pos, I = m.index; for (let k = 0; k < I.length; k += 3) { const a = 3 * I[k], c = 3 * I[k + 1], d = 3 * I[k + 2], D = (P[c + 1] - P[d + 1]) * (P[a] - P[d]) + (P[d] - P[c]) * (P[a + 1] - P[d + 1]); if (abs(D) < 1e-9) continue; const u = ((P[c + 1] - P[d + 1]) * (x - P[d]) + (P[d] - P[c]) * (y - P[d + 1])) / D, v = ((P[d + 1] - P[a + 1]) * (x - P[d]) + (P[a] - P[d]) * (y - P[d + 1])) / D; if (u < 0 || v < 0 || u + v > 1) continue; const h = u * P[a + 2] + v * P[c + 2] + (1 - u - v) * P[d + 2]; if (abs(h) < .5 && (b === null || h > b)) b = h; } } if (b !== null) l.push(b); }
  return l.length < 6 ? null : l.sort((a, b) => a - b)[l.length * .75 | 0];
}
const tidy = n => String(n || '').replace(/^T\d+_/, '').replace(/([a-z])([A-Z0-9])/g, '$1 $2').replace(/_/g, ' ');
const times = (a, b) => [a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0], a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]];
/** The turn whose axes are these three. */
function quat(x, y, z) {
  const t = x[0] + y[1] + z[2]; let q; if (t > 0) { const s = sqrt(t + 1) * 2; q = [(y[2] - z[1]) / s, (z[0] - x[2]) / s, (x[1] - y[0]) / s, s / 4]; } else if (x[0] > y[1] && x[0] > z[2]) { const s = sqrt(1 + x[0] - y[1] - z[2]) * 2; q = [s / 4, (y[0] + x[1]) / s, (z[0] + x[2]) / s, (y[2] - z[1]) / s]; } else if (y[1] > z[2]) { const s = sqrt(1 + y[1] - x[0] - z[2]) * 2; q = [(y[0] + x[1]) / s, s / 4, (z[1] + y[2]) / s, (z[0] - x[2]) / s]; } else { const s = sqrt(1 + z[2] - x[0] - y[1]) * 2; q = [(z[0] + x[2]) / s, (z[1] + y[2]) / s, s / 4, (x[1] - y[0]) / s]; }
  const l = hypot(...q); return q.map(v => v / l);
}
