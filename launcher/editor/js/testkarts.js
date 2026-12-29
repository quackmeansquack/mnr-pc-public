// Test karts: they drive the open track in the editor, the first one with the player's own kart and character. How everybody looks and
// sits comes from the newest race the launcher has a replay of, and the others also from the one with the most racers. They drive as fast as
// karts of the chosen class do in the game (pace.js), steer like the game's racers (driver.js), drift, boost, and use what stands on the track: boost pads, pickups, ramps, launchers, things to knock over; what moves on it hits them (hazards.js), and so do the weapons they pick up (arms.js).
// The drivers move by the game's own rules (acting.js): they steer, lean, look round, boost, jump, land, do stunts and greet or scold whoever they pass.
import { Replay, STATE, NSTATE } from './replay.js';
import { Cars, Res } from './cars.js';
import * as M from './doc.js';
import { get } from './game.js';
import { matrix } from './gl.js';
import { speeds, limits, lap, BOOST } from './pace.js';
import { line, fresh, drive, sway } from './driver.js';
import { readActing, Acting } from './acting.js';
import { readParts, Faces } from './faces.js';
import { effects, wheels, follow, chase, rnd, MARKS } from './fx.js';
import { Hazards } from './hazards.js';
import { Arms } from './arms.js';
import { WeaponFx } from './weapons.js';
import { blinks, LIFE } from './burst.js';
const { hypot, sin, cos, atan2, sqrt, min, max, abs, sign, round, floor, ceil, PI } = Math, clamp = M.clamp, mod = M.mod, mix = M.mix, AT = NSTATE, ONE = 4096, TURN = 16384, G = 29, WHEEL = .2; // (a wheel's size)
/** What a prop does with karts. */
const USE = k => { const b = k.behaviour || '', c = k.cat || ''; return /^BoostPad/.test(b) ? 'pad' : b === 'Pickup' ? 'pick' : b === 'Launcher' ? 'launch' : /Ramps$|Platforms$/.test(c) ? 'deck' : b === 'Breakable' || /Smack|Barrel/.test(c) ? 'smack' : ''; };
/** Seconds until a pickup is back (from races), and until something knocked over is. */
const PICKED = 2, KNOCKED = 9;
/** Seconds the loose parts of a kart take from one stretch of its race into the next, and how long they stay with one at least. */
const OVER = .45, STAY = 1.5;
/** A jump that takes this many seconds is long enough for a stunt, which is over again this long before the ground. */
const STUNT = 1.1, READY = .5;

export class TestKarts {
  constructor(A) { this.A = A; this.list = []; this.use = null; this.ramps = new Set(); this.n = 0; this.t = 0; this.gone = new Map(); this.haz = new Hazards(this); this.arms = new Arms(this); this.deckWas = new Map(); }
  /** How many drive; 0 for none. */
  async want(n) {
    const { A } = this; this.n = n; if (!n) { this.list = []; this.quiet(); return; } if (!this.src) this.src = this.read(); let q; try { q = await this.src; } catch (e) { this.src = null; this.n = 0; this.list = []; this.quiet(); throw e; }
    if (this.n !== n) return; const me = q.racers.find(r => r?.type === 1) || q.racers.find(Boolean), rest = q.racers.filter(r => r && r !== me), who = Array.from({ length: n }, (_, i) => !i || !rest.length ? me : rest[(i - 1) % rest.length]);
    this.res ||= new Res(A.gl); this.res.track = id => A.game.texture(id, A.game.packOf(A.D.theme)).catch(() => null); this.cars = new Cars(A.gl, this.res, { racers: who, pictures: q.pictures }); (this.fx ||= new WeaponFx(A.gl, this.res)).load().then(() => A.V.paint());
    this.list = who.map((r, i) => { const w = q.ways.get(r), k = this.list[i]; return { i, r, name: !i ? A.game.info.player || r.name : tidy(r.name) + (i > rest.length && rest.length ? ' ' + Math.ceil(i / rest.length) : ''), w, a: { r, n: r.n, v: w.on.slice() }, hist: [], ...fresh(), play: null, old: null, mix: 0, picked: 0, ...(k ? { set: true, way: k.way, v: k.v, from: k.from, last: k.last, best: k.best, laps: k.laps } : { set: false, way: 0, v: 0 }), s: k?.s ?? 0, off: k?.off ?? 0, y: null, vy: 0, spin: i, charge: 0, boost: 0, pads: 0 }; }); this.parts ||= get('/game/GLOBAL-KART/PARTS.BIN').then(readParts).catch(e => { this.parts = null; console.warn('Drivers keep one face', e); }); const parts = await this.parts; if (this.n !== n) return; if (parts) this.cars.faces = new Faces(this.res, parts); await this.cars.load(); this.acting ||= readActing(get).catch(e => { this.acting = null; console.warn('Drivers sit still', e); }); const rules = await this.acting; if (this.n !== n) return; if (rules) for (const c of this.list) if (c.r.pose?.kart?.bones && c.r.pose.driver?.bones) c.acts = new Acting(rules, c.r.pose, c.i > 0); A.V.paint();
  }
  /** The newest replay for the player, and with fewer than seven others in it, the one with the most racers for the rest. */
  async read() {
    const q = await this.one('newest'), key = r => tidy(r.name); if (q.racers.length < 8) try { const p = await this.one('fullest'), has = new Set(q.racers.map(key)); for (const r of p.racers) if (r.type !== 1 && !has.has(key(r))) { has.add(key(r)); q.racers.push(r); q.ways.set(r, p.ways.get(r)); } for (const [k, v] of p.pictures) if (!q.pictures.has(k)) q.pictures.set(k, v); } catch { /* (then some drive twice) */ } return q;
  }
  /** Who raced in a replay, and for each how it sits on its wheels and stretches of how the loose parts of its kart shook. */
  async one(file) {
    const r = await fetch('/api/replay?file=' + file); if (!r.ok) throw new Error('Test karts look like the ones in your last race. Finish a race in the game first, with Replays on.'); const q = await Replay.open(await r.arrayBuffer(), null, true); q.ways = new Map(); q.racers.forEach((r, i) => { if (r) r.pipes = q.info?.racers?.[i]?.pipes; }); const n = q.blocks.length;
    // (a few long runs rather than many short ones, so that they seldom have to change from one to another)
    const got = new Map(), RUN = 4, starts = [...new Set([.1, .32, .54, .76].map(k => clamp(floor(n * k), 0, max(0, n - RUN))))].filter((v, i, l) => !i || v >= l[i - 1] + RUN); for (const s of starts) {
      const run = []; for (let i = s; i < min(n, s + RUN); i++) run.push(await q.block(i)); for (const [k, first] of run[0].racers.entries()) { const r = first?.r; if (!r) continue; let e = 1; while (e < run.length && run[e].racers[k]?.r === r) e++; const F = run.slice(0, e), v = new Int32Array(F.reduce((a, b) => a + b.racers[k].v.length, 0)), at = []; let o = 0; for (const b of F) { v.set(b.racers[k].v, o); o += b.racers[k].v.length; at.push(...b.t); } if (!got.has(r)) got.set(r, []); got.get(r).push(...stretch({ r, n: first.n, v }, at)); } }
    for (const [r, l] of got) if (l.length) { const F = l.flatMap(c => c.f), z = F.filter(f => !f.air).map(f => f.hub).sort((a, b) => a - b), on = l[0].row; q.ways.set(r, { on, clips: l, hub: clamp(z.length ? z[z.length >> 1] : .022, -.08, .11), flip: [2, 3, 4, 5].map(w => axle(on, w)[1] < 0) }); }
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
    let y = q.y; this.on = null; for (const d of this.decks || []) { const T = d.T; for (let i = 0; i < T.length; i += 9) {
      const D = (T[i + 5] - T[i + 8]) * (T[i] - T[i + 6]) + (T[i + 6] - T[i + 3]) * (T[i + 2] - T[i + 8]); if (abs(D) < 1e-9) continue; const u = ((T[i + 5] - T[i + 8]) * (q.x - T[i + 6]) + (T[i + 6] - T[i + 3]) * (q.z - T[i + 8])) / D; if (u < 0 || u > 1) continue;
      const v = ((T[i + 8] - T[i + 2]) * (q.x - T[i + 6]) + (T[i] - T[i + 6]) * (q.z - T[i + 8])) / D; if (v < 0 || u + v > 1) continue; const h = u * T[i + 1] + v * T[i + 4] + (1 - u - v) * T[i + 7]; if (h > y && h < from + .7) { y = h; this.on = d; } } } return y;
  }
  /** What stands on the track that karts use, looked up again now and then since it can be edited while they drive. */
  things() {
    const { A } = this, now = performance.now(); if (this.use && now - this.looked < 500) return; this.looked = now; this.use = []; const ramps = new Set();
    for (const p of A.D.props) { const k = p.kind || A.game.kind(p.type); if (!k || k.group) continue; k.use ??= USE(k); if (!k.use) continue; const r = A.g.M > 4 ? M.nearRoad(A.g, p.x, p.z) : null, b = A.scene.box(k, true), size = hypot(b[3] - b[0], b[4] - b[1]) / 2 * p.s; if (!r || r.dist > r.s.w / 2 + size + 1) continue; if (k.use === 'smack' && size > 2.5) continue;
      if (k.use === 'deck') ramps.add(p); else { const m = new Float32Array(12); matrix(m, 0, p, p.y); this.use.push({ p, k, use: k.use, m, b, size }); } }
    this.ramps = ramps; this.haz.look();
  }
  /** Everybody goes on by dt seconds. */
  step(dt) {
    const { A } = this, g = A.g, L = g?.L; if (!this.list.length || !this.cars || !(L > 40) || g.M < 5) { this.quiet(); return; } if (this.paused) dt = 0;
    if (g !== this.g) { this.g = g; const k = g.S.reduce((a, q) => a + q.x * 1.31 + q.z * 1.73 + q.h * 2.17 + q.b + q.w, 0) + (A.D.closed ? .5 : 0); if (k !== this.shape) { if (this.shape !== undefined) this.forget(); this.shape = k; this.lim = null; for (const c of this.list) c.x = null; } }
    const cls = A.set.kclass, skill = A.set.kskill; if (!this.lim || this.for !== cls + '.' + skill) { this.for = cls + '.' + skill; this.pace = speeds(cls, skill); this.lim = limits(g, this.pace); this.line = line(g); this.guess = lap(g, cls, skill); }
    this.things(); this.decks = this.ramps.size ? A.scene.decks(this.ramps) : null; if (dt) { const now = new Map(); for (const d of this.decks || []) { const w = this.deckWas.get(d.id); d.was = w && w !== d.m ? w : null; d.dt = dt; now.set(d.id, d.m); } this.deckWas = now; } this.haz.frame(dt); const n = max(1, ceil(dt * 90)), h = dt / n; for (let k = 0; k < n; k++) { this.t += h; this.list.forEach((c, i) => this.drive(c, i, h)); this.arms.step(h); } this.arms.track();
    this.meet(); for (const c of this.list) { this.act(c, dt); if (dt && c.acts) c.acts.step(min(dt, .1), this.feel(c, min(dt, .1))); this.put(c); c.hist.push({ t: this.t, x: c.p[0], y: c.p[1], z: c.p[2], f: c.f, u: c.u, g: (c.drift && !c.air ? 1 : 0) | (c.scrape > 0 ? 4 : 0), side: c.side || 1, air: c.air, fire: c.boost > 0 ? 1 : 0, v: c.v }); while (c.hist.length > 2 && c.hist[0].t < this.t - MARKS - .5) c.hist.shift(); }
    let faces = 2; for (const c of this.list) if (faces && c.acts && this.cars.cars[c.i].face?.show(c.acts.driver.looks)) faces--; this.fly(dt); for (const c of this.list) { const o = this.cars.cars[c.i]; if (c.burst && !(this.t - c.burst.at < LIFE && this.t >= c.burst.at)) c.burst = null; o.burst = c.burst; o.since = c.burst ? this.t - c.burst.at : 0; o.bare = c.whole !== null; o.gone = blinks(this.t - c.back); } const block = k => ({ block: { racers: this.list.map(c => c[k]) }, f: 0 }); this.cars.show(block('a'), block('a'), 0); this.lean();
  }
  drive(c, i, h) {
    const { A } = this, g = A.g, L = g.L, loop = A.D.closed, P = this.pace, set = A.set, many = this.list.length;
    if (!c.set) { Object.assign(c, fresh()); c.way = loop ? set.kstart === 'spread' ? L * (1 - (i + 1) / many) + 1 : -6 - 5 * i : max(2, 30 - 4 * i); c.v = 0; c.set = true; c.y = null; c.from = loop && set.kstart === 'spread' ? null : this.t; c.last = 0; c.best = 0; c.laps = 0; c.hist = []; c.boost = c.charge = 0; this.arms.reset(c); c.wait = .04 + .3 * rnd(i * 57 + 9); c.off = c.aim = many > 1 ? (i % 2 ? 1.7 : -1.7) : 0; }
    c.s = loop ? mod(c.way, L) : clamp(c.way, 0, L - 1); if (this.t < c.wait && set.kstart !== 'spread') { const q = this.road(c.s, c.off); c.y ??= q.y; }
    const was = c.way, d = c.warp > this.t ? this.arms.tow(c, h) : drive(c, i, this.t < c.wait ? 0 : h, { g, L, loop, t: this.t, road: (d, o) => this.road(d, o), atS: d => M.atS(g, d), line: this.line, lim: this.lim, pace: P, others: this.list, drift: set.kdrift });
    c.way += d; if (loop) { const a = floor(was / L), b = floor(c.way / L); if (b > a) { const t = this.t - (c.way - b * L) / max(.01, d) * h; if (b > 0) this.done(c, t); c.from ??= t; if (b > 0) c.from = t; } } else if (c.way > L - 4) { this.done(c, this.t); Object.assign(c, fresh()); c.way = 2; c.from = this.t; c.y = null; c.v = 0; c.boost = 0; c.hist = []; }
    c.s = loop ? mod(c.way, L) : min(L - 1, c.way); const q = this.road(c.s, c.off); if (c.drift && !c.air) c.charge = min(2, c.charge + h);
    c.boost = max(0, c.boost - h); if (set.kboost && c.charge > .9 && !c.drift && !c.boost && !c.air && abs(c.want * c.v) < .3 * P.grip && P.burst > P.top && this.lim[M.atS(g, c.s).i] > P.top * .98) { c.boost = BOOST.time / 2; c.charge = 0; }
    this.touch(c, q); if (h) this.haz.step(c, q, h); c.scrape = max(0, (c.scrape || 0) - h);
    // up and down: karts are held to the road over crests, but fly off ramps and launchers
    if (c.y === null) { c.y = q.y + c.drop; c.vy = 0; c.free = c.drop > 0; c.air = c.free; c.drop = 0; c.fly = false; } // (over a hole in the road the way was made with a launcher or a ramp in front of it: they fly to the other side)
    if (q.gap && (!c.fly || c.vy < 0 && c.y < q.y)) { const d = this.over(c), T = max(.2, d / max(8, c.v)), to = this.road(c.way + d, c.off); c.v = max(8, c.v); c.vy = (to.y + .1 - c.y) / T + 9.81 * T / 2; c.fly = c.air = true; c.drift = 0; }
    const before = c.vy, flew = c.air, y = q.gap ? -1e4 : this.under(q, c.y), on = q.gap ? null : this.on, deck = y > q.y + .02, way = loop || c.s < L - 3 ? 1.6 : -1.6, e = this.road(c.s + (deck ? -1 : way), c.off), slope = deck ? clamp(y - this.under(e, c.y), -1.2, 1.2) : (e.y - q.y) / way; if (!c.air && c.deck && c.y - y > .1) c.free = true;
    c.vy -= (c.fly ? 9.81 : !c.free && c.y - y < .7 ? 3 * G : G) * h; c.y += c.vy * h; c.air = c.y > y + .06; if (c.y <= y) { if (c.vy < -9) c.scrape = .12; c.y = y; c.free = c.fly = false; c.deck = deck; c.vy = max(c.vy, slope * c.v); if (deck) { c.vy = slope * c.v; if (h && on?.was) this.haz.carry(c, on, q, h); if (h && on && (on.p.kind || A.game.kind(on.p.type))?.behaviour === 'Trampoline') this.haz.bounce(c, before); } }
    // the way it looks: where it points, along the slope of the road, leaning with it and on its springs
    c.spin = mod(c.spin + c.v * h / WHEEL, 2 * PI); const rise = c.air ? clamp(c.vy / max(8, c.v), -.5, .5) * .5 : slope, a = c.dir + c.slip, slant = clamp(turn(a - atan2(q.tz, q.tx)), -1.3, 1.3); c.lie = c.lie === undefined || !c.hist.length ? rise : c.lie + (rise - c.lie) * min(1, h * 14);
    sway(c, i, h, !h || c.air && flew ? 0 : flew ? c.vy - before : c.vy - (c.up ?? c.vy)); c.up = c.vy; const across = c.air ? 0 : -Math.tan(q.b * M.RAD), dot = cos(slant), dip = sin(slant); // (turned out of its way it climbs less and tilts more)
    let f = [cos(a), c.lie * dot + across * dip, sin(a)]; const lf = hypot(...f); f = f.map(v => v / lf); const s = [-sin(a), across * dot - c.lie * dip, cos(a)], ls = hypot(...s), r = s.map(v => v / ls), u = [r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]], lu = hypot(...u) || 1; for (let j = 0; j < 3; j++) u[j] /= lu; const F = f.map((v, j) => v + u[j] * c.pitch), U = u.map((v, j) => v - f[j] * c.pitch + r[j] * c.roll), lF = hypot(...F), lU = hypot(...U); c.f = F.map(v => v / lF); c.u = U.map(v => v / lU); c.q = q; c.over = c.y - q.y; c.p = [q.x, c.y + (q.bare || c.deck ? 0 : A.scene.lift ?? .14), q.z];
  }
  /** A lap is over at t. */
  done(c, t) { if (c.from === null || c.from === undefined) return; c.last = t - c.from; c.laps++; if (!c.best || c.last < c.best) c.best = c.last; }
  /** Times that are no longer worth anything, since the road is another one now. */
  forget() { for (const c of this.list) { c.from = null; c.last = c.best = c.laps = 0; } }
  /** What a kart runs into. */
  touch(c, q) {
    for (const o of this.use) {
      const p = o.p, dx = q.x - p.x, dz = q.z - p.z, R = o.size + 1.2; if (dx * dx + dz * dz > R * R) continue; const dy = c.y === null ? 0 : c.y - p.y, m = o.m, k = p.s * p.s, l = [0, 1, 2].map(j => (m[j] * dx + m[4 + j] * dy + m[8 + j] * dz) / k), b = o.b, e = .35 / p.s; if (o.use === 'smack' ? abs(dy) > 2 || dx * dx + dz * dz > (o.size + .55) ** 2 : l[0] < b[0] - e || l[0] > b[3] + e || l[1] < b[1] - e || l[1] > b[4] + e || l[2] < b[2] - 1 || l[2] > b[5] + 1) continue;
      if (o.use === 'pad') { if (!c.air) c.boost = BOOST.time; } else if (o.use === 'pick') { if (!this.gone.has(p)) { this.gone.set(p, { until: this.t + PICKED }); if (this.A.set.kitems) this.arms.give(c); } }
      else if (o.use === 'launch') { const x = [m[0], m[8]], n = hypot(...x) || 1; if (c.air || c.fly || !c.f || (x[0] * c.f[0] + x[1] * c.f[2]) / n < .5) continue; const val = s => +this.A.game.value(p, o.k, s) || 0, H = max(1, val('MaxHeight')), T = 2 * sqrt(2 * H / 9.81); c.vy = sqrt(2 * 9.81 * H); c.y += .1; c.air = true; c.fly = true; c.drift = 0; c.v = max(8, val('LandingX') / T); }
      else if (this.gone.has(p)) continue; else if (/^(ExplodingBarrel|TNTBarrel|TNTCrate|AlienSlimeBarrel)$/.test(o.k.behaviour)) { this.gone.set(p, { until: this.t + KNOCKED }); if (o.k.behaviour === 'AlienSlimeBarrel') { this.haz.booms.push({ x: p.x, y: p.y + .5, z: p.z, t: this.t, size: .5 }); this.haz.stun(c, 'CrushStunned'); } else this.haz.blast({ x: p.x, y: p.y + .5, z: p.z }); }
      else { const v = c.v * .55 + 2, side = sign(dx * -q.tz + dz * q.tx) || 1; c.scrape = .15; c.side = -side; c.v *= .97; const mid = [0, 4, 8].map(r => m[r] * (b[0] + b[3]) / 2 + m[r + 1] * (b[1] + b[4]) / 2 + m[r + 2] * (b[2] + b[5]) / 2 + m[r + 3]); this.gone.set(p, { until: this.t + KNOCKED, m: m.slice(), at: mid, mid: mid.slice(), v: [q.tx * v + q.tz * side * 3, 3.5 + v * .12, q.tz * v - q.tx * side * 3], ax: [q.tz, 0, -q.tx], turn: 0, spin: -(5 + v * .3), low: min(o.size, (b[5] - b[2]) / 2 * p.s) * .6 }); }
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
  quiet() { this.A.gl.actors = []; this.gone.clear(); this.A.scene?.stir(null); this.at = null; this.haz.clear(); this.arms.clear(); this.fx?.hide(); }
  /** Where a kart was at t, or null. */
  was(c, t) { const h = c.hist; let l = 0, r = h.length - 1; if (r < 0 || t < h[0].t - .02) return null; while (l < r) { const m = l + r + 1 >> 1; h[m].t <= t ? l = m : r = m - 1; } const a = h[l], b = h[l + 1]; if (!b || hypot(a.x - b.x, a.z - b.z) > 6) return a; const k = clamp((t - a.t) / (b.t - a.t || 1), 0, 1), f = i => ['x', 'y', 'z'].includes(i) ? mix(a[i], b[i], k) : a[i].map((v, j) => mix(v, b[i][j], k)); return { ...a, x: f('x'), y: f('y'), z: f('z'), f: f('f'), u: f('u') }; }
  /** Flames, smoke, sparks and tyre marks of everybody near enough to see them. */
  around(eye, fov, cam) {
    const out = { fire: [], smoke: [], marks: [] }; this.list.forEach((c, i) => {
      if (!c.hist.length) return; const p = c.hist.at(-1), near = hypot(p.x - eye[0], p.y - eye[1], p.z - eye[2]) * fov; if (near > 110) return; const car = this.cars.cars[i], end = c.hist.length - 1; let trail = null; if (near < 80) { trail = []; for (let j = 0; j <= end; j += j > end - 6 ? 1 : 3) trail.push(c.hist[j].g & 1 ? [c.hist[j].t, c.hist[j]] : null); }
      effects(out, { seed: i, p, four: wheels(p, car?.on ? car.nodes : null), pipes: c.r.pipes, burn: c.boost > 0, start: c.hist[0].t, trail, side: t => this.was(c, t)?.side || 1, at: t => { const q = this.was(c, t); return q && q.g ? [q, q.g] : null; } }, this.t, eye);
    }); this.haz.show(out, eye, fov); if (cam) this.fx?.show(this.arms.shots, this.arms.karts(), this.t, cam); return out;
  }
  /** The game's view of one of them. */
  camera(i) { const c = this.list[i] || this.list[0]; if (!c?.hist.length) return null; const get = i => { const q = this.was(c, this.t + i / 30); return q && { ...q, drift: q.g & 1 }; }; return chase(follow(get, i => get(i)?.v || 0), c.hist.at(-1)); }
  /** Who has just gone past whom, and on which side: they look at each other. */
  meet() {
    const L = this.A.g.L, loop = this.A.D.closed, l = this.list; for (const c of l) { c.seen = null; c.by ||= new Map(); }
    for (let i = 0; i < l.length; i++) for (let j = 0; j < i; j++) { const a = l[i], b = l[j]; let d = a.s - b.s; if (loop) d -= round(d / L) * L; if (abs(d) > 14) { a.by.delete(b); continue; } if (abs(d) < 1) continue; const was = a.by.get(b), now = d > 0; a.by.set(b, now); if (was === undefined || was === now) continue; const [f, o] = now ? [a, b] : [b, a], side = o.off > f.off; f.seen = 'PassingLook' + (side ? 'Right' : 'Left'); o.seen = 'PassedLook' + (side ? 'Left' : 'Right'); }
  }
  /** What the game's rules want to know of a kart. */
  feel(c, dt) {
    const k = c.mood ||= { dir: 0, was: false, trick: false, slow: 0, place: 0, gained: 0, since: 99, turned: 0 }, ask = new Set(), q = c.q; let left = 0;
    if (c.air) { const y = q.gap ? this.road(c.way + this.over(c), c.off).y : q.y, g = c.fly ? 9.81 : G; left = max(0, (c.vy + sqrt(max(0, c.vy * c.vy + 2 * g * max(0, c.y - y)))) / g); k.fell = c.vy; }
    const up = c.air && (k.was || left > .25); if (!up) ask.add('NotAirborne'); if (k.was && !up) { ask.add('Landing'); ask.add(k.fell < -13 ? 'HardLanding' : k.fell < -8 ? 'MedLanding' : 'SoftLanding'); } if (up && !k.was) k.trick = left > STUNT; k.was = up; if (up && k.trick && left > READY) ask.add('Stunt');
    // (the steering wheel: as far as the front wheels point, and in a drift into the bend although they point out of it)
    k.dir += ((c.drift ? c.drift * clamp(.85 + 2 * (c.wide - abs(c.slip)), .3, 1.15) : clamp(c.steer, -.6, .6)) - k.dir) * min(1, dt / .09); const s = c.drift || k.dir, most = k.turned && sign(s) === k.turned ? .1 : .17; k.turned = abs(s) > most ? sign(s) : 0; ask.add(k.turned > 0 ? 'SteerRight' : k.turned < 0 ? 'SteerLeft' : 'SteerNeutral');
    if (c.drift && !up) ask.add(c.drift > 0 ? 'DriftRight' : 'DriftLeft'); if (c.drift && c.charge > .5) ask.add('BoostCharge'); if (c.boost > 0) ask.add('Boost'); k.slow = c.acc < -8 && !up ? k.slow + dt : 0; if (k.slow > .12) ask.add('KartBrake'); if (c.v < .5) ask.add('KartIdle'); if (c.seen) ask.add(c.seen); const { hit, bump, act } = c; c.hit = c.bump = c.act = null; if (c.stun) ask.add(c.stun.kind);
    const place = (this.order?.indexOf(c) ?? 0) + 1; k.since += dt; if (k.place && place !== k.place) { k.gained = k.place - place; k.since = 0; } k.place = place; return { ask, speed: c.v, air: up ? left : 0, place, gained: k.gained, since: k.since, dir: k.dir, hit, bump, act };
  }
  /** What is loose on the kart: stretches of its race, each picked to fit how the kart moves just now, one going over into the next. */
  act(c, dt) {
    const l = c.w.clips, s = c.sense ||= { st: c.steer, slip: c.slip, lat: 0 }, e = 1 - Math.exp(-dt / .3); s.st += (c.steer - s.st) * e; s.slip += (c.slip - s.slip) * e; s.lat += (clamp(c.rate * c.v, -40, 40) - s.lat) * e;
    const drift = c.drift ? 1 : 0, air = c.air ? 1 : 0, one = f => 1.6 * abs(f.st - s.st) + 2 * abs(f.slip - s.slip) + 1.2 * abs(f.drift - drift) + 1.5 * abs(f.air - air) + .025 * abs(f.lat - s.lat) + f.odd, off = (b, f) => { const z = b.f.length - 1; return .5 * one(b.f[f]) + .3 * one(b.f[min(z, f + 12)]) + .2 * one(b.f[min(z, f + 24)]); };
    if (c.play) { c.play.at += dt * 30; if (c.old) c.old.at = min(c.old.at + dt * 30, l[c.old.c].f.length - 1.01); c.mix = min(1, c.mix + dt / OVER); if (c.mix >= 1) c.old = null; }
    const p = c.play, cur = p && l[p.c], end = p && p.at >= cur.f.length - 2 - OVER * 30, i0 = p ? floor(min(p.at, cur.f.length - 1)) : 0; let bar = 1e9;
    if (p && c.old && p.at < cur.f.length - 1.01) return; if (p && !end) { const f = cur.f[i0], since = this.t - c.picked; if (since >= 0 && since < (f.air !== air || f.drift !== drift ? OVER : STAY) || this.t - (c.tried ?? -1) < .2 && this.t >= c.tried) return; const is = off(cur, i0); if (is < .7) return; bar = is - .4; c.tried = this.t; } // (only for one that fits a good deal better)
    let best = null, least = bar; const need = l.some(b => b.f.length > 60) ? 45 : 16; l.forEach((b, k) => { for (let f = 0; f < max(1, b.f.length - need); f += 2) { if (p && k === p.c && abs(f - p.at) < 30) continue; let e = off(b, f); if (e > least) continue; if (cur) { let d = 0; for (let o = 3, i = f * b.n, a0 = i0 * cur.n; o < 32; o += 8) for (let j = 0; j < 4; j++) d += abs(abs(b.v[i + o + j]) - abs(cur.v[a0 + o + j])); e += d / 16 / TURN * 1.5; } if (e < least) { least = e; best = { c: k, at: f }; } } });
    if (!best) { if (p && !end) return; best = { c: 0, at: 0 }; } c.old = p; c.play = best; c.mix = p ? 0 : 1; c.picked = this.t;
  }
  /** Writes a kart's place into its frame, and turns its wheels. */
  put(c) {
    const to = v => [v[0], -v[2], v[1]], f = to(c.f), u = to(c.u), y = [u[1] * f[2] - u[2] * f[1], u[2] * f[0] - u[0] * f[2], u[0] * f[1] - u[1] * f[0]], q = quat(f, y, u), a = c.a.v, on = c.w.on, hub = c.w.hub, p = to(c.p), l = c.w.clips;
    // everything loose on the kart, out of the stretches of the race, and the driver with what it holds by the game's rules
    const at = x => { if (!x) return null; const b = l[x.c], i = min(floor(x.at), b.f.length - 1), j = min(i + 1, b.f.length - 1); return { v: b.v, i: i * b.n, j: j * b.n, k: x.at - i }; }, Q = [0, 0, 0, 0], A = at(c.play), B = at(c.old), w = B ? c.mix * c.mix * (3 - 2 * c.mix) : 1;
    const turned = o => { Q[0] = Q[1] = Q[2] = Q[3] = 0; const add = (v, i, k) => { let d = 0; for (let j = 0; j < 4; j++) d += Q[j] * v[i + o + j]; if (d < 0) k = -k; for (let j = 0; j < 4; j++) Q[j] += v[i + o + j] * k; }; add(A.v, A.i, w * (1 - A.k)); add(A.v, A.j, w * A.k); if (B) { add(B.v, B.i, (1 - w) * (1 - B.k)); add(B.v, B.j, (1 - w) * B.k); } const n = TURN / (hypot(...Q) || 1); for (let j = 0; j < 4; j++) a[AT + 48 + o + j] = round(Q[j] * n); };
    const moved = o => { a[AT + 48 + o] = round(w * (A.v[A.i + o] * (1 - A.k) + A.v[A.j + o] * A.k) + (B ? (1 - w) * (B.v[B.i + o] * (1 - B.k) + B.v[B.j + o] * B.k) : 0)); };
    const bones = (from, to) => { for (let o = from; o + 7 <= to; o += 7) { for (let j = 0; j < 3; j++) moved(o + j); turned(o + 3); } };
    const P = c.r.pose, K = P?.kart, D = P?.driver, own = c.acts ? [K, D].map(p => [p.at - AT - 48, p.at - AT - 48 + 7 * p.n]) : [[40, l[0].n]]; if (A) { for (let n = 0; n < 4; n++) { for (let j = 0; j < 3; j++) moved(8 * n + j); moved(8 * n + 7); turned(8 * n + 3); } let o = 40; for (const [from, to] of own) { bones(o, from); o = to; } bones(o, l[0].n); }
    if (c.acts) { for (const [p, m] of [[K, c.acts.kart.p], [D, c.acts.driver.p]]) for (let i = 0, o = p.at; i < p.n; i++, o += 7) { for (let j = 0; j < 3; j++) a[o + j] = round(m[7 * i + j] * 8192); for (let j = 3; j < 7; j++) a[o + j] = round(m[7 * i + j] * TURN); } a.set([0, 0, 0, 0, 0, 0, TURN], AT + 80); }
    const up = WHEEL - hub + c.sink; for (let j = 0; j < 3; j++) a[AT + j] = round((p[j] + u[j] * up) * ONE); for (let j = 0; j < 4; j++) a[AT + 3 + j] = round(q[j] * TURN); a[AT + 7] = on[AT + 7] || ONE; a[0] = 1; a[STATE.gas] = -100;
    // every wheel stands on the road under it, as far as its spring lets it; in the air they hang. The front ones turn round their own axle whichever way they point
    for (let w = 2; w < 6; w++) {
      const o = AT + 8 * w, x = on[o] / ONE, l = on[o + 1] / ONE, d = [0, 1, 2].map(j => c.f[j] * x + (c.u[(j + 1) % 3] * c.f[(j + 2) % 3] - c.u[(j + 2) % 3] * c.f[(j + 1) % 3]) * l), R = c.q; let drop = 0;
      if (!c.air) { const t = this.road(clamp(c.s + d[0] * R.tx + d[2] * R.tz, this.A.D.closed ? -9 : 0, this.A.g.L + (this.A.D.closed ? 9 : -1)), c.off - d[0] * R.tz + d[2] * R.tx); drop = clamp((c.deck ? 0 : t.y - (c.q.y + d[1])) * c.u[1], -.12, .12); }
      a[o + 2] = round(mix(clamp(hub - c.sink + drop, -.19, .16), -.17, c.hang) * ONE); const z = on[o] > 0 ? -c.steer : 0, t = times([0, 0, sin(z / 2), cos(z / 2)], [0, sin(c.spin / 2), 0, cos(c.spin / 2)]), r = c.w.flip[w - 2] ? times(t, [0, 0, 1, 0]) : t; for (let j = 0; j < 4; j++) a[o + 3 + j] = round(r[j] * TURN);
    }
  }
  lean() { const far = c => c.laps * 1e6 + c.way; this.at = this.list.map(c => ({ name: c.name, x: c.p[0], y: c.p[1], z: c.p[2], first: !c.i, i: c.i, held: c.held })); this.order = [...this.list].sort((a, b) => far(b) - far(a)); }
  /** Where a kart is round the lap, 0 to 1, and putting everybody somewhere else, which ends the laps they were on. */
  far(i = 0) { const c = this.list[i]; return c && this.A.g?.L ? c.s / this.A.g.L : 0; }
  jump(f, i = 0) { const L = this.A.g?.L || 1, by = f * L - (this.list[i]?.s || 0); for (const c of this.list) { c.way = this.A.D.closed ? c.way + by : clamp(c.way + by, 0, L - 5); c.from = null; Object.assign(c, fresh()); c.y = null; c.hist = []; c.boost = 0; c.wait = 0; c.stun = c.push = null; } this.haz.clear(); this.arms.clear(); }
  start() { this.t = 0; this.gone.clear(); this.haz.clear(); this.arms.clear(); for (const c of this.list) { c.set = false; c.stun = c.push = null; c.safe = c.stuck = 0; } }
}
/** The height of a road piece's surface, or null if it has none. */
function face(src) {
  const l = []; for (const x of [-6, -3, .1, 3, 6]) for (const y of [2, 6, 10, 14, 18]) { let b = null; for (const m of src.meshes) { const P = m.pos, I = m.index; for (let k = 0; k < I.length; k += 3) { const a = 3 * I[k], c = 3 * I[k + 1], d = 3 * I[k + 2], D = (P[c + 1] - P[d + 1]) * (P[a] - P[d]) + (P[d] - P[c]) * (P[a + 1] - P[d + 1]); if (abs(D) < 1e-9) continue; const u = ((P[c + 1] - P[d + 1]) * (x - P[d]) + (P[d] - P[c]) * (y - P[d + 1])) / D, v = ((P[d + 1] - P[a + 1]) * (x - P[d]) + (P[a] - P[d]) * (y - P[d + 1])) / D; if (u < 0 || v < 0 || u + v > 1) continue; const h = u * P[a + 2] + v * P[c + 2] + (1 - u - v) * P[d + 2]; if (abs(h) < .5 && (b === null || h > b)) b = h; } } if (b !== null) l.push(b); }
  return l.length < 6 ? null : l.sort((a, b) => a - b)[l.length * .75 | 0];
}
const turn = a => atan2(sin(a), cos(a));
/** Which way a wheel's axle points in a frame, in the kart's own axes. */
const axle = (v, w) => { const o = AT + 8 * w + 3, l = hypot(v[o], v[o + 1], v[o + 2], v[o + 3]) || 1, [x, y, z, k] = [0, 1, 2, 3].map(j => v[o + j] / l); return [2 * (x * y - z * k), 1 - 2 * (x * x + z * z), 2 * (y * z + x * k)]; };
/** What a racer did in one part of a race, 30 times a second: the numbers of everything on the kart and of its driver, and how the kart moved. */
function stretch(c, t) {
  const n = c.n - AT - 48, F = t.length, out = []; let now = null; const head = o => { const v = c.v, l = hypot(v[o + 3], v[o + 4], v[o + 5], v[o + 6]) || 1, [x, y, z, w] = [3, 4, 5, 6].map(j => v[o + j] / l); return atan2(2 * (x * y + z * w), 1 - 2 * (y * y + z * z)); };
  for (let f = 4; f < F - 4; f += 2) {
    const r = f * c.n, row = c.v.subarray(r, r + c.n), a = r - 4 * c.n + AT, z = r + 4 * c.n + AT, dt = t[f + 4] - t[f - 4], x = (c.v[z] - c.v[a]) / ONE / dt, y = (c.v[z + 1] - c.v[a + 1]) / ONE / dt, v = hypot(x, y), g = row[STATE.flags]; if (!row[0] || row[STATE.done] || v < 6 || v > 90 || dt > .3) { now = null; continue; }
    if (!now) out.push(now = { r: c.r, n, row: row.slice(), all: [], f: [] }); const e = axle(row, 2), s = e[1] < 0 ? -1 : 1, hub = [2, 3, 4, 5].reduce((h, w) => h + row[AT + 8 * w + 2] / 4 / ONE, 0), h = head(r + AT), low = max(...[2, 3, 4, 5].map(w => row[AT + 8 * w + 2])) / ONE;
    now.all.push(row.slice(AT + 48)); now.f.push({ st: -atan2(-e[0] * s, e[1] * s), slip: -turn(h - atan2(y, x)), drift: g & 1, air: low < -.14 ? 1 : 0, lat: -turn(head(z) - head(a)) / dt * v, odd: g & 12 ? 1.5 : 0, hub });
  }
  return out.filter(o => o.f.length > 14).map(o => { const v = new Int16Array(o.f.length * n); o.all.forEach((q, i) => { for (let j = 0; j < n; j++) v[i * n + j] = clamp(q[j], -32768, 32767); }); return { n, row: o.row, f: o.f, v }; });
}
const tidy = n => String(n || '').replace(/^T\d+_/, '').replace(/([a-z])([A-Z0-9])/g, '$1 $2').replace(/_/g, ' ');
const times = (a, b) => [a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0], a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]];
/** The turn whose axes are these three. */
function quat(x, y, z) {
  const t = x[0] + y[1] + z[2]; let q; if (t > 0) { const s = sqrt(t + 1) * 2; q = [(y[2] - z[1]) / s, (z[0] - x[2]) / s, (x[1] - y[0]) / s, s / 4]; } else if (x[0] > y[1] && x[0] > z[2]) { const s = sqrt(1 + x[0] - y[1] - z[2]) * 2; q = [s / 4, (y[0] + x[1]) / s, (z[0] + x[2]) / s, (y[2] - z[1]) / s]; } else if (y[1] > z[2]) { const s = sqrt(1 + y[1] - x[0] - z[2]) * 2; q = [(y[0] + x[1]) / s, s / 4, (z[1] + y[2]) / s, (z[0] - x[2]) / s]; } else { const s = sqrt(1 + z[2] - x[0] - y[1]) * 2; q = [(z[0] + x[2]) / s, (z[1] + y[2]) / s, s / 4, (x[1] - y[0]) / s]; }
  const l = hypot(...q); return q.map(v => v / l);
}
