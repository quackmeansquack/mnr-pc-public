// What a kart in motion shows around it, in replays and behind the editor's test karts: flames out of the exhausts, smoke and marks of a drift,
// sparks, and the game's own race camera. All of it comes from where the kart was, so any moment looks the same however you get there.
const { min, max, hypot, floor, sin, cos, atan2 } = Math, clamp = (v, a, b) => min(b, max(a, v)), lerp = (a, b, k) => a + (b - a) * k;
export const rnd = n => { let x = Math.imul(n ^ n >>> 15, 0x2c1b3c6d); x = Math.imul(x ^ x >>> 12, 0x297a2d39); return ((x ^ x >>> 15) >>> 0) / 4294967296; };
export const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
/** A place of a kart's own (right, ahead, up) in the world. */
const from = (q, l) => { const x = cross(q.f, q.u); return [0, 1, 2].map(i => [q.x, q.y, q.z][i] + x[i] * l[0] + q.f[i] * l[1] + q.u[i] * l[2]); };
/** Where its wheels are in its own axes, the back ones first. p: { x, y, z, f, u }, nodes: of the kart (cars.js) or null. */
export function wheels(p, nodes) {
  return nodes ? [4, 5, 2, 3].map(i => nodes[i]).filter(Boolean).map(m => { const a = [m[3] - p.x, m[11] - p.y, -m[7] - p.z], f = a[0] * p.f[0] + a[1] * p.f[1] + a[2] * p.f[2], u = a[0] * p.u[0] + a[1] * p.u[1] + a[2] * p.u[2], q = cross(p.f, p.u); return [a[0] * q[0] + a[1] * q[1] + a[2] * q[2], f, u]; }) : [[-.35, -.46, 0], [.35, -.46, 0], [-.35, .46, 0], [.35, .46, 0]];
}
const HZ = 90;
/**
 * One kart's flames, smoke and marks at t, seen from e. out: { fire, smoke, marks }.
 * k: { seed, p: where it is now, four: its wheels, pipes: its exhausts or null, burn: whether they burn, start: when it all began,
 * at(u): [where it was, what it did (1 drifting, 4 scraping along something)] or null, side(u): on which side it scrapes, trail: where it drifted lately, [t, place] or null between two stretches }.
 */
export function effects(out, k, t, e) {
  const { fire, smoke, marks } = out, { seed: s, p, four } = k, back = four.slice(0, 2);
  // boost: a white heart in orange, red at the edge, out of both pipes; it flickers
  if (k.burn) for (const [x, y, z] of k.pipes || [[-.24, back[0][1] - .08, .17], [.24, back[0][1] - .08, .17]]) { const f = floor(t * 60) * 97 + s * 31 + (x > 0 ? 7 : 0), L = .85 + .4 * rnd(f); for (let j = 0; j < 24; j++) { const v = j / 23, w = .125 * (1 - v) ** .7 * (.7 + 1.9 * v * (1 - v)), k = 1 - .75 * v * v, c = from(p, [x + (rnd(f + j) - .5) * .05 * v, y - v * L, z + (rnd(f + 40 + j) - .5) * .05 * v]); fire.push(...c, w * 2.3, .8, .09, .02, .15 * k, ...c, w * 1.5, 1, .34, .06, .2 * k); if (v < .7) fire.push(...c, w * .95, 1, .82, .52, .34 * k); } }
  const n1 = floor(t * HZ); for (let n = n1; n > n1 - HZ * .9; n--) {
    const u = n / HZ, age = t - u; if (u < k.start) break; const a = k.at(u); if (!a) continue; const [q, g] = a, h = n * 64 + s * 7919;
    if (g & 1) { for (const [j, w] of back.entries()) { if (age < .5) { const c = from(q, [w[0] + (rnd(h + 6 + j) - .5) * .3, w[1] - .15, w[2] - .04 + age * .16]), l = hypot(c[0] - e[0], c[1] - e[1], c[2] - e[2]), k = (1 - age / .5) * min(1, age * 40) * clamp((l - 1.1) / 2.2, 0, 1), a = .62 * k; if (a > .004) smoke.push(...c, .26 + age * .85, .66, .65, .58, a); } } }
    if (g & 4 && age < .35) { const d = k.side(u), x = cross(q.f, q.u); for (let j = 0; j < 3; j++) { const v = [-d * (.4 + 2.2 * rnd(h + 11 + j)), -2 - 7 * rnd(h + 13 + j), .4 + 2.6 * rnd(h + 15 + j)], k = 1 - age / .35, o = from(q, [d * .5, .35, .12]); for (let m = 0; m < 5; m++) { const b = max(0, age - m * .008); fire.push(...o.map((c, n) => c + (x[n] * v[0] + q.f[n] * v[1] + q.u[n] * v[2]) * b - (n === 1 ? 4.9 * b * b : 0)), .016 + .02 * k, 1.1 * k, (.5 + .35 * k) * k, .12 * k, k * .8); } } }
  }
  // tyre marks of the last seconds
  if (k.trail) for (const w of four) { let was = null; for (const a of k.trail) { if (!a) { was = null; continue; } const [T, q] = a, c = from(q, [w[0], w[1], w[2] - .15]), x = cross(q.f, q.u), k = min(1, (MARKS - (t - T)) / 3), now = [c.map((v, j) => v - x[j] * .1), c.map((v, j) => v + x[j] * .1), k, c]; if (was && hypot(c[0] - was[3][0], c[2] - was[3][2]) < 5) marks.push(...was[0], was[2], -1, ...was[1], was[2], 1, ...now[0], k, -1, ...was[1], was[2], 1, ...now[1], k, 1, ...now[0], k, -1); was = now; } }
}
/** A kart on fire. */
export function blaze(fire, p, t, seed) { const f = floor(t * 60) + seed * 131; for (let j = 0; j < 30; j++) { const v = (j / 30 + t * 2.1) % 1; fire.push(p[0] + (rnd(f * 3 + j) - .5) * 1.1 * (1 - v * .5), p[1] + .35 + v * 1.7, p[2] + (rnd(f * 7 + j + 9) - .5) * 1.1 * (1 - v * .5), .34 * (1 - v * .6), 1, .42 - .22 * v, .08, .3 * (1 - v) + .04); } }
/** How long marks stay, in seconds. */
export const MARKS = 9;

/** The game's own race view of a kart: behind and above it, slow to follow its turns, further round in a drift, wider with speed. The sizes are from the
 *  game's camera table, how quickly each follows was measured in a race. It is worked out from the last two seconds each time.
 *  get(i): where the kart was i thirtieths of a second from now (0 or less), { x, y, z, f, drift, fire, air }, or null. fast(i): how fast it was, for the start. */
export const PIT = .272, DIST = 3.13;
export function follow(get, fast) {
  const H = 1 / 30, n = 60, near = 1 - Math.exp(-H / .3), slow = 1 - Math.exp(-H / .45), mid = 1 - Math.exp(-H / .2); let was = null, lift = 0, wider = 0, h = 0, lagged = 0, slipD = 0, slipN = 0, side = 0, yaw = 0, rate = 0, hill = 0, drift = 0, speed = 0, gain = 0, burn = 0, steep = 0;
  for (let i = -n; i <= 0; i++) {
    const q = get(i); if (!q) { was = null; continue; } const flat = hypot(q.f[0], q.f[2]) || 1; let g = atan2(-q.f[2], q.f[0]); steep = Math.asin(clamp(q.f[1], -1, 1));
    if (!was || hypot(q.x - was.x, q.y - was.y, q.z - was.z) > 6) { h = lagged = g; slipD = slipN = side = yaw = rate = drift = burn = wider = lift = gain = 0; speed = fast(i); hill = steep; was = q; continue; }
    g = h + Math.atan2(Math.sin(g - h), Math.cos(g - h)); const vx = (q.x - was.x) / H, vz = (q.z - was.z) / H, v = hypot(vx, vz), fx = q.f[0] / flat, fz = q.f[2] / flat, on = q.drift, slip = v > 5 ? clamp(atan2(vx * fz - vz * fx, vx * fx + vz * fz), -1.2, 1.2) : 0;
    rate = (g - h) / H; h = g; lagged += (h - lagged) * near; slipD += (on * slip - slipD) * slow; slipN += ((1 - on) * slip - slipN) * slow; side += (on * Math.sign(slip) - side) * slow; yaw += (rate - yaw) * slow;
    const sp = speed + (v - speed) * mid; gain += (clamp((sp - speed) / H, -15, 15) - gain) * slow; speed = sp; hill += (steep - hill) * mid; drift += (on - drift) * mid; const fire = q.fire; burn += (fire - burn) * mid; wider += (burn - wider) * mid; lift += ((fire ? .22 : q.air ? .1 : 0) - lift) * slow; was = q;
  }
  const k = clamp(speed / 35, 0, 1), wide = lerp(95 + 10 * k * k * (3 - 2 * k), 122, wider), up = max(hill, 0), down = min(hill, 0), pit = PIT - .116 * up - .468 * down - .14 * steep, back = (3.016 + .049 * gain + .54 * drift) / cos(pit);
  return { a: lagged + .169 * slipD + .015 * slipN + .172 * side - .048 * yaw, pit, back, side: .223 * side + .12 * yaw - .708 * (slipD + slipN), up: 1.626 - .375 * up - .9 * down - .17 * steep - .057 * drift - sin(pit) * back, lift, fov: 2 * Math.atan(Math.tan(wide * Math.PI / 360) / (16 / 9)) };
}
/** The same as a camera: g from follow(), p the kart, turn and raise: how far round and up the player moved it, far: how much further back. */
export function chase(g, p, turn = 0, raise = 0, far = 1) {
  const a = g.a - turn, i = g.pit + raise, d = g.back * far, y = p.y + g.up; return { e: [p.x - cos(a) * cos(i) * d - sin(a) * g.side, y + sin(i) * d, p.z + sin(a) * cos(i) * d - cos(a) * g.side], t: [p.x - sin(a) * g.side, y, p.z - cos(a) * g.side], fov: g.fov, oy: g.lift };
}
