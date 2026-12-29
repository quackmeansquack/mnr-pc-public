// What the props of a track do to the test karts. What each one does, how long it lasts and how hard it pushes is out of the game's own scripts (LUA/STOMPERANIMATOR,
// FLAMEVENT, EXPLODINGBARREL, OBJECTLAUNCHER, TRAMPOLINE, UFOBEAM, ROBOSAURUS, WANDERER, and StunStateParams in KARTTUNING). The parts that move are met as they are drawn.
import { phase, burning, flight } from './moves.js';
import { fresh } from './driver.js';
import * as M from './doc.js';
import { matrix } from './gl.js';
import { blaze } from './fx.js';
import { Burst, AGAIN, BLINK, DROP } from './burst.js';
const { hypot, min, max, abs, floor, sign, exp, atan2 } = Math, MASS = 300, SIZE = .75, UP = .55; // (a kart: its weight, and the ball that is felt for it, that far above the road)
/** The states a hit leaves a kart in: seconds, how it slows down (m/s each second), the speed it keeps, and how long nothing can happen to it after. */
export const STUN = { Stunned: { time: 1.8, brake: 6, least: 4, safe: .5 }, CrushStunned: { time: 1.5, brake: 9, least: 0, safe: 1 }, ExplodeStunned: { time: 2.5, brake: 9, least: 0, safe: .5 }, SlideStunned: { time: 3, brake: 4, least: 3, safe: .5 }, OnFire: { time: 1.5, brake: 6, least: 0, safe: .5 }, ElectoStunned: { time: 1.5, brake: 8, least: 4, safe: .8 }, SonicStunned: { time: 1.5, brake: 8, least: 3, safe: .8 } };
const STUCK = 2.5, BLAST = 10;
/** What a kind of prop does: solid parts, fire, a lift, or things it throws. */
const does = k => {
  const b = k.behaviour || '', c = k.cat || ''; if (b === 'SingleStomper') return { solid: true, crush: true, reach: 3 }; if (b === 'GateAnimator' && !/Ramps$/.test(c) || b === 'Bearier' || b === 'Digger' || b === 'RotatingPlatform' && /Blockers$/.test(c)) return { solid: true, reach: 12 };
  if (b === 'Magnet') return { solid: true, lift: true, reach: 14 }; if (b === 'Robosaurus') return { solid: true, fire: true, reach: 16 }; if (b === 'WandererSpawner') return { solid: true, soft: .6, reach: 20, ember: /Ember/i.test(k.part.name) };
  if (b === 'FlameVent' || b === 'Incinerator' || b === 'UFOwithLaser') return { fire: true, reach: 3 }; if (b === 'UFOBeam' || b === 'MiningVent') return { lift: true, reach: 5 }; if (/Launcher/.test(b) && b !== 'Launcher') return { throws: true, reach: 150 }; return null;
};

export class Hazards {
  constructor(karts) { this.T = karts; this.list = []; this.parts = []; this.seen = new WeakMap(); this.spent = new Map(); this.booms = []; this.shapes = new WeakMap(); }
  clear() { this.parts = []; this.spent.clear(); this.booms = []; }
  /** Which props can reach the road. */
  look() {
    const { A } = this.T, of = this.T.hazardOf ||= new Map(); this.list = []; this.solid = new Map(); if (A.g.M < 5) return;
    for (const p of A.D.props) { const k = p.kind || A.game.kind(p.type); if (!k?.behaviour || k.group) continue; if (!of.has(k)) of.set(k, does(k)); const w = of.get(k); if (!w) continue; const r = M.nearRoad(A.g, p.x, p.z); if (!r || r.dist > r.s.w / 2 + w.reach * max(1, p.s)) continue; const o = { p, k, w, val: s => A.game.value(p, k, s) }; this.list.push(o); if (w.solid) this.solid.set(p, o); }
  }
  /** Once a picture: where everything that moves is now, and how fast it goes. */
  frame(dt) {
    const { A } = this.T, on = this.on = A.V.moving(), t = this.t = on ? A.scene.time || 0 : 0; this.parts = []; this.booms = this.booms.filter(b => this.T.t - b.t < .8 && this.T.t >= b.t);
    for (const l of A.scene.limbs?.values() || []) for (const e of l) {
      if (!e.l.some(p => this.solid?.has(p))) continue; let s = this.seen.get(e); if (!s) this.seen.set(e, s = { out: e.out, body: e.body, t, was: null }); if (s.out !== e.out) { s.was = t > s.t && t - s.t < .3 ? { out: s.out, body: s.body, dt: t - s.t } : null; s.out = e.out; s.body = e.body; s.t = t; } else if (dt && t - s.t > .04) s.was = null; if (!e.out) continue;
      e.l.forEach((p, j) => { const o = this.solid.get(p); if (!o) return; const add = (model, M1, M0, name) => { const f = this.shape(model); if (!f) return; const m = M1.subarray(12 * j, 12 * j + 12), k = hypot(m[0], m[4], m[8]); if (!(k > 1e-4)) return; this.parts.push({ o, f, m, k, was: M0 ? M0.subarray(12 * j, 12 * j + 12) : null, dt: s.was?.dt || 1, name, r: f.r * k }); };
        e.parts.forEach(([i, , , q], n) => add(q, e.out[n], s.was?.out?.[n], e.mv.bones[i].name)); if (e.off && e.body) add(A.scene.model(e.model, A.scene.packFor(e.k, {})), e.body, s.was?.body, e.model); });
    }
  }
  /** The triangles of a part and the box round them, in its own axes. */
  shape(model) {
    if (!model?.raw) return null; let f = this.shapes.get(model); if (f !== undefined) return f; const T = [], b = [1e9, 1e9, 1e9, -1e9, -1e9, -1e9]; let r = 0;
    for (const q of model.raw.meshes || []) { if (/shadow|_trans|glow/i.test(q.material)) continue; for (const i of q.index) { let l = 0; for (let a = 0; a < 3; a++) { const v = q.pos[3 * i + a]; T.push(v); l += v * v; b[a] = min(b[a], v); b[3 + a] = max(b[3 + a], v); } r = max(r, l); } } f = T.length ? { T: new Float32Array(T), b, r: Math.sqrt(r) } : null; this.shapes.set(model, f); return f;
  }
  /** One kart, one small step. q: the road under it. */
  step(c, q, h) {
    const T = this.T, st = c.stun; if (st) { if (!st.is.flies || !c.air) st.v = max(min(st.from, st.is.least), st.v - st.is.brake * h); if (T.t > st.till) { c.stun = null; c.safe = max(c.safe || 0, T.t + st.is.safe, c.whole === null ? 0 : c.whole + .1); } }
    if (c.whole !== null && T.t >= c.whole && !c.stun) { this.reset(c, 0); return; }
    if (c.push) { const [x, z] = c.push, k = exp(-h / .35); this.shove(c, x * h, z * h, q); c.push = hypot(x, z) < .3 ? null : [x * k, z * k]; } c.stuck = max(0, (c.stuck || 0) - h * .5); if (c.y === null) return; const at = [q.x, c.y + UP, q.z];
    for (const s of this.parts) if (this.meet(c, q, s, at, h)) return; if (!this.on) return;
    for (const o of this.list) { const { p, w } = o, dx = q.x - p.x, dz = q.z - p.z, far = w.reach * max(1, p.s) + 4; if (dx * dx + dz * dz > far * far) continue; if (w.fire && this.burns(o, c, at)) this.stun(c, 'OnFire'); if (w.lift) this.lift(o, c, at, h); if (w.throws) this.thrown(o, c, at); }
  }
  /** A kart against a part that moves. true: it isn't where it was any more. */
  meet(c, q, s, at, h) {
    const m = s.m, d = [at[0] - m[3], at[1] - m[7], at[2] - m[11]], R = s.r + SIZE; if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > R * R) return false; const k2 = s.k * s.k, l = [0, 1, 2].map(j => (m[j] * d[0] + m[4 + j] * d[1] + m[8 + j] * d[2]) / k2), b = s.f.b, e = SIZE / s.k; for (let j = 0; j < 3; j++) if (l[j] < b[j] - e || l[j] > b[3 + j] + e) return false;
    const n = near(s.f.T, l, e); if (!n) return false; let N = [0, 4, 8].map(r => (m[r] * n.n[0] + m[r + 1] * n.n[1] + m[r + 2] * n.n[2]) / s.k); const { w, p } = s.o, T = this.T;
    if (w.crush) { if (T.t > (c.safe || 0)) { this.reset(c, -8); return true; } return false; } if (w.ember) { this.stun(c, 'OnFire'); } if (N[1] > .75) return false;
    const speed = s.was ? [0, 4, 8].map(r => (m[r] * n.at[0] + m[r + 1] * n.at[1] + m[r + 2] * n.at[2] + m[r + 3] - s.was[r] * n.at[0] - s.was[r + 1] * n.at[1] - s.was[r + 2] * n.at[2] - s.was[r + 3]) / s.dt).map(v => max(-25, min(25, v))) : [0, 0, 0];
    if (N[1] < -.75 && speed[1] < -1) { this.stun(c, 'CrushStunned'); return false; } let f = hypot(N[0], N[2]); if (f < .2) { N = [-q.tx, 0, -q.tz]; f = 1; } const x = N[0] / f, z = N[2] / f, dx = Math.cos(c.dir), dz = Math.sin(c.dir), into = c.v * (dx * x + dz * z) - speed[0] * x - speed[2] * z;
    this.shove(c, x * min(n.deep * s.k, .3), z * min(n.deep * s.k, .3), q); if (into < 0) { const j = -(1 + (w.soft || .15)) * into, a = j * (dx * x + dz * z); c.v = max(0, c.v + a); if (c.stun) c.stun.v = min(c.stun.v, c.v); const y = x - dx * (dx * x + dz * z), u = z - dz * (dx * x + dz * z); c.push = [(c.push?.[0] || 0) * .5 + y * j * .6, (c.push?.[1] || 0) * .5 + u * j * .6]; if (into < -4) { c.bump = [into < -24 ? 'heavy' : 'light', dx * x + dz * z < -.7 ? 'north' : dx * x + dz * z > .7 ? 'south' : -dz * x + dx * z < 0 ? 'east' : 'west']; c.scrape = .15; c.side = -dz * x + dx * z < 0 ? 1 : -1; } }
    // (round it: to the side of it with more room; and like the game's own racers it is put further on when it doesn't get past)
    const off = (m[3] - q.x) * -q.tz + (m[11] - q.z) * q.tx, mid = c.off + off; c.lane = (abs(off) > .3 ? -sign(off) : mid > 0 ? -1 : 1) * .85; c.next = T.t + 1.5; if (c.v < 3) c.stuck += h * 1.5; if (c.stuck > STUCK) { const B = this.T.A.scene.box(s.o.k), d = hypot(max(-B[0], B[3]), max(-B[1], B[4])) * p.s; this.reset(c, max(3, (p.x - q.x) * q.tx + (p.z - q.z) * q.tz + min(d, 25) + 3)); return true; } return false;
  }
  /** Whether a kart is in the fire of a prop. */
  burns({ p, k, w, val }, c, at) {
    if (k.behaviour === 'Robosaurus') { const s = this.parts.find(s => s.o.p === p && /Head_Neck$/i.test(s.name)); if (!s) return false; const e = this.T.A.scene.limbs, x = [...e.values()].flat().find(e => e.l.includes(p)); if (!x || phase(k, x.model, x.mv, val, this.t)?.[0] !== 5) return false; const hx = s.m[3] - p.x, hz = s.m[11] - p.z, dx = at[0] - s.m[3], dz = at[2] - s.m[11], d = hypot(dx, dz); return d < 8 * p.s && (d < 2 || (dx * hx + dz * hz) / (d * (hypot(hx, hz) || 1)) > .6); }
    if (burning(k, val, this.t) < 1) return false; const l = local(p, at); if (k.behaviour === 'UFOwithLaser') return hypot(l[0], l[1]) < 1.4 && l[2] < 10.5 && l[2] > -1; const b = this.T.A.scene.box(k, true); return l[0] > b[0] - .4 && l[0] < b[3] + .4 && l[1] > b[1] - .4 && l[1] < b[4] + .4 && l[2] > -1 && l[2] < max(b[5], 4);
  }
  /** Beams and the magnet pull karts up while they are on. */
  lift({ p, k, val }, c, at, h) {
    if (+val('OnByDefault') <= 0) return; const l = local(p, at), b = this.T.A.scene.box(k, true), r = min(5, max(2, min(b[3] - b[0], b[4] - b[1]) / 2)); if (hypot(l[0], l[1]) > r || l[2] < -1) return; let top = 9;
    if (k.behaviour === 'Magnet') { const x = [...this.T.A.scene.limbs.values()].flat().find(e => e.l.includes(p)), f = x && phase(k, x.model, x.mv, val, this.t); if (!f || f[0] !== 0 || f[1] < x.mv.clips[0].dur - 1e-3) return; const low = this.parts.filter(s => s.o.p === p).map(s => s.m[7] - p.y); top = max(3, min(...low, 12) - 2); }
    if (l[2] * p.s > top) { c.vy = min(c.vy, 0); return; } c.free = c.air = true; c.vy = min(9, c.vy + 79 * h); // (what its script gives a kart each picture, 500 of 300 kg, against the pull down)
  }
  /** Where something thrown is now: { x, y, z, n: which throw }, or null. */
  flying({ p, k, val }) {
    const f = flight(k, val); if (!f) return null; const every = max(1, +val('Frequency') || 5), n = floor(this.t / every), i = (this.t - n * every) / f.time * 32; if (i >= 32 || this.spent.get(p) === n) return null; const a = f.path[floor(i)], b = f.path[min(32, floor(i) + 1)], u = i % 1, d = a[0] + (b[0] - a[0]) * u, y = a[1] + (b[1] - a[1]) * u + this.T.A.scene.box(k)[5] * p.s * .5, m = new Float32Array(12); matrix(m, 0, { ...p, s: 1 }, p.y); const l = [d * f.aim[0], d * f.aim[1], y]; return { n, x: m[0] * l[0] + m[1] * l[1] + m[2] * l[2] + m[3], y: m[4] * l[0] + m[5] * l[1] + m[6] * l[2] + m[7], z: m[8] * l[0] + m[9] * l[1] + m[10] * l[2] + m[11] };
  }
  thrown(o, c, at) { const f = this.flying(o); if (!f || hypot(f.x - at[0], f.y - at[1], f.z - at[2]) > (o.k.behaviour === 'ObjectLauncherS' ? 1.3 : 1.8)) return; this.spent.set(o.p, f.n); if (o.k.behaviour === 'ObjectLauncherS') this.blast(f); else { this.booms.push({ ...f, t: this.T.t, size: .6 }); this.stun(c, 'CrushStunned'); } }
  /** A barrel goes up: everybody within ten metres is thrown away from it. */
  blast(o) { const T = this.T; this.booms.push({ x: o.x, y: o.y, z: o.z, t: T.t, size: 1 }); for (const c of T.list) { if (!c.p) continue; const dx = c.p[0] - o.x, dz = c.p[2] - o.z, d = hypot(dx, dz) || 1; if (hypot(d, c.p[1] - o.y) > BLAST || !this.stun(c, 'Stunned')) continue; c.push = [dx / d * 2500 / MASS, dz / d * 2500 / MASS]; c.vy = max(c.vy, 0) + 600 / MASS; c.free = true; } }
  /** A hit. Gives whether it did anything: nothing more happens to a kart that is hit already, or was just now. */
  stun(c, kind, time = STUN[kind].time) { const T = this.T; if (c.stun || c.warp > T.t || T.t < (c.safe || 0)) return false; c.stun = { kind, is: STUN[kind], till: T.t + time, at: T.t, v: c.v, from: c.v }; c.hit = kind; c.boost = c.charge = c.drift = 0; if (/^(Explode|Crush)Stunned$/.test(kind) && c.p) this.blow(c, time); return true; }
  /** The kart comes apart: its wheels and what is bolted on fly off, and when the driver has come to it is put back on the road, whole. */
  blow(c, time) { const { A } = this.T, to = v => [v[0], -v[2], v[1]], d = c.dir + c.slip; c.burst = new Burst(this.T.t, to(c.p), to([Math.cos(d) * c.v, 0, Math.sin(d) * c.v]), to(c.u), c.i * 31 + floor(this.T.t * 60), (x, y) => A.V.floor(x, -y)); c.whole = this.T.t + time + AGAIN; }
  /** Back on the road, metres from where it was, standing: as the game does it, let go a little above the middle of the road, whole, and blinking while nothing can happen to it. Never back over the line or into a hole. */
  reset(c, by) { const T = this.T, L = T.A.g.L, loop = T.A.D.closed, { burst } = c; let way = loop ? max(c.way + by, by < 0 ? floor(c.way / L) * L + .5 : -1e9) : max(2, min(L - 5, c.way + by)); if (T.road(loop ? M.mod(way, L) : way, 0).gap) way += T.over({ way, off: 0 }) + 2; Object.assign(c, fresh(), { burst, back: T.t, drop: DROP }); c.way = way; c.s = T.A.D.closed ? M.mod(way, T.A.g.L) : way; c.v = c.vy = c.off = c.boost = c.charge = c.stuck = 0; c.y = null; c.hist = []; c.stun = c.push = null; c.safe = T.t + BLINK; T.arms.reset(c); }
  /** Moves a kart sideways and along without its doing, but not off the road. */
  shove(c, dx, dz, q) { c.way += dx * q.tx + dz * q.tz; c.off += -dx * q.tz + dz * q.tx; const e = max(.5, q.w / 2 - .8); if (abs(c.off) > e) { c.off = max(-e, min(e, c.off)); c.x = null; } else if (c.x !== null) { c.x += dx; c.z += dz; } }
  /** What it stands on takes a kart along. */
  carry(c, d, q, h) { const a = d.m, b = d.was, k = a[0] * a[0] + a[4] * a[4] + a[8] * a[8] || 1, v = [q.x - a[3], c.y - a[7], q.z - a[11]], l = [0, 1, 2].map(j => (a[j] * v[0] + a[4 + j] * v[1] + a[8 + j] * v[2]) / k), at = r => b[r] * l[0] + b[r + 1] * l[1] + b[r + 2] * l[2] + b[r + 3], f = h / d.dt, dx = (q.x - at(0)) * f, dz = (q.z - at(8)) * f; if (hypot(dx, dz) > 25 * h) return; this.shove(c, dx, dz, q); const g = atan2(a[8], a[0]) - atan2(b[8], b[0]); c.dir += atan2(Math.sin(g), Math.cos(g)) * f; }
  /** Off a trampoline, the harder the higher. down: how fast it came. */
  bounce(c, down) { const v = abs(down), k = v < 2 ? 2 : v > 8 ? 12 : v; c.stun = null; c.vy = 4 * k - v; c.y += .05; c.air = c.free = true; c.drift = 0; }
  /** Fire on karts and explosions, for fx. */
  show(out, eye, fov) {
    const T = this.T, rnd = n => { const x = Math.sin(n * 12.9898) * 43758.5453; return x - floor(x); }; for (const c of T.list) if (c.stun?.kind === 'OnFire' && c.p) blaze(out.fire, c.p, T.t, c.i);
    for (const [n, b] of this.booms.entries()) { const a = T.t - b.t, u = a / .8; if (hypot(b.x - eye[0], b.y - eye[1], b.z - eye[2]) * fov > 260) continue; for (let j = 0; j < 46; j++) { const s = n * 71 + j, y = rnd(s + 1) * 6.283, e = rnd(s + 2) * 1.5, r = (1 + 3.2 * rnd(s + 3)) * b.size * (1 - exp(-a * 7)), x = [b.x + Math.cos(y) * Math.cos(e) * r, b.y + .3 + Math.sin(e) * r, b.z + Math.sin(y) * Math.cos(e) * r]; if (a < .45) out.fire.push(...x, (.5 + .7 * rnd(s + 4)) * b.size, 1, .55 - .5 * u, .12, .45 * (1 - a / .45)); out.smoke.push(...x.map((v, i) => i === 1 ? v + a * 1.5 : v), (.7 + 1.5 * u) * b.size, .2, .19, .18, .5 * (1 - u)); } }
  }
}
/** A place in a prop's own axes. */
function local(p, at) { const m = new Float32Array(12); matrix(m, 0, p, p.y); const k = p.s * p.s, d = [at[0] - m[3], at[1] - m[7], at[2] - m[11]]; return [0, 1, 2].map(j => (m[j] * d[0] + m[4 + j] * d[1] + m[8 + j] * d[2]) / k); }
/** The nearest point of some triangles to l, if within r: { at, n: from it to l, deep }. */
function near(T, l, r) {
  let best = r * r, at = null, back = null; for (let i = 0; i < T.length; i += 9) {
    let out = false; for (let j = 0; j < 3; j++) { const a = T[i + j], b = T[i + 3 + j], c = T[i + 6 + j]; if (min(a, b, c) > l[j] + r || max(a, b, c) < l[j] - r) { out = true; break; } } if (out) continue; const p = closest(T, i, l), d = (p[0] - l[0]) ** 2 + (p[1] - l[1]) ** 2 + (p[2] - l[2]) ** 2; if (d < best) { best = d; at = p; back = i; } }
  if (!at) return null; let n = [l[0] - at[0], l[1] - at[1], l[2] - at[2]], d = hypot(...n); if (d < 1e-6) { const i = back, u = [0, 1, 2].map(j => T[i + 3 + j] - T[i + j]), v = [0, 1, 2].map(j => T[i + 6 + j] - T[i + j]); n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]]; const k = hypot(...n) || 1; return { at, n: n.map(x => x / k), deep: r }; } return { at, n: n.map(x => x / d), deep: r - d };
}
function closest(T, i, p) {
  const a = [T[i], T[i + 1], T[i + 2]], b = [T[i + 3], T[i + 4], T[i + 5]], c = [T[i + 6], T[i + 7], T[i + 8]], sub = (x, y) => [x[0] - y[0], x[1] - y[1], x[2] - y[2]], dot = (x, y) => x[0] * y[0] + x[1] * y[1] + x[2] * y[2], on = (x, u, t) => [x[0] + u[0] * t, x[1] + u[1] * t, x[2] + u[2] * t], ab = sub(b, a), ac = sub(c, a), ap = sub(p, a), d1 = dot(ab, ap), d2 = dot(ac, ap); if (d1 <= 0 && d2 <= 0) return a;
  const bp = sub(p, b), d3 = dot(ab, bp), d4 = dot(ac, bp); if (d3 >= 0 && d4 <= d3) return b; const vc = d1 * d4 - d3 * d2; if (vc <= 0 && d1 >= 0 && d3 <= 0) return on(a, ab, d1 / (d1 - d3 || 1)); const cp = sub(p, c), d5 = dot(ab, cp), d6 = dot(ac, cp); if (d6 >= 0 && d5 <= d6) return c;
  const vb = d5 * d2 - d1 * d6; if (vb <= 0 && d2 >= 0 && d6 <= 0) return on(a, ac, d2 / (d2 - d6 || 1)); const va = d3 * d6 - d5 * d4; if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0) return on(b, sub(c, b), (d4 - d3) / (d4 - d3 + d5 - d6 || 1)); const k = 1 / (va + vb + vc || 1); return [0, 1, 2].map(j => a[j] + ab[j] * vb * k + ac[j] * vc * k);
}
