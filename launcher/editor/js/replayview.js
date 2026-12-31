// The replay viewer: a recorded race on its own track, with the real karts, drivers and objects.
import { makeGL } from './gl.js';
import { daylight } from './real.js';
import { Game } from './game.js';
import { Scene } from './scene.js';
import * as M from './doc.js';
import * as K from './track.js';
import { World, LAUNCHER, sky } from './world.js';
import { Replay, STATE, NSTATE, PROP } from './replay.js';
import { Res, Cars, seen } from './cars.js';
import { readActing } from './acting.js';
import { readParts, Faces } from './faces.js';
import { Watch, readMiens, mienAt } from './gestures.js';
import { fullScreen } from './full.js';
import { effects as around, wheels, follow, chase, cross, blaze, MARKS, PIT, DIST } from './fx.js';
import { WeaponFx, solid, flown, HELD } from './weapons.js';
import { Tags } from './tags.js';
import { Wrecks } from './wrecks.js';
import { Hud } from './hud.js';

const $ = s => document.querySelector(s), { min, max, abs, floor, ceil, round, hypot, sin, cos, atan2, PI, exp } = Math, clamp = (v, a, b) => min(b, max(a, v)), lerp = (a, b, k) => a + (b - a) * k;
const esc = s => String(s).replace(/[&<>"]/g, c => '&#' + c.charCodeAt(0) + ';'), post = (p, o) => fetch(p, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(o || {}) }).then(async r => { const j = await r.json().catch(() => ({})); if (!r.ok) throw new Error(j.error || 'That did not work.'); return j; });
const file = new URLSearchParams(location.search).get('file') || '', C = {}, NODE = NSTATE;
const S = window.replay = { t: 0, on: false, speed: 1, who: 0, cam: 'chase', names: true, hud: false, split: false, picks: null, pad: false, yaw: 0, pit: .272, dist: 3.13, free: null, zoom: 1 };
let Q, gl, scene, world, cars, res, dirty = true, last = 0, sets = [], ends = null, PM = null, cam = null;

// ---- start ----
const say = s => $('#bootmsg').textContent = s;
const fail = e => { console.error(e); $('#boot').hidden = false; say(e.message || String(e)); $('#bootback').hidden = false; };
const full = fullScreen($('#bfull'), () => true), leave = () => post('/api/replay/close').catch(() => { }); $('#back').onclick = $('#bootback').onclick = leave;
function colours(name) { const t = LAUNCHER.find(t => t[0] === name) || LAUNCHER[0], v = t[2].split(' '), r = document.documentElement.style; 'bg panel hi line text sub acc on acc2'.split(' ').forEach((k, i) => { r.setProperty('--' + k, v[i]); C[k] = v[i]; }); Object.assign(C, t[1] ? { good: '#2e8b57', bad: '#c23b2c' } : { good: '#4cc38a', bad: '#ef6a5b' }); r.setProperty('--good', C.good); r.setProperty('--bad', C.bad); r.colorScheme = t[1] ? 'light' : 'dark'; }

(async () => {
  try {
    const game = new Game(), [b] = await Promise.all([fetch('/api/replay?file=' + encodeURIComponent(file)).then(async r => { if (!r.ok) throw new Error((await r.json().catch(() => ({}))).error || 'The replay could not be read.'); return r.arrayBuffer(); }), game.load(say)]);
    colours(game.info.theme); S.mph = game.info.mph === true; say('Reading the race'); const held = new Watch(); Q = await Replay.open(b, k => say(`Reading the race, ${round(k * 100)}%`), false, f => held.add(f, STATE));
    gl = makeGL($('#cv')); if (!gl) throw new Error('The 3D view needs WebGL 2. Update your graphics driver.'); size();
    say('Building the track'); await new Promise(r => setTimeout(r, 30)); scene = new Scene(game, gl, () => { dirty = true; if (scene.again && world && !scene.busy) { scene.again = false; world.cover(); } }); scene.lift = .012; scene.solid = (pos, index) => wall({ mats: [1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0], l: [0] }, { meshes: [{ material: '', pos, index }] }); res = new Res(gl); await scene.real();
    let info = null; if (Q.track) try { info = Q.cmd ? K.readInfo(Q.cmd) : null; const D = M.fromTrack(K.read(Q.track), game.pieces, info || {}); D.name = info?.name || 'Track'; world = new World(game, gl, scene, D); world.build(); gl.tod = Q.info?.light?.length === 60 ? Float32Array.from(Q.info.light, (v, i) => i === 3 || i === 55 ? 1 : v) : /* (shadows and spots are still off as a race starts) */ daylight(D.world); } catch (e) { console.warn('track', e); }
    Object.assign(S, { Q, gl, scene, world, spot }); S.D = world?.D; $('#title').textContent = /^Tour\dRace\d$/i.test(info?.name || '') && game.text(info.name) || tidy(info?.name) || (Q.info.track ? 'Track ' + Q.info.track : 'Race'); const d = new Date(Q.info.date); $('#about').textContent = [info?.creator && 'by ' + info.creator, Q.info.extreme && 'Extreme', Q.info.online && 'online', isNaN(d) ? '' : d.toLocaleString(undefined, { dateStyle: 'medium', timeStyle: 'short' })].filter(Boolean).join(', '); document.title = $('#title').textContent;
    if (world) res.track = id => game.texture(id, game.packOf(world.D.theme)).catch(() => null); say('Loading karts and drivers'); S.cars = cars = new Cars(gl, res, Q); prepare(); faces(held).then(() => dirty = true); S.shots = Q.shots.map(flown); S.armed = !!Q.info.weapons || !!Q.shots.length; if (S.armed) { S.fx = new WeaponFx(gl, res); S.fx.load().then(() => dirty = true); } await props();
    if (/[\\/]saved[\\/]|^saved/.test(file)) saved();
    S.who = Math.max(0, Q.racers.findIndex(r => r?.type === 1)); S.t = Q.start; ui(); $('#boot').hidden = true; S.on = true; last = performance.now(); requestAnimationFrame(tick); addEventListener('resize', () => { size(); dirty = true; });
  } catch (e) { fail(e); }
})();
function size() { const r = min(2, devicePixelRatio || 1); for (const c of [$('#cv'), $('#ov')]) { c.width = round(innerWidth * r); c.height = round(innerHeight * r); } S.r = r; }

// ---- the drivers' faces: which parts they have is in their characters' files, what they did with them in how they moved ----
async function faces(held) {
  const get = async p => { const d = await res.get(p); if (!d) throw new Error('Could not read ' + p.slice(6)); return d; };
  try { cars.faces = new Faces(res, readParts(await get('/game/GLOBAL-KART/PARTS.BIN'))); } catch (e) { console.warn('Drivers keep one face', e); }
  await cars.load(); if (!cars.faces) return; dirty = true; try { const A = S.rules = await readActing(get); S.miens = await readMiens(held, A, S.go); S.script = A.faces; } catch (e) { console.warn('Drivers keep one face', e); }
  await Promise.all(cars.cars.map(c => c.face?.load()));
}

// ---- what is known of the whole race before it is shown ----
const at = (i, s) => Q.sum.at[i][s], X = 1 / 4096;
/** Where a racer is at any time, from the frames' own numbers: view axes, turn of the kart, or null. */
function spot(s, t) {
  const i = Q.index(t), j = min(i + 1, Q.sum.n - 1), a = at(i, s), b = at(j, s); if (!a || !a[0]) return null; let k = j > i ? clamp((t - Q.sum.t[i]) / (Q.sum.t[j] - Q.sum.t[i] || 1), 0, 1) : 0, c = b && b[0] ? b : a; if (abs(a[NODE] - c[NODE]) + abs(a[NODE + 1] - c[NODE + 1]) > 4096 * 6) k = 0;
  const q = n => lerp(a[NODE + n], c[NODE + n], k); let x = q(3), y = q(4), z = q(5), w = q(6); const l = hypot(x, y, z, w) || 1; x /= l; y /= l; z /= l; w /= l;
  return { x: q(0) * X, y: q(2) * X, z: -q(1) * X, f: [1 - 2 * (y * y + z * z), 2 * (x * z - y * w), -2 * (x * y + z * w)], u: [2 * (x * z + y * w), 1 - 2 * (x * x + y * y), -2 * (y * z - x * w)], v: a };
}
function prepare() {
  const T = Q.sum.t, n = Q.sum.n; S.laps = []; S.best = [];
  S.way = Q.racers.map((r, s) => { const w = new Float32Array(n); let d = 0; for (let i = 1; i < n; i++) { const a = at(i - 1, s), b = at(i, s); if (a && b && a[0] && b[0]) { const e = hypot(a[NODE] - b[NODE], a[NODE + 1] - b[NODE + 1], a[NODE + 2] - b[NODE + 2]) * X; if (e < 6) d += e; } w[i] = d; } return w; });
  // in the air: falling freely (the game's marks and dust stop there)
  S.air = Q.racers.map((r, s) => { const o = new Uint8Array(n); for (let i = 6; i < n - 6; i++) { const a = at(i - 6, s), b = at(i, s), c = at(i + 6, s), d = (T[i + 6] - T[i - 6]) / 2; if (a && b && c && a[0] && b[0] && c[0] && d > .05 && d < .2 && (a[NODE + 2] - 2 * b[NODE + 2] + c[NODE + 2]) * X / (d * d) < -14) o.fill(1, i - 3, i + 9); } return o; });
  S.speedOf = (s, t) => { const i = Q.index(t), a = max(0, i - 6), b = min(n - 1, i + 6); return b > a ? (S.way[s][b] - S.way[s][a]) / (T[b] - T[a] || 1) : 0; };
  Q.racers.forEach((r, s) => { const l = []; let was = null; for (let i = 0; i < n; i++) { const a = at(i, s); if (!a || !a[0]) continue; if (was !== null && a[STATE.last] !== was && a[STATE.last] > 0) l.push({ t: T[i], ms: a[STATE.last] }); was = a[STATE.last]; } S.laps.push(l); });
  S.go = 0; for (let i = 0; i < n; i++) if (Q.sum.at[i].some(a => a && a[STATE.time] > 0)) { S.go = T[i]; break; }
  S.done = Q.racers.map((r, s) => { let t = 0; for (let i = n - 1; i >= 0; i--) { const a = at(i, s); if (!a || !a[0]) continue; if (!a[STATE.done]) break; t = T[i]; } return t; });   // (it also blinks at the end of each lap)
  S.wrecks = new Wrecks(Q, { at, spot, air: S.air, go: S.go, speed: S.speedOf, low: world ? (x, y, z) => { const l = [under(x, -y), ground(x, -y)].filter(h => h < z + 1.2); return l.length ? max(...l) : -1e4; } : null });
}

// ---- the track's objects, where they were in the race ----
async function props() {
  const by = new Map(); Q.props.forEach((p, i) => { const k = p.id + (Q.moves.has(i) ? 'm' : ''); (by.get(k) || by.set(k, { id: p.id, moves: Q.moves.has(i), l: [] }).get(k)).l.push(i); }); let left = by.size, all = by.size; S.missing = []; const jobs = [];
  for (const g of by.values()) jobs.push((async () => {
    const m = await res.model(g.id); if (!m) { S.missing.push(g.id); return; }
    const e = { key: 'p' + g.id + (g.moves ? 'm' : ''), meshes: await solid(gl, res, m), l: g.l, moves: g.moves, mats: new Float32Array(12 * g.l.length) }; if (!e.meshes.length) return; sets.push(e); if (!g.moves) { stand(e, i => Q.props[i].first); wall(e, m); } else { const f = new Float32Array(e.mats.length); g.l.forEach((i, n) => row(f, 12 * n, Q.props[i].first, 0, Q.props[i].first, 0, 0)); wall({ mats: f, l: g.l }, m); } /* (what moves, where it starts) */ dirty = true;
  })().finally(() => { left--; if (all > 40) say(`Loading the track's objects, ${all - left} of ${all}`); }));
  await Promise.race([Promise.all(jobs), new Promise(r => setTimeout(r, 6000))]); Promise.all(jobs).then(() => dirty = true);
}
// what stands still can hide a racer from a camera beside the track: each object's way back from the world to its own axes, and its triangles
const walls = [];
function wall(e, m) {
  const l = m.meshes.filter(x => !/_trans|glow|shadow|collision/i.test(x.material) && x.index.length); if (!l.length) return; const lo = [1e9, 1e9, 1e9], hi = [-1e9, -1e9, -1e9]; for (const x of l) for (let i = 0; i < x.pos.length; i++) { const v = x.pos[i], k = i % 3; if (v < lo[k]) lo[k] = v; if (v > hi[k]) hi[k] = v; }
  const M = e.mats, mid = lo.map((v, k) => (v + hi[k]) / 2), size = hypot(...lo.map((v, k) => hi[k] - v)) / 2;
  for (let n = 0; n < e.l.length; n++) { const o = 12 * n, a = M[o], b = M[o + 1], c = M[o + 2], d = M[o + 4], f = M[o + 5], g = M[o + 6], h = M[o + 8], i = M[o + 9], j = M[o + 10], D = a * (f * j - g * i) - b * (d * j - g * h) + c * (d * i - f * h); if (abs(D) < 1e-9) continue;
    walls.push({ l, lo, hi, r: size * max(hypot(a, d, h), hypot(b, f, i), hypot(c, g, j)), at: [0, 4, 8].map(k => M[o + k] * mid[0] + M[o + k + 1] * mid[1] + M[o + k + 2] * mid[2] + M[o + k + 3]), t: [M[o + 3], M[o + 7], M[o + 11]], v: [f * j - g * i, c * i - b * j, b * g - c * f, g * h - d * j, a * j - c * h, c * d - a * g, d * i - f * h, b * h - a * i, a * f - b * d].map(q => q / D) }); }
  sides.clear(); cuts.clear();
}
/** The objects near a place. */
const near = (p, far) => walls.filter(w => hypot(w.at[0] - p.x, w.at[1] - p.y, w.at[2] - p.z) < w.r + far);
/** Whether one of them stands between two points. */
function hidden(a, b, list) {
  const d = [b[0] - a[0], b[1] - a[1], b[2] - a[2]], L = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
  for (const w of list) {
    const e = [w.at[0] - a[0], w.at[1] - a[1], w.at[2] - a[2]], k = clamp((e[0] * d[0] + e[1] * d[1] + e[2] * d[2]) / L, 0, 1); if (hypot(e[0] - d[0] * k, e[1] - d[1] * k, e[2] - d[2] * k) > w.r) continue;
    const v = w.v, s = [a[0] - w.t[0], a[1] - w.t[1], a[2] - w.t[2]], O = [0, 3, 6].map(i => v[i] * s[0] + v[i + 1] * s[1] + v[i + 2] * s[2]), R = [0, 3, 6].map(i => v[i] * d[0] + v[i + 1] * d[1] + v[i + 2] * d[2]); let t0 = 0, t1 = 1; for (let i = 0; i < 3; i++) { if (abs(R[i]) < 1e-9) { if (O[i] < w.lo[i] || O[i] > w.hi[i]) t1 = -1; continue; } const x = (w.lo[i] - O[i]) / R[i], y = (w.hi[i] - O[i]) / R[i]; t0 = max(t0, min(x, y)); t1 = min(t1, max(x, y)); } if (t0 > t1) continue;
    for (const m of w.l) { const P = m.pos, I = m.index; for (let i = 0; i < I.length; i += 3) {
      const p = 3 * I[i], q = 3 * I[i + 1], r = 3 * I[i + 2], ax = P[q] - P[p], ay = P[q + 1] - P[p + 1], az = P[q + 2] - P[p + 2], bx = P[r] - P[p], by = P[r + 1] - P[p + 1], bz = P[r + 2] - P[p + 2], hx = R[1] * bz - R[2] * by, hy = R[2] * bx - R[0] * bz, hz = R[0] * by - R[1] * bx, D = ax * hx + ay * hy + az * hz; if (abs(D) < 1e-12) continue;
      const sx = O[0] - P[p], sy = O[1] - P[p + 1], sz = O[2] - P[p + 2], u = (sx * hx + sy * hy + sz * hz) / D; if (u < 0 || u > 1) continue; const qx = sy * az - sz * ay, qy = sz * ax - sx * az, qz = sx * ay - sy * ax, x = (R[0] * qx + R[1] * qy + R[2] * qz) / D; if (x < 0 || u + x > 1) continue; const t = (bx * qx + by * qy + bz * qz) / D; if (t > 0 && t < .97) return true;
    } }
  }
  return false;
}
const R12 = new Float32Array(12);
function row(o, at, v, a, w, b, k) { // (13 numbers: three rows of the turn and size, the place, whether it is shown)
  const g = i => (v[a + i] + (w[b + i] - v[a + i]) * k); for (let r = 0; r < 3; r++) { R12[4 * r] = g(r) / 16384; R12[4 * r + 1] = g(3 + r) / 16384; R12[4 * r + 2] = g(6 + r) / 16384; R12[4 * r + 3] = g(9 + r) / 4096; } seen(o, at, R12);
}
function stand(e, of) { let n = 0; for (const i of e.l) { const v = of(i); if (!v || !v[12]) continue; row(e.mats, 12 * n++, v, 0, v, 0, 0); } gl.put(e.key, e.meshes, e.mats.subarray(0, 12 * n)); }
function move(a, b, k) {
  const A = a.block, B = b.block, ia = A.where ||= new Map(A.moving.map((m, i) => [m, i])), ib = B.where ||= new Map(B.moving.map((m, i) => [m, i])), na = A.moving.length * PROP, nb = B.moving.length * PROP;
  for (const e of sets) { if (!e.moves) continue; let n = 0; for (const i of e.l) { const x = ia.get(i), y = ib.get(i); let v = A.props, p = x * PROP + a.f * na, w = B.props, q = y * PROP + b.f * nb; if (x === undefined) { v = rest(a, i); p = 0; } if (y === undefined || B !== A && x === undefined) { w = v; q = p; }
    if (!v[p + 12]) continue; let h = k; if (abs(v[p + 9] - w[q + 9]) + abs(v[p + 10] - w[q + 10]) + abs(v[p + 11] - w[q + 11]) > 4096 * 8) h = 0; row(e.mats, 12 * n++, v, p, w, q, h); } gl.put(e.key, e.meshes, e.mats.subarray(0, 12 * n)); }
}
/** Where an object that hasn't moved so far stands. (Once it has, every later part of the file has it.) */
const rest = (a, i) => Q.props[i].first;

// ---- cameras (each from the time alone, so jumping about gives the same picture) ----
const under = (x, z) => world ? world.floor(x, z) : -1e4, ground = (x, z) => world ? world.land.at(x, z) : -1e4;
function mean(s, t, back, ahead, n = 9) { const p = { x: 0, y: 0, z: 0, f: [0, 0, 0] }, now = spot(s, t); let c = 0; if (!now) return null; for (let i = 0; i < n; i++) { const q = spot(s, clamp(t - back + (back + ahead) * i / (n - 1), Q.start, Q.end)); if (!q || hypot(q.x - now.x, q.z - now.z) > 60 * (back + ahead) + 3) continue; c++; p.x += q.x; p.y += q.y; p.z += q.z; for (let k = 0; k < 3; k++) p.f[k] += q.f[k]; } if (!c) return now; p.x /= c; p.y /= c; p.z /= c; const l = hypot(...p.f) || 1; p.f = p.f.map(v => v / l); return p; }
const sides = new Map();
/** A racer's way cut into shots: each at least SHOT seconds and 62 m, so the faster the kart, the longer the stretch. */
const SHOT = 2.4, cuts = new Map();
function shots(s) {
  let c = cuts.get(s); if (c) return c; const w = S.way[s], T = Q.sum.t, n = w.length; c = [0]; let a = 0; for (let i = 1; i < n; i++) if (w[i] - w[a] >= 62 && T[i] - T[a] >= SHOT) c.push(a = i); if (c.length > 1 && T[n - 1] - T[a] < SHOT) c.pop(); c.push(n - 1); cuts.set(s, c); return c;
}
/** The parts of the road in a tunnel near a place, and whether a point is inside one of them (1), beyond its walls or roof (2) or neither (0). */
const tunnels = (p, far) => world ? world.g.S.filter(a => world.D.pts[a.seg]?.s?.tunnel && hypot(a.x - p.x, a.z - p.z) < far && abs(a.h - p.y) < 25) : [];
function inside(l, x, y, z) {
  let r = 0; for (const a of l) { const dx = x - a.x, dz = z - a.z, on = dx * a.tx + dz * a.tz; if (abs(on) > a.d / 2 + .6) continue; const off = -dx * a.tz + dz * a.tx, h = y - M.roadY(a, off); if (abs(off) > a.w / 2 + 25 || abs(h) > 30) continue; if (abs(off) < a.w / 2 + .7 && h > -.6 && h < 6) return 1; r = 2; } return r;
}
/** Whether the ground, a road or a tunnel's wall is between two points. */
function shutOff(l, a, b) {
  const d = hypot(b[0] - a[0], b[2] - a[2]), step = clamp((l.length ? 1.5 : 3) / (d || 1), l.length ? .015 : .03, .12); let was = l.length ? inside(l, ...a) : 0;
  for (let k = 0; k < .97; k += step) { const X = lerp(a[0], b[0], k), Y = lerp(a[1], b[1], k), Z = lerp(a[2], b[2], k), now = l.length ? inside(l, X, Y, Z) : 0; if (was + now === 3) return true; was = now; if (now === 1) continue; /* (the hill over a tunnel hides nothing in it) */ const up = under(X, Z) - Y; if (ground(X, Z) > Y + .1 || up > -.05 && up < 4.5) return true; } return false;
}
/** The place beside the track for one of them: where the kart is seen for most of the shot and the camera needn't swing round too fast. */
function stand_(s, n) {
  const key = s + ':' + n; let c = sides.get(key); if (c) return c; const cut = shots(s), T = Q.sum.t, t0 = T[cut[n]], t1 = T[cut[n + 1]], w = S.way[s], v = clamp((w[cut[n + 1]] - w[cut[n]]) / max(.1, t1 - t0), 0, 120), g = clamp(v / 30, 1, 2.6), pts = [];
  for (let i = 0; i < 9; i++) { const t = lerp(t0, t1, i / 8), q = spot(s, t); if (q) pts.push({ ...q, at: t }); } if (!pts.length) { c = { e: [0, 60, 90] }; sides.set(key, c); return c; }
  const top = max(...pts.map(q => q.y)), l = [], swing = (x, y, z) => { // (how fast the camera has to turn at most, and how near they come)
    let turn = 0, near_ = 1e9; for (let i = 0; i < pts.length; i++) { const q = pts[i], d = [q.x - x, q.y - y, q.z - z], m = hypot(...d) || 1; near_ = min(near_, m); if (i) { const r = pts[i - 1], e = [r.x - x, r.y - y, r.z - z], h = hypot(...e) || 1; turn = max(turn, Math.acos(clamp((d[0] * e[0] + d[1] * e[1] + d[2] * e[2]) / (m * h), -1, 1)) / max(.02, q.at - r.at)); } } return [turn, near_]; };
  for (const k of [.5, .3, .7]) { const p = pts[Math.round(k * (pts.length - 1))], fl = hypot(p.f[0], p.f[2]) || 1; for (const side of [1, -1]) for (const out of [6, 9, 13, 18]) for (const up of [1.4, 3.2, 6, 10]) {
    const o = out * g, x = p.x - p.f[2] / fl * side * o, z = p.z + p.f[0] / fl * side * o, on = under(x, z), y = max((on > p.y + 4 ? ground(x, z) : on) + up, top - 6 + up, p.y + .5 + up * .3); if (y - p.y > 24) continue; const [turn, near_] = swing(x, y, z);
    l.push({ e: [x, y, z], v: -out * .12 - abs(up - 3) * .5 - max(0, turn - 1.1) * 14 - max(0, 5 - near_) * 6 + (side === (n % 2 ? 1 : -1) ? 1 : 0) + (k === .5 ? .5 : 0) });
  } }
  // in a tunnel it stands inside, by the wall or over the road, somewhere the karts come towards it or drive away from it
  const mid = pts[pts.length >> 1], pipe = tunnels(mid, 60 + v * SHOT), g0 = world?.g; if (pipe.length && pts.some(q => inside(pipe, q.x, q.y + .5, q.z) === 1)) {
    const a = M.nearRoad(g0, pts[0].x, pts[0].z).s.s, b = M.nearRoad(g0, pts[pts.length - 1].x, pts[pts.length - 1].z).s.s, L = g0.L; let len = b - a; if (world.D.closed) len -= Math.round(len / L) * L; const way = Math.sign(len) || 1;
    for (const at of [-9, -4, len * way * .3, len * way * .5, len * way * .7, len * way + 5, len * way + 12, len * way + 20]) { const q = M.atS(g0, a + at * way); if (!q || !world.D.pts[q.seg]?.s?.tunnel) continue; for (const o of [-1, 1, -.5, .5]) for (const up of [1.3, 2.3, 3.4]) { const [x, y0, z] = g0.on(q.seg, q.t, o * (q.w / 2 - 1.2)), y = y0 + .14 + up, [turn, near_] = swing(x, y, z); l.push({ e: [x, y, z], v: -abs(up - 2.3) * .5 - max(0, turn - 1.1) * 14 - max(0, 4 - near_) * 6 }); } }
  }
  l.sort((a, b) => b.v - a.v); let best = null; const about = near(mid, 45 + v * SHOT);
  for (const h of l) { if (best && h.v + 10 * pts.length <= best.v) break; const [x, y, z] = h.e; let seen_ = 0, left = pts.length;
    for (const q of pts) { left--; let ok = shutOff(pipe, [x, y, z], [q.x, q.y + .8, q.z]) ? 0 : 1; if (ok && hidden([x, y, z], [q.x, q.y + .7, q.z], about)) ok = 0; seen_ += ok; if (best && h.v + 10 * (seen_ + left) <= best.v) break; }
    if (best && h.v + 10 * seen_ <= best.v) continue; let shut = 0; // (nothing big right in front of the camera either, even where the kart is still seen)
    for (const q of [pts[1] || mid, mid, pts[pts.length - 2] || mid]) { const d = [q.x - x, q.y + .5 - y, q.z - z], m = hypot(...d) || 1, c = hypot(d[0], d[2]) || 1, w = clamp(3.3 * g / m, .1, .6) * m * .8, r = [-d[2] / c, 0, d[0] / c]; for (const [i, j] of [[-1, .3], [1, .3], [-.5, .45], [.5, .45], [-.7, -.2], [.7, -.2]]) { const b = [x + (d[0] + r[0] * i * w) * .55, y + (d[1] + j * w) * .55, z + (d[2] + r[2] * i * w) * .55]; if (ground(b[0], b[2]) > b[1] + .3 && inside(pipe, ...b) !== 1 || hidden([x, y, z], b, about)) shut++; } }
    const u = h.v + 10 * seen_ - 2.5 * shut; if (!best || u > best.v) best = { v: u, e: h.e, g, seen: seen_ / pts.length };
  }
  c = best || { e: [mid.x, mid.y + 8, mid.z] }; sides.set(key, c); return c;
}
/** The shot a moment falls in. */
function shotAt(s, t) { const c = shots(s), i = Q.index(t); let l = 0, h = c.length - 2; while (l < h) { const m = l + h + 1 >> 1; c[m] <= i ? l = m : h = m - 1; } return max(0, l); }
function look(t, s = S.who) {
  const p = spot(s, t) || Q.racers.map((_, i) => spot(i, t)).find(Boolean), far = 9000; if (!p) return cam || { e: [0, 60, 90], t: [0, 0, 0], fov: .9, near: .3, far, sr: 90 }; const base = { fov: .95, near: .1, far, sr: 38, st: [p.x, p.y, p.z] };
  if (S.cam === 'free') { const f = S.free; return { ...base, e: f.e, t: [f.e[0] - sin(f.yaw) * cos(f.pit), f.e[1] + sin(f.pit), f.e[2] - cos(f.yaw) * cos(f.pit)], fov: f.fov, sr: 110, st: [f.e[0] - sin(f.yaw) * 70, p.y, f.e[2] - cos(f.yaw) * 70] }; }
  if (S.cam === 'side') { const c = stand_(s, shotAt(s, t)), q = mean(s, t, .1, .1) || p; let d = 0, m = 0; for (let i = -4; i <= 4; i++) { const r = spot(s, clamp(t + i * .1, Q.start, Q.end)); if (!r || hypot(r.x - p.x, r.z - p.z) > 60) continue; d += Math.log(max(4, hypot(r.x - c.e[0], r.y - c.e[1], r.z - c.e[2]))); m++; } d = m ? Math.exp(d / m) : 12; /* (the zoom follows the way there over most of a second, so it doesn't snap as a fast kart goes by, and a faster kart gets a wider picture, so the background rushes past no quicker) */ return { ...base, e: c.e, t: [q.x, q.y + .45, q.z], fov: clamp(2 * Math.atan(3.3 * (c.g || 1) / d) / S.zoom, .09, 1.15), sr: 55 }; }
  if (S.cam === 'driver') { const u = p.u, f = p.f, e = [0, 1, 2].map(i => [p.x, p.y, p.z][i] + u[i] * .98 - f[i] * .3); return { ...base, e, t: e.map((v, i) => v + f[i] * 6 - u[i] * 1.5), fov: 1.15 / S.zoom, near: .06 }; }
  if (S.cam === 'map') { const L = S.D ? S.D.size / 2 : 500, b = S.bounds ||= bounds(), w = innerWidth, h = innerHeight - 120, d = max(b.d / h * innerHeight, b.w / w * innerHeight) * .56 / S.zoom, c = S.zoom > 1.3 ? [p.x, p.z] : [b.x, b.z]; return { ...base, e: [c[0], b.y + d / Math.tan(.3), c[1] + .01], t: [c[0], b.y, c[1]], fov: .6, near: 5, far: 14000, sr: L, st: [c[0], b.y, c[1]] }; }
  const g = chase(follow(i => { const u = i ? max(Q.start, t + i / 30) : t, q = i ? spot(s, u) : p; if (!q) return null; const f = q.v[STATE.flags]; return { ...q, drift: f & 1, fire: (f >> 4 & 7) % 4 ? 1 : 0, air: S.air[s][Q.index(u)] }; }, i => S.speedOf(s, max(Q.start, t + i / 30))), p, S.yaw, S.pit - PIT, S.dist / DIST), e = g.e;
  e[1] = max(e[1], under(e[0], e[2]) < p.y + 5 ? under(e[0], e[2]) + .5 : -1e4, ground(e[0], e[2]) < p.y + 6 ? ground(e[0], e[2]) + .4 : -1e4); return { ...base, ...g };
}
function bounds() { let a = 1e9, b = -1e9, c = 1e9, d = -1e9, y = 0, n = 0; for (let i = 0; i < Q.sum.n; i += 30) for (const v of Q.sum.at[i]) if (v && v[0]) { const x = v[NODE] * X, z = -v[NODE + 1] * X; a = min(a, x); b = max(b, x); c = min(c, z); d = max(d, z); y += v[NODE + 2] * X; n++; } return { x: (a + b) / 2, z: (c + d) / 2, w: b - a + 60, d: d - c + 60, y: y / max(1, n) }; }
const cut = c => { S.cam = c; S.zoom = 1; if (c === 'free') { const k = cam || look(S.t), d = k.t.map((v, i) => v - k.e[i]), l = hypot(...d); S.free = { e: k.e.slice(), yaw: atan2(-d[0], -d[2]), pit: Math.asin(d[1] / l), fov: clamp(k.fov, .5, 1.1) }; } dirty = true; ui(); };

// ---- flames, sparks, smoke and marks, from what the game said the kart was doing ----
function effects(t) {
  const out = { fire: [], smoke: [], marks: [] }, T = Q.sum.t, e = cam.e;
  Q.racers.forEach((r, s) => {
    const p = spot(s, t); if (!p) return; const near = hypot(p.x - e[0], p.y - e[1], p.z - e[2]) * cam.fov; if (near > 110) return; const car = cars.cars[s], here = at(Q.index(t), s), g = here?.[0] ? here[STATE.flags] : 0, pipes = Q.info?.racers?.[s]?.pipes, b = g >> 4 & 7; let trail = null;
    if (near < 80) { trail = []; const end = Q.index(t); for (let i = max(0, Q.index(t - MARKS)); i <= end; i += i > end - 6 ? 1 : 3) { const a = at(i, s), q = a && a[STATE.flags] & 1 && !S.air[s][i] ? spot(s, T[i]) : null; trail.push(q && [T[i], q]); } }
    around(out, { seed: s, p, four: wheels(p, car?.on ? car.nodes : null), pipes, burn: pipes ? b && b < 4 : g & 2, start: Q.start, trail, side: u => touch(s, Q.index(u)),
      at: u => { const i = Q.index(u), a = at(i, s); if (!a || !a[0]) return null; let g = a[STATE.flags]; if (S.air[s][i]) g &= ~1; const q = g && spot(s, u); return q ? [q, g] : null; } }, t, e);
  });
  if (S.fx) { const l = []; Q.racers.forEach((r, s) => { const i = Q.index(t), v = at(i, s), h = v?.[0] ? v[STATE.hit] : 0, up = v?.[0] && v[STATE.held] & 256; if (!h && !up) return; const p = spot(s, t); if (!p) return; let j = i; while (h && j > 0 && T[i] - T[j] < 1 && at(j - 1, s)?.[STATE.hit] === h) j--; const q = [p.x, p.y, p.z]; l.push({ p: q, f: p.f, u: p.u, seed: s, shield: !!up, hit: h, since: t - T[j] }); if (h === 16) blaze(out.fire, q, t, s); }); S.fx.show(S.shots.filter(q => t >= q.born && t < q.died + 1.2), l, t, cam); }
  gl.fire = new Float32Array(out.fire); gl.smoke = new Float32Array(out.smoke); gl.marks = new Float32Array(out.marks);
}
/** The side on which something stands against a kart: 1 right, -1 left. */
const touched = new Map();
function touch(s, i) { const k = i * 16 + s; let d = touched.get(k); if (d) return d; const q = spot(s, Q.sum.t[i]), x = cross(q.f, q.u), l = near(q, 4), a = [q.x, q.y + .35, q.z]; d = 1; for (const r of [.9, 1.5, 2.4]) { const v = [1, -1].map(m => hidden(a, a.map((c, n) => c + x[n] * m * r), l)); if (v[0] !== v[1]) { d = v[0] ? 1 : -1; break; } } touched.set(k, d); return d; }

// ---- drawing ----
let busy = false, tickUi = 0; S.redraw = () => { dirty = true; };
async function tick(now) {
  requestAnimationFrame(tick); const dt = min(.1, (now - last) / 1000); last = now; if (S.on) { S.t += dt * S.speed; if (S.t >= Q.end) { S.t = Q.end; S.on = false; ui(); } dirty = true; } if (S.cam === 'free' && fly(dt)) dirty = true; if (!dirty || busy) return; busy = true; dirty = false;
  try { await draw(S.t); if (now - tickUi > 90 || !S.on) { tickUi = now; live(); } } catch (e) { console.error(e); } busy = false;
}
async function draw(t) {
  const { a, b, k } = await Q.around(t); gl.now = t; if (S.miens) cars.cars.forEach((c, s) => c.face?.show(mienAt(S.miens[s], S.script, t))); if (S.wrecks) await S.wrecks.show(t, cars.cars, S.rules || null); const l = views(); cars.show(a, b, k, !l && S.cam === 'driver' ? S.who : -1); move(a, b, k); const all = gl.actors, c = $('#ov'), x = c.getContext('2d'); x.setTransform(1, 0, 0, 1, 0, 0); x.clearRect(0, 0, c.width, c.height);
  if (!l) { shoot(t, S.who); return over(t, S.who); } gl.wipe(); const T = S.tiles = tiles(l.length); // (one after the other, each with its own camera, sparks and grass)
  for (const [i, s] of l.entries()) { shoot(t, s, i, T[i], l.length > 6 ? 0 : l.length > 4 ? 30 : 48); gl.actors = all; over(t, s, T[i]); }
}
/** The racers with a picture of their own, or null for one picture. */
function views() { if (!S.split || S.cam === 'map' || S.cam === 'free') return null; const l = chosen(); return l.length > 1 ? l : null; }
const chosen = () => (S.picks || Q.racers.map((r, s) => s)).filter(s => Q.racers[s]), bared = () => document.body.classList.contains('bare');
/** The places of n pictures: as large as they can be, the last row in the middle. In points of the canvas, and as the page counts (x, y, w, h). */
function tiles(n) {
  const r = S.r, W = $('#cv').width, H = $('#cv').height, top = bared() ? 0 : round($('#top').offsetHeight * r), high = (bared() ? H : H - round($('#bar').offsetHeight * r)) - top, gap = max(2, round(3 * r)); let best = null;
  for (let c = 1; c <= n; c++) { const q = ceil(n / c), w = floor((W - gap * (c - 1)) / c), h = floor((high - gap * (q - 1)) / q), v = min(w / 16, h / 9); if (!best || v > best.v * 1.02) best = { v, c, q, w, h }; }
  const { c, q, w, h } = best, l = []; for (let i = 0; i < n; i++) { const y = floor(i / c), many = y === q - 1 ? n - c * y : c, x = round((W - many * w - (many - 1) * gap) / 2) + (i - c * y) * (w + gap), Y = top + y * (h + gap); l.push({ box: [x, H - Y - h, w, h], x: x / r, y: Y / r, w: w / r, h: h / r }); } return l;
}
/** Whether a racer, or their shadow, can be in the picture of another one. (what flew off a kart can be far from it) */
function visible(q, t, wide, who, high) {
  const p = spot(q, t); if (!p || cars.cars[q].burst) return true; const me = spot(who, t); if (me && hypot(p.x - me.x, p.y - me.y, p.z - me.z) < 12) return true;
  const d = [p.x - cam.e[0], p.y + .5 - cam.e[1], p.z - cam.e[2]], f = cam.t.map((v, i) => v - cam.e[i]), l = hypot(...f) || 1, on = (d[0] * f[0] + d[1] * f[1] + d[2] * f[2]) / l, far = hypot(...d), h = Math.tan(cam.fov / 2), r = 5; if (far < r * 2) return true; if (on < -r || far * h > high) return false; /* (a kart less than a point high) */
  return Math.sqrt(max(0, far * far - on * on)) < max(0, on) * h * hypot(1, wide) + r * hypot(1, h * hypot(1, wide));
}
/** One picture of the race. */
function shoot(t, s, i = 0, tile = null, far = 48) {
  cam = S.view = look(t, s); effects(t); { const k = spot(s, t); if (k && S.cam !== 'map' && far) scene.tufts(k.x, k.z, far, i); } const L = scene.look || {}, o = world ? sky(world.D, L, cam) : { sun: [.4, .8, .4], sunC: [1, .92, .8], sky: { top: [.18, .4, .7], hor: [.62, .74, .84] }, fog: [.62, .74, .84], fd: 3000, noLand: true };
  if (S.cam === 'map') o.fog = null; const all = gl.actors; const high = tile ? tile.box[3] : $('#cv').height; if (S.cam !== 'map') gl.actors = cars.cars.flatMap((c, q) => q !== s && !visible(q, t, tile ? tile.w / tile.h : innerWidth / innerHeight, s, high) ? [] : tile && q === s && S.cam === 'driver' ? c.drawn.filter(o => o.pose !== 'driver') : c.drawn);
  PM = gl.draw(cam, { ...o, box: tile?.box, view: far ? i : -1, cull: true, few: far < 48, small: S.cam !== 'map', grid: 0, lim: world ? world.D.size / 2 : 1e9 }).P; gl.actors = all;
}
/** Names over the karts, as the game shows them; everybody as a dot on the map. (who: the racer the picture follows, b: its place among several) */
let tags = null;
function over(t, who, b = null) {
  const x = $('#ov').getContext('2d'), r = S.r, map = S.cam === 'map'; x.setTransform(r, 0, 0, r, 0, 0); if (!b) { names(x, t, who, { x: 0, y: 0, w: innerWidth, h: innerHeight }, map); return; }
  x.save(); x.beginPath(); x.rect(b.x, b.y, b.w, b.h); x.clip(); names(x, t, who, b, false);
  if (S.names) { const v = at(Q.index(t), who), n = v?.[STATE.place], k = clamp(b.h / 360, .8, 1.5), text = (n > 0 ? n + '  ' : '') + name(Q.racers[who]); x.font = `${19 * k}px "ModNation Body","Segoe UI",sans-serif`; x.textAlign = 'center'; x.textBaseline = 'alphabetic'; x.shadowColor = '#000'; x.shadowBlur = 5 * r; x.fillStyle = '#fff'; for (let i = 0; i < 2; i++) x.fillText(text, b.x + b.w / 2, b.y + b.h - 10 * k); x.shadowBlur = 0; }
  if (who === S.who && !bared()) { x.strokeStyle = C.acc; x.lineWidth = 4; x.strokeRect(b.x, b.y, b.w, b.h); } x.restore();
}
function names(x, t, who, b, map) {
  if (S.hud && !map) { const one = !S.tiles || !views(), top = one && !bared() ? $('#top').offsetHeight : 0, low = one && !bared() ? $('#bar').offsetHeight : 0; screen().draw(x, t, who, b.w, b.y + top, b.y + b.h - low, b.x); } if (!S.names && !map) return; const l = [];
  Q.racers.forEach((q, s) => { if (s === who && !map && (S.cam === 'driver' || S.cam === 'chase')) return; const p = spot(s, t); if (!p) return; const y = p.y + (map ? 0 : 1.6), w = PM[3] * p.x + PM[7] * y + PM[11] * p.z + PM[15]; if (w < 1) return; l.push({ s, name: name(q), d: hypot(p.x - cam.e[0], p.y - cam.e[1], p.z - cam.e[2]) * cam.fov, x: (PM[0] * p.x + PM[4] * y + PM[8] * p.z + PM[12]) / w * b.w / 2 + b.x + b.w / 2, y: b.y + b.h / 2 - (PM[1] * p.x + PM[5] * y + PM[9] * p.z + PM[13]) / w * b.h / 2, v: p.v }); });
  if (!map) { tags ||= new Tags(p => res.get(p), () => dirty = true); tags.draw(x, l, b.h); return; }
  x.font = '600 13px "Segoe UI",system-ui,sans-serif'; x.textBaseline = 'middle'; for (const n of l) {
    const on = n.s === S.who; x.beginPath(); x.arc(n.x, n.y, on ? 8 : 6, 0, 7); x.fillStyle = on ? '#f59a00' : '#fff'; x.fill(); x.lineWidth = 2; x.strokeStyle = on ? '#fff' : '#111'; x.stroke(); if (!S.names) continue; const text = `${n.v[STATE.place] > 0 ? n.v[STATE.place] : ''}  ${n.name}`.trim(), w = x.measureText(text).width, X = n.x + 14 + w / 2;
    x.fillStyle = 'rgba(12,12,14,.68)'; x.beginPath(); x.roundRect(X - w / 2 - 9, n.y - 11, w + 17, 22, 5); x.fill(); x.fillStyle = '#fff'; x.fillText(text, X - w / 2 - 1, n.y + .5); }
}
/** The start line: where somebody ended a lap. */
function startLine(g) { if (!g) return null; const s = S.laps.findIndex(l => l?.length), p = s >= 0 ? spot(s, S.laps[s][0].t) : { x: g.S[0].x, z: g.S[0].z }, n = g.S.length; if (!p) return null; let b = 0, d = 1e9; g.S.forEach((o, i) => { const q = hypot(o.x - p.x, o.z - p.z); if (q < d) { d = q; b = i; } }); const a = g.S[max(0, b - 1)], c = g.S[min(n - 1, b + 1)]; return [[g.S[b].x, g.S[b].z], [c.x - a.x, c.z - a.z]]; }
/** The game's own screen: what it is told about the race. */
let hud = null;
function screen() {
  if (hud) return hud; const g = world?.g, one = S.laps.findIndex(l => l?.length), part = one >= 0 && at(Q.index(S.laps[one][0].t), one)?.[STATE.progress] || 0, ends = S.done.map((t, s) => t ? S.laps[s].length : 0), laps = max(0, ...ends) || (part > 500 ? round(1e5 / part) : 0), far = Q.racers.map((r, s) => { const a = Q.index(S.go), b = Q.sum.n - 1, p = at(a, s), q = at(b, s); return p?.[0] && q?.[0] && q[STATE.progress] - p[STATE.progress] > 3e4 ? (S.way[s][b] - S.way[s][a]) / (q[STATE.progress] - p[STATE.progress]) * 1e5 : 0; });
  return hud = S.game = new Hud(p => res.get(p), () => dirty = true, { racers: Q.racers, sum: Q.sum, index: t => Q.index(t), at, spot, laps, lap: g?.L || max(...far) / max(1, laps) || 1500, whole: g && laps ? laps * g.L : max(...far) || 1500, lapOf: (i, s) => 1 + S.laps[s].filter(l => l.t <= Q.sum.t[i]).length, path: g ? g.S.map(p => [p.x, p.z]) : null, loop: world?.D.closed !== false, start: startLine(g) });
}
/** Pictures of the drivers' heads for its bar, taken where they wait for the start. */
async function heads() {
  const h = screen(), t = min(S.go + .05, Q.end), { a, b, k } = await Q.around(t); if (h.shot || !scene) return; h.shot = true; const { width: W, height: H } = gl.gl?.canvas || $('#cv'), was = gl.actors;
  cars.show(a, b, k, -1); for (const [s, c] of cars.cars.entries()) {
    const n = c.r?.pose.driver?.bones?.indexOf('Bip01 Head') ?? -1, m = c.on && n >= 0 && c.pose.driver?.[n], q = spot(s, t); if (!m || !q) continue; const p = [m[3] + q.u[0] * .2, m[11] + q.u[1] * .2, -m[7] + q.u[2] * .2], e = p.map((v, i) => v + q.f[i] * 2.6 + q.u[i] * .1);
    gl.actors = c.items.filter(o => o.pose === 'driver'); gl.draw({ e, t: p, fov: .4, near: 1.7, far: 3.3, sr: 6, st: p }, { sun: [q.f[0] * .7 + q.f[2] * .35, .75, q.f[2] * .7 - q.f[0] * .35], sunC: [1, 1, 1], sky: null, fog: null, noLand: true, alone: true, small: true, grid: 0, lim: 1e9 });
    const o = document.createElement('canvas'); o.width = o.height = 200; const x = o.getContext('2d'); x.imageSmoothingQuality = 'high'; x.drawImage($('#cv'), (W - H) / 2, 0, H, H, 0, 0, 200, 200); x.globalCompositeOperation = 'destination-in'; x.beginPath(); x.rect(0, 0, 200, 96); x.ellipse(100, 96, 68, 57, 0, 0, PI); x.fill();   // (without the shoulders)
    const d = document.createElement('canvas'); d.width = d.height = 200; const y = d.getContext('2d'); for (let i = 0; i < 12; i++) y.drawImage(o, 2.5 * cos(i * PI / 6), 2.5 * sin(i * PI / 6)); y.globalCompositeOperation = 'source-in'; y.fillStyle = '#15131c'; y.fillRect(0, 0, 200, 200); y.globalCompositeOperation = 'source-over'; y.drawImage(o, 0, 0); h.heads[s] = d;   // (a thin dark edge, as in the game)
  }
  gl.actors = was; await draw(S.t);
}
const tidy = s => /^T\d+_/.test(s || '') ? s.replace(/^T\d+_/, '').replace(/_/g, ' ').replace(/([a-z])(?=[A-Z\d])/g, '$1 ') : s;   // (the game's own tracks: T1_ModCircuit)
const name = r => r?.name || 'Racer', clock = v => { const s = max(0, v); return `${floor(s / 60)}:${(s % 60).toFixed(2).padStart(5, '0')}`; };

// ---- the panels ----
const PLAY = '<svg viewBox="0 0 24 24" width="20" height="20"><path d="M7 4l13 8-13 8z"/></svg>', PAUSE = '<svg viewBox="0 0 24 24" width="20" height="20"><path d="M6 4h4v16H6zM14 4h4v16h-4z"/></svg>', CAMS = [['chase', 'Follow', '1'], ['driver', 'On board', '2'], ['side', 'Trackside', '3'], ['map', 'Map', '4'], ['free', 'Free', '5']], SPEEDS = [.1, .25, .5, 1, 2];
/** The game's buttons as it keeps them for every kart: held, or pressed for one frame and later released for one. */
const KEYS = [['Drift', 1 << 2], ['Boost', 1 << 1], ['Item', 1 << 3, 1, 1 << 14], ['Shield', 1 << 15], ['Trigger', 1 << 5, 1 << 4, 1 << 6], ['Sideswipe']];
function down(i, s, [, hold, press, up]) {
  const v = at(i, s); if (!v || !v[0]) return false; if (!hold) { for (let j = i; j >= 0 && Q.sum.t[i] - Q.sum.t[j] < .15; j--) { const a = at(j, s); if (a && (abs(a[STATE.spinX]) > 50 || abs(a[STATE.spinY]) > 50 || abs(a[STATE.spinZ]) > 50)) return true; } return false; }
  if (v[STATE.buttons] & hold) return true; if (!press) return false; for (let j = i; j >= 0 && Q.sum.t[i] - Q.sum.t[j] < 1; j--) { const b = at(j, s)?.[STATE.buttons] || 0; if (b & up && Q.sum.t[i] - Q.sum.t[j] > .12) return false; if (b & press) return true; } return false;
}
function ui() {
  $('#play').innerHTML = S.on ? PAUSE : PLAY; $('#play').setAttribute('aria-label', S.on ? 'Pause' : 'Play');
  $('#speeds').innerHTML = SPEEDS.map(v => `<button data-v="${v}" class="${v === S.speed ? 'on' : ''}" aria-pressed="${v === S.speed}">${v}x</button>`).join(''); $('#cams').innerHTML = CAMS.map(([k, n, h]) => `<button data-v="${k}" class="${k === S.cam ? 'on' : ''}" aria-pressed="${k === S.cam}" title="${n} (${h})">${n}</button>`).join('');
  $('#split').hidden = Q && Q.racers.filter(Boolean).length < 2; $('#tsplit').classList.toggle('on', S.split); $('#tsplit').setAttribute('aria-pressed', S.split); $('#tpick').hidden = !S.split; if (!S.split) $('#picks').hidden = true; $('#tpick').setAttribute('aria-expanded', !$('#picks').hidden); $('#tpick').classList.toggle('on', !$('#picks').hidden); document.body.classList.toggle('split', !!(Q && views())); if (!$('#picks').hidden) picks(); $('#tnames').classList.toggle('on', S.names); $('#thud').classList.toggle('on', S.hud); $('#thud').setAttribute('aria-pressed', S.hud); document.body.classList.toggle('hud', S.hud && S.cam !== 'map'); $('#tpad').classList.toggle('on', S.pad); $('#tnames').setAttribute('aria-pressed', S.names); $('#tpad').setAttribute('aria-pressed', S.pad); $('#pad').hidden = !S.pad; $('#keys').innerHTML = KEYS.map(([n]) => `<span>${n}</span>`).join(''); if (Q) live(); dirty = true;
}
$('#speeds').onclick = e => { const v = e.target.dataset.v; if (v) { S.speed = +v; ui(); } }; $('#cams').onclick = e => { const v = e.target.dataset.v; if (v) cut(v); };
/** The list to choose from: everybody, or only some. */
function picks() {
  const i = Q.index(S.t), on = chosen(), l = Q.racers.map((r, s) => ({ r, s, p: at(i, s)?.[STATE.place] || 99 })).filter(o => o.r).sort((a, b) => a.p - b.p || a.s - b.s);
  $('#picks').innerHTML = `<button class="all" data-s="all" aria-pressed="${on.length === l.length}"><i></i><span>Everybody</span></button>` + l.map(({ r, s, p }) => `<button data-s="${s}" aria-pressed="${on.includes(s)}"><i></i><b>${p < 99 && p > 0 ? p : ''}</b><span>${esc(name(r))}</span></button>`).join('');
}
$('#picks').onclick = e => { const b = e.target.closest('button'), s = b?.dataset.s; if (!s) return; const all = Q.racers.map((r, i) => i).filter(i => Q.racers[i]), on = chosen(); if (s === 'all') S.picks = on.length === all.length ? [S.who] : null; else { const n = +s, l = on.includes(n) ? on.filter(i => i !== n) : [...on, n].sort((a, b) => a - b); if (!l.length) return; S.picks = l.length === all.length ? null : l; } if (!chosen().includes(S.who)) S.who = chosen()[0]; ui(); $(`#picks [data-s="${s}"]`)?.focus(); };
$('#tsplit').onclick = () => { S.split = !S.split; if (S.split) { if (S.cam === 'map' || S.cam === 'free') cut('chase'); if (chosen().length < 2) S.picks = null; if (!chosen().includes(S.who)) S.who = chosen()[0]; } ui(); }; $('#tpick').onclick = () => { $('#picks').hidden = !$('#picks').hidden; ui(); };
$('#tnames').onclick = () => { S.names = !S.names; ui(); }; $('#thud').onclick = () => { S.hud = !S.hud; ui(); if (S.hud) heads().catch(e => console.warn('No heads', e)); }; $('#tpad').onclick = () => { S.pad = !S.pad; ui(); };
const go = t => { S.t = clamp(t, Q.start, Q.end); dirty = true; }, play = () => { if (!S.on && S.t >= Q.end - .01) S.t = Q.start; S.on = !S.on; ui(); }, step = d => { S.on = false; go(Q.sum.t[clamp(Q.index(S.t + 1e-6) + d, 0, Q.sum.n - 1)]); ui(); };
$('#play').onclick = play; $('#b5').onclick = () => go(S.t - 5); $('#f5').onclick = () => go(S.t + 5); $('#bf').onclick = () => step(-1); $('#ff').onclick = () => step(1);
const saved = () => { const b = $('#save'); b.textContent = 'Saved'; b.disabled = true; }; $('#save').onclick = async () => { try { await post('/api/replay/save', { file }); saved(); note('Saved. It stays in your list until you delete it.'); } catch (e) { note(e.message); } };
let noteT; const note = s => { const n = $('#note'); n.textContent = s; n.hidden = false; clearTimeout(noteT); noteT = setTimeout(() => n.hidden = true, 4000); };
const bare = on => { document.body.classList.toggle('bare', on); if (on) note('Press H to bring the controls back.'); }; $('#hide').onclick = () => bare(true);
/** How far behind the racer in front of all others somebody is, in seconds. */
function behind(s, lead, i) { if (s === lead) return 0; const want = at(i, s)?.[STATE.progress]; if (!want) return null; let l = 0, h = i; while (l < h) { const m = l + h >> 1; (at(m, lead)?.[STATE.progress] || 0) < want ? l = m + 1 : h = m; } return max(0, Q.sum.t[i] - max(S.go, Q.sum.t[l])); }
let boardKey = '';
/** What a racer holds: a dot for each level in the weapon's colour. */
const arms = v => { const h = v?.[0] ? v[STATE.held] : 0, k = HELD[h & 15], n = h >> 4 & 3; return k && n ? `<span class="a" title="${k[0]} ${n}" style="color:${k[1]}">${'&#9679;'.repeat(n)}</span>` : '<span></span>'; };
function live() {
  const i = Q.index(S.t), l = Q.racers.map((r, s) => ({ r, s, v: at(i, s) })).filter(o => o.r).sort((a, b) => (a.v?.[STATE.place] || 99) - (b.v?.[STATE.place] || 99) || a.s - b.s), lead = l[0]?.s;
  const html = l.map(({ r, s, v }) => { const g = v && s !== lead ? behind(s, lead, i) : null; return `<li><button data-s="${s}" class="${s === S.who ? 'on' : ''} ${v && v[0] ? '' : 'gone'}" aria-pressed="${s === S.who}"><b>${v?.[STATE.place] > 0 ? v[STATE.place] : ''}</b><span class="n">${esc(name(r))}</span>${arms(v)}<span class="g">${v?.[STATE.done] ? clock(v[STATE.time] / 1000) : g ? '+' + g.toFixed(1) : ''}</span></button></li>`; }).join(''); if (html !== boardKey) $('#board').innerHTML = boardKey = html;
  $('#clock').innerHTML = `${clock(max(0, S.t - S.go))} <span>/ ${clock(Q.end - S.go)}</span>`; line(); if (S.pad) pad(i);
}
$('#board').addEventListener('pointerdown', e => { const b = e.target.closest('button'); if (b) { S.who = +b.dataset.s; dirty = true; live(); } }); $('#board').addEventListener('click', e => { const b = e.target.closest('button'); if (b && !e.detail) { S.who = +b.dataset.s; dirty = true; live(); } });

// the line of time: laps, and where the followed racer drifted, boosted and hit something
const tl = $('#tl'); let strip = null;
function line() {
  const r = tl.getBoundingClientRect(), k = S.r, w = round(r.width * k), h = round(r.height * k); if (!w) return; if (tl.width !== w || tl.height !== h) { tl.width = w; tl.height = h; strip = null; } const x = tl.getContext('2d'), P = t => (t - Q.start) / (Q.end - Q.start || 1) * w;
  if (!strip || strip.who !== S.who || strip.c.width !== w) {
    const c = document.createElement('canvas'); c.width = w; c.height = h; const y = c.getContext('2d'); y.fillStyle = C.line; y.fillRect(0, h * .46, w, h * .3); const n = Q.sum.n; let a = 0; for (let i = 1; i <= n; i++) { const g = j => { const v = at(min(j, n - 1), S.who), f = v ? v[STATE.flags] : 0; return f & 8 || v?.[STATE.hit] ? 3 : f & 2 ? 2 : f & 1 ? 1 : 0; }; if (i < n && g(i) === g(a)) continue; const v = g(a); if (v) { y.fillStyle = [0, C.acc2, C.good, C.bad][v]; y.globalAlpha = v === 1 ? .55 : 1; y.fillRect(P(Q.sum.t[a]), h * .46, max(k, P(Q.sum.t[min(i, n - 1)]) - P(Q.sum.t[a])), h * .3); y.globalAlpha = 1; } a = i; }
    y.font = `${11 * k}px "Segoe UI",sans-serif`; y.textBaseline = 'top'; y.fillStyle = C.sub; const l = S.laps[S.who] || []; let from = S.go; const mark = (t, s) => { y.fillStyle = C.text; y.fillRect(P(t) - k / 2, h * .36, k, h * .46); y.fillStyle = C.sub; if (s) y.fillText(s, max(0, min(P(t) + 4 * k, w - y.measureText(s).width - 2 * k)), 1); }; l.forEach((q, i) => { mark(from, `Lap ${i + 1}  ${clock(q.ms / 1000)}`); from = q.t; }); const f = S.done[S.who]; if (f && from >= f - .5) mark(from, `Finish  ${clock(f - S.go)}`); else { mark(from, from > Q.end - 12 && l.length ? '' : `Lap ${l.length + 1}`); if (f) mark(f, `Finish  ${clock(f - S.go)}`); } strip = { c, who: S.who };
  }
  x.clearRect(0, 0, w, h); x.drawImage(strip.c, 0, 0); const p = P(S.t); x.fillStyle = C.acc; x.globalAlpha = .28; x.fillRect(0, h * .46, p, h * .3); x.globalAlpha = 1; x.fillRect(p - 1.5 * k, h * .34, 3 * k, h * .54); x.beginPath(); x.arc(p, h * .61, 6.5 * k, 0, 7); x.fill();
  tl.setAttribute('aria-valuemin', 0); tl.setAttribute('aria-valuemax', round(Q.end - Q.start)); tl.setAttribute('aria-valuenow', round(S.t - Q.start)); tl.setAttribute('aria-valuetext', clock(S.t - S.go));
}
{ let was = false; const to = e => { const r = tl.getBoundingClientRect(); go(Q.start + clamp((e.clientX - r.left) / r.width, 0, 1) * (Q.end - Q.start)); }; tl.addEventListener('pointerdown', e => { if (e.button) return; tl.setPointerCapture(e.pointerId); was = S.on; S.on = false; to(e); }); tl.addEventListener('pointermove', e => { if (tl.hasPointerCapture(e.pointerId)) to(e); }); tl.addEventListener('pointerup', () => { S.on = was; last = performance.now(); ui(); }); }

// what the followed driver does (another player's comes with their kart, unless their game is older: bit 25)
const sent = Q => Q.sent ||= Q.racers.map((r, s) => r.type !== 2 || Q.sum.at.some(a => a[s]?.[STATE.buttons] & 1 << 25));
function pad(i) {
  const v = at(i, S.who), has = v && v[0], none = !sent(Q)[S.who]; $('#pad').classList.toggle('none', none); $('#pnone').hidden = !none; $('#pname').textContent = name(Q.racers[S.who]); $('#pspeed').textContent = `${round(S.speedOf(S.who, S.t) * (S.mph ? 2.23694 : 3.6))} ${S.mph ? 'mph' : 'km/h'}`; const x = $('#stick').getContext('2d'), sx = has ? v[STATE.steer] / 100 : 0, sy = has ? v[STATE.lean] / 100 : 0, g = has ? v[STATE.gas] / 100 : 0;
  x.clearRect(0, 0, 184, 184); x.lineWidth = 3; x.strokeStyle = C.line; x.fillStyle = C.bg; x.beginPath(); x.arc(92, 92, 82, 0, 7); x.fill(); x.stroke(); x.beginPath(); x.moveTo(92, 22); x.lineTo(92, 162); x.moveTo(22, 92); x.lineTo(162, 92); x.stroke(); x.fillStyle = C.acc; x.beginPath(); x.arc(92 + S.steerSign * clamp(sx, -1, 1) * 58, 92 - clamp(sy, -1, 1) * 58, 24, 0, 7); x.fill();
  $('#bgas').style.height = clamp(-g, 0, 1) * 100 + '%'; $('#bbrake').style.height = clamp(g, 0, 1) * 100 + '%'; [...$('#keys').children].forEach((e, n) => e.classList.toggle('on', down(i, S.who, KEYS[n])));
  const c = $('#trace').getContext('2d'), W = 660, H = 84, t0 = S.t - 6; c.clearRect(0, 0, W, H); const plot = (col, f, w = 3) => { c.strokeStyle = col; c.lineWidth = w; c.beginPath(); let up = true; for (let j = max(0, Q.index(t0)); j <= i; j += 2) { const a = at(j, S.who); if (!a || !a[0]) { up = true; continue; } const X_ = (Q.sum.t[j] - t0) / 6 * W, Y = f(a); up ? c.moveTo(X_, Y) : c.lineTo(X_, Y); up = false; } c.stroke(); }; c.strokeStyle = C.line; c.lineWidth = 1; c.beginPath(); c.moveTo(0, H / 2); c.lineTo(W, H / 2); c.stroke(); plot(C.good, a => H - 5 - clamp(-a[STATE.gas] / 100, 0, 1) * (H - 10), 2); plot(C.bad, a => H - 5 - clamp(a[STATE.gas] / 100, 0, 1) * (H - 10), 2); plot(C.acc, a => H / 2 - S.steerSign * clamp(a[STATE.steer] / 100, -1, 1) * (H / 2 - 5));
}
S.steerSign = 1;

// ---- mouse and keys ----
const cv = $('#cv'), held = new Set(); let drag = null;
cv.addEventListener('contextmenu', e => e.preventDefault()); /** The racer whose picture is at a place on the screen, or -1. */
const tileAt = e => { const l = views(), i = l && S.tiles ? S.tiles.findIndex(b => e.clientX >= b.x && e.clientX < b.x + b.w && e.clientY >= b.y && e.clientY < b.y + b.h) : -1; return i < 0 ? -1 : l[i] ?? -1; };
cv.addEventListener('pointerdown', e => { const p = tileAt(e); if (p >= 0 && p !== S.who) { S.who = p; dirty = true; live(); } const h = S.hud && S.cam !== 'map' && hud && !views() ? hud.who(e.clientX, e.clientY) : -1; if (h >= 0) { S.who = h; dirty = true; live(); return; } cv.focus(); cv.setPointerCapture(e.pointerId); drag = [e.clientX, e.clientY]; });
cv.addEventListener('pointermove', e => { if (!drag) return; const dx = e.clientX - drag[0], dy = e.clientY - drag[1]; drag = [e.clientX, e.clientY]; if (S.cam === 'free') { S.free.yaw += dx * .004 * S.free.fov; S.free.pit = clamp(S.free.pit + dy * .004 * S.free.fov, -1.5, 1.5); } else if (S.cam === 'chase') { S.yaw -= dx * .006; S.pit = clamp(S.pit + dy * .004, -.05, 1.35); } dirty = true; });
cv.addEventListener('pointerup', () => drag = null); cv.addEventListener('dblclick', e => { const p = tileAt(e); if (p >= 0) { S.who = p; S.split = false; ui(); return; } S.yaw = 0; S.pit = PIT; S.dist = DIST; S.zoom = 1; dirty = true; });
cv.addEventListener('wheel', e => { e.preventDefault(); const k = exp(clamp(e.deltaY, -240, 240) * .0012); if (S.cam === 'chase') S.dist = clamp(S.dist * k, 1.4, 90); else if (S.cam === 'free') S.free.fov = clamp(S.free.fov * k, .12, 1.4); else S.zoom = clamp(S.zoom / k, S.cam === 'map' ? .7 : .35, 14); dirty = true; }, { passive: false });
function fly(dt) { const f = S.free, k = (a, b) => (held.has(a) ? 1 : 0) - (held.has(b) ? 1 : 0), x = k('KeyD', 'KeyA'), z = k('KeyW', 'KeyS'), y = k('KeyE', 'KeyQ'); if (!x && !y && !z) return false; const v = (held.has('ShiftLeft') || held.has('ShiftRight') ? 70 : 20) * dt; f.e[0] += (-sin(f.yaw) * cos(f.pit) * z + cos(f.yaw) * x) * v; f.e[2] += (-cos(f.yaw) * cos(f.pit) * z - sin(f.yaw) * x) * v; f.e[1] += (sin(f.pit) * z + y) * v; return true; }
addEventListener('keydown', e => {
  if (!Q || !$('#boot').hidden) return; held.add(e.code); if (e.ctrlKey || e.altKey || e.metaKey) return; const other = d => { const v = views(), l = Q.racers.map((r, s) => ({ s, p: at(Q.index(S.t), s)?.[STATE.place] || 99 })).filter(o => !v || v.includes(o.s)).sort((a, b) => a.p - b.p), i = l.findIndex(o => o.s === S.who); S.who = l[(i + d + l.length) % l.length].s; dirty = true; live(); };
  const on = { Space: play, KeyP: play, ArrowLeft: () => go(S.t - 5), ArrowRight: () => go(S.t + 5), ArrowUp: () => other(-1), ArrowDown: () => other(1), Comma: () => step(-1), Period: () => step(1), Home: () => go(Q.start), End: () => go(Q.end), KeyN: () => $('#tnames').click(), KeyG: () => $('#thud').click(), KeyV: () => { if (!$('#split').hidden) $('#tsplit').click(); }, KeyI: () => $('#tpad').click(), KeyH: () => bare(!document.body.classList.contains('bare')), Escape: () => document.body.classList.contains('bare') ? bare(false) : full(false), Minus: () => { S.speed = SPEEDS[max(0, SPEEDS.indexOf(S.speed) - 1)]; ui(); }, Equal: () => { S.speed = SPEEDS[min(SPEEDS.length - 1, SPEEDS.indexOf(S.speed) + 1)]; ui(); } }[e.code] || (/^Digit[1-5]$/.test(e.code) ? () => cut(CAMS[e.code[5] - 1][0]) : null); if (!on) return; if (e.code === 'Space' && document.activeElement?.tagName === 'BUTTON') document.activeElement.blur(); e.preventDefault(); on();
}); addEventListener('keyup', e => held.delete(e.code)); addEventListener('blur', () => held.clear());
