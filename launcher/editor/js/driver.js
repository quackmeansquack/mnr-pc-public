// How a test kart drives: like the game's own racers do. It steers towards a point further on with its front wheels, turns with a little delay, takes bends from
// the inside and runs wide out of them, changes its lane now and then, goes round whoever is slower, drifts through some of the hard bends and sways on its springs.
// All sizes were measured on the racers in recorded races.
import { rnd } from './fx.js';
import { BOOST, BRAKE, push } from './pace.js';
const { sin, cos, tan, atan2, hypot, min, max, abs, sign, sqrt, exp, PI } = Math, clamp = (v, a, b) => v < a ? a : v > b ? b : v, turn = a => atan2(sin(a), cos(a)), soft = (v, a, b) => { const t = clamp((v - a) / (b - a), 0, 1); return t * t * (3 - 2 * t); };
const AXLES = .92, HALF = .7;

/** The way through the bends: for each sample of the road how far to the right of its middle, as a part of half its width. As straight as the road lets it, but not to the edges. */
export function line(g) {
  const n = g.M, S = g.S, o = new Float32Array(n), round = g.d.closed, at = i => round ? (i % n + n) % n : clamp(i, 0, n - 1); if (n < 5) return o;
  const m = S.map(s => .38 * max(0, s.w / 2 - 1.5) * cos(s.b * PI / 180)); for (let k = 0; k < 240; k++) for (let i = 0; i < n; i++) { const a = S[at(i - 1)], b = S[at(i + 1)], s = S[i], oa = o[at(i - 1)], ob = o[at(i + 1)], x = (a.x - a.tz * oa + b.x - b.tz * ob) / 2 - s.x, z = (a.z + a.tx * oa + b.z + b.tx * ob) / 2 - s.z; o[i] = clamp((-x * s.tz + z * s.tx) * .985, -m[i], m[i]); }
  for (let i = 0; i < n; i++) o[i] /= max(1, S[i].w / 2); return o;
}
/** Everything a kart starts with. */
export const fresh = () => ({ x: null, z: 0, dir: 0, rate: 0, want: 0, acc: 0, slip: 0, slipping: 0, steer: 0, lane: 0, aim: 0, next: 0, again: 0, nudge: 0, bend: 0, bold: false, drift: 0, hold: 0, wide: 0, roll: 0, rolling: 0, pitch: 0, pitching: 0, sink: 0, sinking: 0, hang: 0, rise: 0, burst: null, whole: null, back: -9, drop: 0 });

/** One kart goes on by h seconds. w: { road(d, off), line, lim, pace, others, t, L, loop, drift, boost, many }. Gives back how far it came. */
export function drive(c, i, h, w) {
  const { road, L, loop } = w, on = d => loop ? d : clamp(d, 0, L - 1), of = (d, l) => { const g = w.g, a = w.atS(d); return l * g.S[a.i].w / 2; };
  let p = road(c.s, c.off); if (c.x === null) { c.x = p.x; c.z = p.z; c.dir = atan2(p.tz, p.tx); }
  const v = c.v, half = max(.5, p.w / 2 - 1.3), chance = rnd(i * 977 + c.bend * 31 + 5);
  // where to be across the road: the way through the bends, its own lane, and round others
  if (w.t > c.next) { const r = rnd(i * 7919 + (w.t * 8 | 0)); c.next = w.t + 2.5 + 4 * rnd(i * 131 + (w.t * 8 | 0) + 3); c.lane = (r * 2 - 1) * (i ? .5 : .2); }
  let shift = 0, slow = 99; for (const o of w.others) { if (o === c || o.air !== c.air) continue; let d = o.s - c.s; if (loop) d -= Math.round(d / L) * L; const e = c.off - o.off, side = sign(e) || (i % 2 ? 1 : -1); if (d > -.8 && d < 11 && o.v < v + 2 && abs(e) < 1.9) shift += side * (2 - abs(e)) * (1 - max(0, d) / 14); else if (abs(d) < 2.4 && abs(e) < 1.7) shift += side * (1.7 - abs(e)); if (d > 0 && d < 3 && abs(e) < 1) slow = min(slow, o.v * .97); }
  const far = clamp(4 + v * .42, 7, 24), k = road(on(c.s + far * .55), 0).k, l = w.line[w.atS(on(c.s + far)).i], to = clamp(l + c.lane, -.85, .85) * half + clamp(shift, -half, half); c.aim += (clamp(to, -half, half) - c.aim) * min(1, h * 2.2);
  // towards it with the wheels: not at once, and not harder than the tyres hold
  if (w.t > c.again) { const r = rnd(i * 389 + (w.t * 16 | 0)); c.again = w.t + .08 + .17 * rnd(i * 53 + (w.t * 16 | 0) + 7); c.nudge = (r * 2 - 1) * (.35 + .45 * r) * soft(v, 5, 18) * (c.nudge > 0 === r > .5 ? .35 : 1); }
  const T = road(on(c.s + far), c.aim), dx = T.x - c.x, dz = T.z - c.z, dist = hypot(dx, dz) || 1, most = min(3.1, 1.15 * w.pace.grip / max(6, v)), ask = v < 1 ? 0 : clamp(2 * v * sin(clamp(turn(atan2(dz, dx) - c.dir), -1.4, 1.4)) / dist + (c.air ? 0 : c.nudge), -most, most) * (c.air ? .5 : 1);
  c.want += (ask - c.want) * min(1, h / .07); const was = c.rate; c.rate += clamp((c.want - c.rate) / .08, -16, 16) * h; c.dir += c.rate * h; const lat = c.rate * v;
  // as fast as the bends ahead allow
  const pace = 1 - .01 * i + .008 * sin(w.t * .31 + i * 2.1), at = w.atS(c.s), lim = min(w.lim[at.i] * 1.03, w.lim[at.i] + (w.lim[w.g.wrap(at.i + 1)] - w.lim[at.i]) * clamp((c.s - at.s) / (at.d || 1), 0, 1)) * pace, top = (c.boost > 0 ? w.pace.burst : w.pace.top) * pace, vt = min(top, lim, slow, c.stun ? c.stun.v : 99);
  if (!c.fly) { const a = v > vt ? max(-BRAKE * 1.5, (vt - v) / .12) : min((vt - v) / .06, c.boost > 0 ? 19 : push(v, top)); c.acc += (a - c.acc) * min(1, h / .06); c.v = max(0, min(v + c.acc * h, vt * 1.04 + 1)); } else c.acc = 0;
  // a drift: some bends, some of them; the tail comes round and is caught again
  const hard = abs(k) * v * v / w.pace.grip, side = sign(k) || 1; if (hard > .55 && !c.bent) { c.bent = true; c.bend++; c.bold = rnd(i * 977 + c.bend * 31 + 5) < (i ? .2 : .35); } else if (hard < .3) c.bent = false;
  c.hold += h; const go = w.drift && !c.air && v > 14 && c.bold && (c.drift ? hard > .38 && c.drift === side && c.hold < 1.7 : hard > .62 && abs(lat) > .3 * w.pace.grip && c.hold > .9); if (go !== !!c.drift && (!c.drift || c.hold > .45 || c.air)) { c.drift = go ? side : 0; c.hold = 0; if (go) c.wide = .24 + .3 * chance; }
  const slip = c.drift ? c.drift * c.wide * clamp(.6 + hard * .5, .7, 1.3) : clamp(lat * -.0005, -.03, .03); c.slipping += (90 * (slip - c.slip) - 14 * c.slipping) * h; c.slip += c.slipping * h;
  // the front wheels: with the bend, all the way when the tyres are at their end, against it in a drift
  const twitch = .012 * (sin(w.t * 9.1 + i * 3) + sin(w.t * 5.3 + i) + sin(w.t * 13.7 + i * 5)) * soft(v, 3, 12), full = soft(abs(ask) / most, .86, 1) * soft(abs(lat), 14, 26), st = c.drift ? -c.slip * 1.7 + c.want * .05 : atan2(AXLES * c.want, max(5, v)) + clamp((c.want - c.rate) * .34, -.36, .36) + sign(ask) * .48 * full + twitch; c.steer += (clamp(st, -.95, .95) - c.steer) * min(1, h / .075);
  // on, and where that is on the road
  const flat = 1 / sqrt(1 + (c.lie || 0) ** 2), go1 = c.v * h * flat; c.x += cos(c.dir) * go1; c.z += sin(c.dir) * go1; const s0 = c.s; let s = c.s + cos(turn(c.dir - atan2(p.tz, p.tx))) * go1, off = c.off;
  for (let j = 0; j < 2; j++) { p = road(on(s), off); const ex = c.x - p.x, ez = c.z - p.z; s += clamp(ex * p.tx + ez * p.tz, -3, 3); off += (-ex * p.tz + ez * p.tx) / max(.3, cos(p.b * PI / 180)); }
  const edge = max(.5, p.w / 2 - .8); if (abs(off) > edge) { off = clamp(off, -edge, edge); const q = road(on(s), off), r = atan2(q.tz, q.tx); c.dir += turn(r - c.dir) * min(1, h * 9); c.x = q.x; c.z = q.z; }
  if (hypot(c.x - p.x, c.z - p.z) > 5) { c.x = null; off = clamp(off, -half, half); } c.off = off;
  return s - s0;
}
/** The body on its springs: it leans out of a bend, squats and dives, and gives way over bumps. up: how much faster the ground under it went up since last time. */
export function sway(c, i, h, up) {
  const lat = c.air ? 0 : clamp(c.rate * c.v, -60, 60), n = c.s, live = soft(c.v, 2, 16) * (c.air ? 0 : 1);
  const roll = -.0021 * lat + live * .007 * (sin(n * .43 + i * 2) + sin(n * .97 + i)), pitch = clamp(c.acc, -25, 20) * .0011 + live * .004 * sin(n * .61 + i * 4);
  c.rolling += (150 * (roll - c.roll) - 12 * c.rolling) * h; c.roll += c.rolling * h; c.pitching += (170 * (pitch - c.pitch) - 13 * c.pitching) * h; c.pitch += c.pitching * h;
  c.sinking += (-200 * (c.sink - live * .010 * (sin(n * .52 + i) + sin(n * 1.31 + i * 3))) - 13 * c.sinking) * h - clamp(up, -3, 3) * .32; c.sink = clamp(c.sink + c.sinking * h, -.1, .09); if (abs(c.sink) > .088) c.sinking *= .5;
  c.hang += ((c.air ? 1 : 0) - c.hang) * min(1, h * (c.air ? 14 : 30));
}
