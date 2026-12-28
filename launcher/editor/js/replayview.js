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

const $ = s => document.querySelector(s), { min, max, abs, floor, round, hypot, sin, cos, atan2, PI, exp } = Math, clamp = (v, a, b) => min(b, max(a, v)), lerp = (a, b, k) => a + (b - a) * k;
const esc = s => String(s).replace(/[&<>"]/g, c => '&#' + c.charCodeAt(0) + ';'), post = (p, o) => fetch(p, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(o || {}) }).then(async r => { const j = await r.json().catch(() => ({})); if (!r.ok) throw new Error(j.error || 'That did not work.'); return j; });
const file = new URLSearchParams(location.search).get('file') || '', C = {}, NODE = NSTATE, HUES = ['#ffb300', '#3fa7ff', '#ff5d5d', '#57d168', '#c77dff', '#ff8f3f', '#3fd8d0', '#ff6fb5', '#b8d43a', '#8f9bff', '#e0c08a', '#7fd0ff'];
const S = window.replay = { t: 0, on: false, speed: 1, who: 0, cam: 'chase', names: true, pad: false, yaw: 0, pit: .272, dist: 3.13, free: null, zoom: 1 };
let Q, gl, scene, world, cars, res, dirty = true, last = 0, sets = [], ends = null, PM = null, cam = null;

// ---- start ----
const say = s => $('#bootmsg').textContent = s;
const fail = e => { console.error(e); $('#boot').hidden = false; say(e.message || String(e)); $('#bootback').hidden = false; };
const leave = () => post('/api/replay/close').catch(() => { }); $('#back').onclick = $('#bootback').onclick = leave;
function colours(name) { const t = LAUNCHER.find(t => t[0] === name) || LAUNCHER[0], v = t[2].split(' '), r = document.documentElement.style; 'bg panel hi line text sub acc on acc2'.split(' ').forEach((k, i) => { r.setProperty('--' + k, v[i]); C[k] = v[i]; }); Object.assign(C, t[1] ? { good: '#2e8b57', bad: '#c23b2c' } : { good: '#4cc38a', bad: '#ef6a5b' }); r.setProperty('--good', C.good); r.setProperty('--bad', C.bad); r.colorScheme = t[1] ? 'light' : 'dark'; }

(async () => {
  try {
    const game = new Game(), [b] = await Promise.all([fetch('/api/replay?file=' + encodeURIComponent(file)).then(async r => { if (!r.ok) throw new Error((await r.json().catch(() => ({}))).error || 'The replay could not be read.'); return r.arrayBuffer(); }), game.load(say)]);
    colours(game.info.theme); S.mph = game.info.mph === true; say('Reading the race'); Q = await Replay.open(b, k => say(`Reading the race, ${round(k * 100)}%`));
    gl = makeGL($('#cv')); if (!gl) throw new Error('The 3D view needs WebGL 2. Update your graphics driver.'); size();
    say('Building the track'); await new Promise(r => setTimeout(r, 30)); scene = new Scene(game, gl, () => { dirty = true; if (scene.again && world && !scene.busy) { scene.again = false; world.cover(); } }); scene.lift = .012; scene.solid = (pos, index) => wall({ mats: [1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0], l: [0] }, { meshes: [{ material: '', pos, index }] }); res = new Res(gl); await scene.real();
    let info = null; if (Q.track) try { info = Q.cmd ? K.readInfo(Q.cmd) : null; const D = M.fromTrack(K.read(Q.track), game.pieces, info || {}); D.name = info?.name || 'Track'; world = new World(game, gl, scene, D); world.build(); gl.tod = Q.info?.light?.length === 60 ? Float32Array.from(Q.info.light, (v, i) => i === 3 || i === 55 ? 1 : v) : /* (shadows and spots are still off as a race starts) */ daylight(D.world); } catch (e) { console.warn('track', e); }
    Object.assign(S, { Q, gl, scene, world, spot }); S.D = world?.D; $('#title').textContent = tidy(info?.name) || (Q.info.track ? 'Track ' + Q.info.track : 'Race'); const d = new Date(Q.info.date); $('#about').textContent = [info?.creator && 'by ' + info.creator, Q.info.extreme && 'Extreme', Q.info.online && 'online', isNaN(d) ? '' : d.toLocaleString(undefined, { dateStyle: 'medium', timeStyle: 'short' })].filter(Boolean).join(', '); document.title = $('#title').textContent;
    if (world) res.track = id => game.texture(id, game.packOf(world.D.theme)).catch(() => null); say('Loading karts and drivers'); S.cars = cars = new Cars(gl, res, Q); cars.load().then(() => dirty = true); prepare(); await props();
    if (/[\\/]saved[\\/]|^saved/.test(file)) saved();
    S.who = Math.max(0, Q.racers.findIndex(r => r?.type === 1)); S.t = Q.start; ui(); $('#boot').hidden = true; S.on = true; last = performance.now(); requestAnimationFrame(tick); addEventListener('resize', () => { size(); dirty = true; });
  } catch (e) { fail(e); }
})();
function size() { const r = min(2, devicePixelRatio || 1); for (const c of [$('#cv'), $('#ov')]) { c.width = round(innerWidth * r); c.height = round(innerHeight * r); } S.r = r; }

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
}

// ---- the track's objects, where they were in the race ----
const SHINES = 0x19b62a8d; // (lamps and lit signs: a second picture says which parts shine by themselves)
async function props() {
  const by = new Map(); Q.props.forEach((p, i) => { const k = p.id + (Q.moves.has(i) ? 'm' : ''); (by.get(k) || by.set(k, { id: p.id, moves: Q.moves.has(i), l: [] }).get(k)).l.push(i); }); let left = by.size, all = by.size; S.missing = []; const jobs = [];
  for (const g of by.values()) jobs.push((async () => {
    const m = await res.model(g.id); if (!m) { S.missing.push(g.id); return; }
    m.done ||= Promise.all(m.meshes.map(async x => { const c = x.textures.find(t => t.slot === 0xdce06689)?.id, t = c && await res.picture(c); if (c && !t && x.textures.some(t => t.slot === 0x19410f73) || /^GEN_TRANSPARENT/i.test(t?.name)) return null; const f = x.shader === SHINES && x.textures.find(t => t.slot === 0x19410f73)?.id, s = f && await res.picture(f), made = Object.assign(gl.mesh(x, t?.t, t?.cut || (/_trans/i.test(x.material) ? -2 : 0)), { anim: x.anim, glow: s?.t }); if (gl.real) made.real = await gl.real.material(x, id => res.picture(id), 'inst').catch(e => (console.warn(x.material, e), null)); return made; })).then(l => l.filter(Boolean));
    const e = { key: 'p' + g.id + (g.moves ? 'm' : ''), meshes: await m.done, l: g.l, moves: g.moves, mats: new Float32Array(12 * g.l.length) }; if (!e.meshes.length) return; sets.push(e); if (!g.moves) { stand(e, i => Q.props[i].first); wall(e, m); } else { const f = new Float32Array(e.mats.length); g.l.forEach((i, n) => row(f, 12 * n, Q.props[i].first, 0, Q.props[i].first, 0, 0)); wall({ mats: f, l: g.l }, m); } /* (what moves, where it starts) */ dirty = true;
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
/** The place beside the track for one of them: where the kart is seen for most of the shot and the camera needn't swing round too fast. */
function stand_(s, n) {
  const key = s + ':' + n; let c = sides.get(key); if (c) return c; const cut = shots(s), T = Q.sum.t, t0 = T[cut[n]], t1 = T[cut[n + 1]], w = S.way[s], v = clamp((w[cut[n + 1]] - w[cut[n]]) / max(.1, t1 - t0), 0, 120), g = clamp(v / 30, 1, 2.6), pts = [];
  for (let i = 0; i < 9; i++) { const t = lerp(t0, t1, i / 8), q = spot(s, t); if (q) pts.push({ ...q, at: t }); } if (!pts.length) { c = { e: [0, 60, 90] }; sides.set(key, c); return c; }
  const top = max(...pts.map(q => q.y)), l = [];
  for (const k of [.5, .3, .7]) { const p = pts[Math.round(k * (pts.length - 1))], fl = hypot(p.f[0], p.f[2]) || 1; for (const side of [1, -1]) for (const out of [6, 9, 13, 18]) for (const up of [1.4, 3.2, 6, 10]) {
    const o = out * g, x = p.x - p.f[2] / fl * side * o, z = p.z + p.f[0] / fl * side * o, on = under(x, z), y = max((on > p.y + 4 ? ground(x, z) : on) + up, top - 6 + up, p.y + .5 + up * .3); if (y - p.y > 24) continue; let turn = 0, near_ = 1e9;
    for (let i = 0; i < pts.length; i++) { const q = pts[i], d = [q.x - x, q.y - y, q.z - z], m = hypot(...d) || 1; near_ = min(near_, m); if (i) { const r = pts[i - 1], e = [r.x - x, r.y - y, r.z - z], h = hypot(...e) || 1; turn = max(turn, Math.acos(clamp((d[0] * e[0] + d[1] * e[1] + d[2] * e[2]) / (m * h), -1, 1)) / max(.02, q.at - r.at)); } }
    l.push({ e: [x, y, z], v: -out * .12 - abs(up - 3) * .5 - max(0, turn - 1.1) * 14 - max(0, 5 - near_) * 6 + (side === (n % 2 ? 1 : -1) ? 1 : 0) + (k === .5 ? .5 : 0) });
  } }
  l.sort((a, b) => b.v - a.v); let best = null; const mid = pts[pts.length >> 1], about = near(mid, 45 + v * SHOT);
  for (const h of l) { if (best && h.v + 10 * pts.length <= best.v) break; const [x, y, z] = h.e; let seen_ = 0, left = pts.length;
    for (const q of pts) { left--; let ok = 1; const step = clamp(3 / (hypot(q.x - x, q.z - z) || 1), .03, .12); for (let k = 0; k < .97; k += step) { const X = lerp(x, q.x, k), Z = lerp(z, q.z, k), Y = lerp(y, q.y + .8, k), up = under(X, Z) - Y; if (ground(X, Z) > Y + .1 || up > -.05 && up < 4.5) { ok = 0; break; } } if (ok && hidden([x, y, z], [q.x, q.y + .7, q.z], about)) ok = 0; seen_ += ok; if (best && h.v + 10 * (seen_ + left) <= best.v) break; }
    if (best && h.v + 10 * seen_ <= best.v) continue; let shut = 0; // (nothing big right in front of the camera either, even where the kart is still seen)
    for (const q of [pts[1] || mid, mid, pts[pts.length - 2] || mid]) { const d = [q.x - x, q.y + .5 - y, q.z - z], m = hypot(...d) || 1, c = hypot(d[0], d[2]) || 1, w = clamp(3.3 * g / m, .1, .6) * m * .8, r = [-d[2] / c, 0, d[0] / c]; for (const [i, j] of [[-1, .3], [1, .3], [-.5, .45], [.5, .45], [-.7, -.2], [.7, -.2]]) { const b = [x + (d[0] + r[0] * i * w) * .55, y + (d[1] + j * w) * .55, z + (d[2] + r[2] * i * w) * .55]; if (ground(b[0], b[2]) > b[1] + .3 || hidden([x, y, z], b, about)) shut++; } }
    const u = h.v + 10 * seen_ - 2.5 * shut; if (!best || u > best.v) best = { v: u, e: h.e, g, seen: seen_ / pts.length };
  }
  c = best || { e: [mid.x, mid.y + 8, mid.z] }; sides.set(key, c); return c;
}
/** The shot a moment falls in. */
function shotAt(s, t) { const c = shots(s), i = Q.index(t); let l = 0, h = c.length - 2; while (l < h) { const m = l + h + 1 >> 1; c[m] <= i ? l = m : h = m - 1; } return max(0, l); }
/** The game's own race view of a kart: behind and above it, slow to follow its turns, further round in a drift, wider with speed. The sizes are from the
 *  game's camera table, how quickly each follows was measured in a race. It is worked out from the last two seconds each time, so any moment looks the same however you get there. */
const PIT = .272, DIST = 3.13;
function follow(s, t, p) {
  const H = 1 / 30, n = 60, near = 1 - Math.exp(-H / .3), slow = 1 - Math.exp(-H / .45), mid = 1 - Math.exp(-H / .2); let was = null, lift = 0, wider = 0, h = 0, lagged = 0, slipD = 0, slipN = 0, side = 0, yaw = 0, rate = 0, hill = 0, drift = 0, speed = 0, gain = 0, burn = 0, steep = 0;
  for (let i = -n; i <= 0; i++) {
    const q = i ? spot(s, max(Q.start, t + i * H)) : p; if (!q) { was = null; continue; } const flat = hypot(q.f[0], q.f[2]) || 1; let g = atan2(-q.f[2], q.f[0]); steep = Math.asin(clamp(q.f[1], -1, 1));
    if (!was || hypot(q.x - was.x, q.y - was.y, q.z - was.z) > 6) { h = lagged = g; slipD = slipN = side = yaw = rate = drift = burn = wider = lift = gain = 0; speed = S.speedOf(s, max(Q.start, t + i * H)); hill = steep; was = q; continue; }
    g = h + Math.atan2(Math.sin(g - h), Math.cos(g - h)); const vx = (q.x - was.x) / H, vz = (q.z - was.z) / H, v = hypot(vx, vz), fx = q.f[0] / flat, fz = q.f[2] / flat, f = q.v[STATE.flags], on = f & 1, slip = v > 5 ? clamp(atan2(vx * fz - vz * fx, vx * fx + vz * fz), -1.2, 1.2) : 0;
    rate = (g - h) / H; h = g; lagged += (h - lagged) * near; slipD += (on * slip - slipD) * slow; slipN += ((1 - on) * slip - slipN) * slow; side += (on * Math.sign(slip) - side) * slow; yaw += (rate - yaw) * slow;
    const sp = speed + (v - speed) * mid; gain += (clamp((sp - speed) / H, -15, 15) - gain) * slow; speed = sp; hill += (steep - hill) * mid; drift += (on - drift) * mid; const fire = (f >> 4 & 7) % 4 ? 1 : 0; burn += (fire - burn) * mid; wider += (burn - wider) * mid; lift += ((fire ? .22 : S.air[s][Q.index(max(Q.start, t + i * H))] ? .1 : 0) - lift) * slow; was = q;
  }
  const k = clamp(speed / 35, 0, 1), wide = lerp(95 + 10 * k * k * (3 - 2 * k), 122, wider), up = max(hill, 0), down = min(hill, 0), pit = PIT - .116 * up - .468 * down - .14 * steep, back = (3.016 + .049 * gain + .54 * drift) / cos(pit);
  return { a: lagged + .169 * slipD + .015 * slipN + .172 * side - .048 * yaw, pit, back, side: .223 * side + .12 * yaw - .708 * (slipD + slipN), up: 1.626 - .375 * up - .9 * down - .17 * steep - .057 * drift - sin(pit) * back, lift, fov: 2 * Math.atan(Math.tan(wide * Math.PI / 360) / (16 / 9)) };
}
function look(t) {
  const s = S.who, p = spot(s, t) || Q.racers.map((_, i) => spot(i, t)).find(Boolean), far = 9000; if (!p) return cam || { e: [0, 60, 90], t: [0, 0, 0], fov: .9, near: .3, far, sr: 90 }; const base = { fov: .95, near: .1, far, sr: 38, st: [p.x, p.y, p.z] };
  if (S.cam === 'free') { const f = S.free; return { ...base, e: f.e, t: [f.e[0] - sin(f.yaw) * cos(f.pit), f.e[1] + sin(f.pit), f.e[2] - cos(f.yaw) * cos(f.pit)], fov: f.fov, sr: 110, st: [f.e[0] - sin(f.yaw) * 70, p.y, f.e[2] - cos(f.yaw) * 70] }; }
  if (S.cam === 'side') { const c = stand_(s, shotAt(s, t)), q = mean(s, t, .1, .1) || p; let d = 0, m = 0; for (let i = -4; i <= 4; i++) { const r = spot(s, clamp(t + i * .1, Q.start, Q.end)); if (!r || hypot(r.x - p.x, r.z - p.z) > 60) continue; d += Math.log(max(4, hypot(r.x - c.e[0], r.y - c.e[1], r.z - c.e[2]))); m++; } d = m ? Math.exp(d / m) : 12; /* (the zoom follows the way there over most of a second, so it doesn't snap as a fast kart goes by, and a faster kart gets a wider picture, so the background rushes past no quicker) */ return { ...base, e: c.e, t: [q.x, q.y + .45, q.z], fov: clamp(2 * Math.atan(3.3 * (c.g || 1) / d) / S.zoom, .09, 1.15), sr: 55 }; }
  if (S.cam === 'driver') { const u = p.u, f = p.f, e = [0, 1, 2].map(i => [p.x, p.y, p.z][i] + u[i] * .98 - f[i] * .3); return { ...base, e, t: e.map((v, i) => v + f[i] * 6 - u[i] * 1.5), fov: 1.15 / S.zoom, near: .06 }; }
  if (S.cam === 'map') { const L = S.D ? S.D.size / 2 : 500, b = S.bounds ||= bounds(), w = innerWidth, h = innerHeight - 120, d = max(b.d / h * innerHeight, b.w / w * innerHeight) * .56 / S.zoom, c = S.zoom > 1.3 ? [p.x, p.z] : [b.x, b.z]; return { ...base, e: [c[0], b.y + d / Math.tan(.3), c[1] + .01], t: [c[0], b.y, c[1]], fov: .6, near: 5, far: 14000, sr: L, st: [c[0], b.y, c[1]] }; }
  const g = follow(s, t, p), a = g.a - S.yaw, i = g.pit + S.pit - PIT, d = g.back * S.dist / DIST, y = p.y + g.up, e = [p.x - cos(a) * cos(i) * d - sin(a) * g.side, y + sin(i) * d, p.z + sin(a) * cos(i) * d - cos(a) * g.side]; e[1] = max(e[1], under(e[0], e[2]) < p.y + 5 ? under(e[0], e[2]) + .5 : -1e4, ground(e[0], e[2]) < p.y + 6 ? ground(e[0], e[2]) + .4 : -1e4); return { ...base, fov: g.fov, oy: g.lift, e, t: [p.x - sin(a) * g.side, y, p.z - cos(a) * g.side] };
}
function bounds() { let a = 1e9, b = -1e9, c = 1e9, d = -1e9, y = 0, n = 0; for (let i = 0; i < Q.sum.n; i += 30) for (const v of Q.sum.at[i]) if (v && v[0]) { const x = v[NODE] * X, z = -v[NODE + 1] * X; a = min(a, x); b = max(b, x); c = min(c, z); d = max(d, z); y += v[NODE + 2] * X; n++; } return { x: (a + b) / 2, z: (c + d) / 2, w: b - a + 60, d: d - c + 60, y: y / max(1, n) }; }
const cut = c => { S.cam = c; S.zoom = 1; if (c === 'free') { const k = cam || look(S.t), d = k.t.map((v, i) => v - k.e[i]), l = hypot(...d); S.free = { e: k.e.slice(), yaw: atan2(-d[0], -d[2]), pit: Math.asin(d[1] / l), fov: clamp(k.fov, .5, 1.1) }; } dirty = true; ui(); };

// ---- flames, sparks, smoke and marks, from what the game said the kart was doing ----
const rnd = n => { let x = Math.imul(n ^ n >>> 15, 0x2c1b3c6d); x = Math.imul(x ^ x >>> 12, 0x297a2d39); return ((x ^ x >>> 15) >>> 0) / 4294967296; };
function effects(t) {
  const fire = [], smoke = [], marks = [], T = Q.sum.t, e = cam.e, HZ = 90;
  Q.racers.forEach((r, s) => {
    const p = spot(s, t); if (!p) return; const near = hypot(p.x - e[0], p.y - e[1], p.z - e[2]) * cam.fov; if (near > 110) return; const wheels = cars.cars[s]?.nodes, rear = wheels && cars.cars[s].on;
    const four = rear ? [4, 5, 2, 3].map(i => wheels[i]).filter(Boolean).map(m => { const a = [m[3] - p.x, m[11] - p.y, -m[7] - p.z], f = a[0] * p.f[0] + a[1] * p.f[1] + a[2] * p.f[2], u = a[0] * p.u[0] + a[1] * p.u[1] + a[2] * p.u[2], q = cross(p.f, p.u); return [a[0] * q[0] + a[1] * q[1] + a[2] * q[2], f, u]; }) : [[-.35, -.46, 0], [.35, -.46, 0], [-.35, .46, 0], [.35, .46, 0]], all = four, back = four.slice(0, 2);
    const from = (q, l) => { const x = cross(q.f, q.u); return [0, 1, 2].map(i => [q.x, q.y, q.z][i] + x[i] * l[0] + q.f[i] * l[1] + q.u[i] * l[2]); };
    // boost: a white heart in orange, red at the edge, out of both pipes; it flickers
    const here = at(Q.index(t), s), known = Q.info?.racers?.[s]?.pipes, pipes = known || [[-.24, back[0][1] - .08, .17], [.24, back[0][1] - .08, .17]], burn = here?.[0] ? here[STATE.flags] >> 4 & 7 : 0; if (known ? burn && burn < 4 : here?.[0] && here[STATE.flags] & 2) for (const [x, y, z] of pipes) { const f = floor(t * 60) * 97 + s * 31 + (x > 0 ? 7 : 0), L = .85 + .4 * rnd(f); for (let j = 0; j < 24; j++) { const v = j / 23, w = .125 * (1 - v) ** .7 * (.7 + 1.9 * v * (1 - v)), k = 1 - .75 * v * v, c = from(p, [x + (rnd(f + j) - .5) * .05 * v, y - v * L, z + (rnd(f + 40 + j) - .5) * .05 * v]); fire.push(...c, w * 2.3, .8, .09, .02, .15 * k, ...c, w * 1.5, 1, .34, .06, .2 * k); if (v < .7) fire.push(...c, w * .95, 1, .82, .52, .34 * k); } }
    const n1 = floor(t * HZ); for (let n = n1; n > n1 - HZ * .9; n--) {
      const u = n / HZ, age = t - u, i = Q.index(u); if (u < Q.start) break; const a = at(i, s); if (!a || !a[0]) continue; let g = a[STATE.flags]; if (S.air[s][i]) g &= ~1; if (!g) continue; const q = spot(s, u); if (!q) continue; const h = n * 64 + s * 7919;
      if (g & 1) { for (const [j, w] of back.entries()) { if (age < .5) { const c = from(q, [w[0] + (rnd(h + 6 + j) - .5) * .3, w[1] - .15, w[2] - .04 + age * .16]), l = hypot(c[0] - e[0], c[1] - e[1], c[2] - e[2]), k = (1 - age / .5) * min(1, age * 40) * clamp((l - 1.1) / 2.2, 0, 1), a = .62 * k; if (a > .004) smoke.push(...c, .26 + age * .85, .66, .65, .58, a); } } }
      if (g & 4 && age < .35) { const d = touch(s, i), x = cross(q.f, q.u); for (let j = 0; j < 3; j++) { const v = [-d * (.4 + 2.2 * rnd(h + 11 + j)), -2 - 7 * rnd(h + 13 + j), .4 + 2.6 * rnd(h + 15 + j)], k = 1 - age / .35, o = from(q, [d * .5, .35, .12]); for (let m = 0; m < 5; m++) { const b = max(0, age - m * .008); fire.push(...o.map((c, n) => c + (x[n] * v[0] + q.f[n] * v[1] + q.u[n] * v[2]) * b - (n === 1 ? 4.9 * b * b : 0)), .016 + .02 * k, 1.1 * k, (.5 + .35 * k) * k, .12 * k, k * .8); } } }
    }
    // tyre marks of the last seconds
    if (near < 80) { const end = Q.index(t); for (const w of all) { let was = null; for (let i = max(0, Q.index(t - 9)); i <= end; i += i > end - 6 ? 1 : 3) { const a = at(i, s); if (!a || !(a[STATE.flags] & 1) || S.air[s][i]) { was = null; continue; } const q = spot(s, T[i]); if (!q) { was = null; continue; } const c = from(q, [w[0], w[1], w[2] - .15]), x = cross(q.f, q.u), k = min(1, (9 - (t - T[i])) / 3), now = [c.map((v, j) => v - x[j] * .1), c.map((v, j) => v + x[j] * .1), k, c]; if (was && hypot(c[0] - was[3][0], c[2] - was[3][2]) < 5) marks.push(...was[0], was[2], -1, ...was[1], was[2], 1, ...now[0], k, -1, ...was[1], was[2], 1, ...now[1], k, 1, ...now[0], k, -1); was = now; } } }
  });
  gl.fire = new Float32Array(fire); gl.smoke = new Float32Array(smoke); gl.marks = new Float32Array(marks);
}
/** The side on which something stands against a kart: 1 right, -1 left. */
const touched = new Map();
function touch(s, i) { const k = i * 16 + s; let d = touched.get(k); if (d) return d; const q = spot(s, Q.sum.t[i]), x = cross(q.f, q.u), l = near(q, 4), a = [q.x, q.y + .35, q.z]; d = 1; for (const r of [.9, 1.5, 2.4]) { const v = [1, -1].map(m => hidden(a, a.map((c, n) => c + x[n] * m * r), l)); if (v[0] !== v[1]) { d = v[0] ? 1 : -1; break; } } touched.set(k, d); return d; }
const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];

// ---- drawing ----
let busy = false, tickUi = 0; S.redraw = () => { dirty = true; };
async function tick(now) {
  requestAnimationFrame(tick); const dt = min(.1, (now - last) / 1000); last = now; if (S.on) { S.t += dt * S.speed; if (S.t >= Q.end) { S.t = Q.end; S.on = false; ui(); } dirty = true; } if (S.cam === 'free' && fly(dt)) dirty = true; if (!dirty || busy) return; busy = true; dirty = false;
  try { await draw(S.t); if (now - tickUi > 90 || !S.on) { tickUi = now; live(); } } catch (e) { console.error(e); } busy = false;
}
async function draw(t) {
  const { a, b, k } = await Q.around(t); gl.now = t; cars.show(a, b, k, S.cam === 'driver' ? S.who : -1); move(a, b, k); cam = S.view = look(t); effects(t); { const k = spot(S.who, t); if (k && S.cam !== 'map') scene.tufts(k.x, k.z); } const L = scene.look || {}, o = world ? sky(world.D, L, cam) : { sun: [.4, .8, .4], sunC: [1, .92, .8], sky: { top: [.18, .4, .7], hor: [.62, .74, .84] }, fog: [.62, .74, .84], fd: 3000, noLand: true };
  if (S.cam === 'map') o.fog = null; PM = gl.draw(cam, { ...o, small: S.cam !== 'map', grid: 0, lim: world ? world.D.size / 2 : 1e9 }).P; over(t);
}
/** Names over the karts; everybody as a dot on the map. */
function over(t) {
  const c = $('#ov'), x = c.getContext('2d'), r = S.r; x.setTransform(1, 0, 0, 1, 0, 0); x.clearRect(0, 0, c.width, c.height); const map = S.cam === 'map'; if (!S.names && !map) return; x.setTransform(r, 0, 0, r, 0, 0); x.font = '600 13px "Segoe UI",system-ui,sans-serif'; x.textBaseline = 'middle'; const l = [];
  Q.racers.forEach((q, s) => { if (s === S.who && !map && (S.cam === 'driver' || S.cam === 'chase')) return; const p = spot(s, t); if (!p) return; const y = p.y + (map ? 0 : 1.35), w = PM[3] * p.x + PM[7] * y + PM[11] * p.z + PM[15]; if (w < 1) return; const d = hypot(p.x - cam.e[0], p.y - cam.e[1], p.z - cam.e[2]) * cam.fov; if (!map && d > 240) return; l.push({ s, q, d, px: (PM[0] * p.x + PM[4] * y + PM[8] * p.z + PM[12]) / w * innerWidth / 2 + innerWidth / 2, py: innerHeight / 2 - (PM[1] * p.x + PM[5] * y + PM[9] * p.z + PM[13]) / w * innerHeight / 2, v: p.v }); });
  l.sort((a, b) => b.d - a.d); for (const n of l) { const on = n.s === S.who, text = map && !S.names ? '' : `${n.v[STATE.place] > 0 ? n.v[STATE.place] : ''}  ${name(n.q)}`.trim(), w = x.measureText(text).width; x.globalAlpha = map ? 1 : clamp((240 - n.d) / 90, .15, 1) * .95; if (map) { x.beginPath(); x.arc(n.px, n.py, on ? 8 : 6, 0, 7); x.fillStyle = HUES[n.s % HUES.length]; x.fill(); x.lineWidth = 2; x.strokeStyle = on ? '#fff' : '#111'; x.stroke(); if (!text) continue; n.px += 14 + w / 2; }
    x.fillStyle = 'rgba(12,12,14,.68)'; x.beginPath(); x.roundRect(n.px - w / 2 - 13, n.py - 11, w + 21, 22, 5); x.fill(); x.fillStyle = HUES[n.s % HUES.length]; x.fillRect(n.px - w / 2 - 9, n.py - 6, 3, 12); x.fillStyle = '#fff'; x.fillText(text, n.px - w / 2 - 1, n.py + .5); } x.globalAlpha = 1;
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
  $('#tnames').classList.toggle('on', S.names); $('#tpad').classList.toggle('on', S.pad); $('#tnames').setAttribute('aria-pressed', S.names); $('#tpad').setAttribute('aria-pressed', S.pad); $('#pad').hidden = !S.pad; $('#keys').innerHTML = KEYS.map(([n]) => `<span>${n}</span>`).join(''); if (Q) live(); dirty = true;
}
$('#speeds').onclick = e => { const v = e.target.dataset.v; if (v) { S.speed = +v; ui(); } }; $('#cams').onclick = e => { const v = e.target.dataset.v; if (v) cut(v); };
$('#tnames').onclick = () => { S.names = !S.names; ui(); }; $('#tpad').onclick = () => { S.pad = !S.pad; ui(); };
const go = t => { S.t = clamp(t, Q.start, Q.end); dirty = true; }, play = () => { if (!S.on && S.t >= Q.end - .01) S.t = Q.start; S.on = !S.on; ui(); }, step = d => { S.on = false; go(Q.sum.t[clamp(Q.index(S.t + 1e-6) + d, 0, Q.sum.n - 1)]); ui(); };
$('#play').onclick = play; $('#b5').onclick = () => go(S.t - 5); $('#f5').onclick = () => go(S.t + 5); $('#bf').onclick = () => step(-1); $('#ff').onclick = () => step(1);
const saved = () => { const b = $('#save'); b.textContent = 'Saved'; b.disabled = true; }; $('#save').onclick = async () => { try { await post('/api/replay/save', { file }); saved(); note('Saved. It stays in your list until you delete it.'); } catch (e) { note(e.message); } };
let noteT; const note = s => { const n = $('#note'); n.textContent = s; n.hidden = false; clearTimeout(noteT); noteT = setTimeout(() => n.hidden = true, 4000); };
const bare = on => { document.body.classList.toggle('bare', on); if (on) note('Press H to bring the controls back.'); }; $('#hide').onclick = () => bare(true);
/** How far behind the racer in front of all others somebody is, in seconds. */
function behind(s, lead, i) { if (s === lead) return 0; const want = at(i, s)?.[STATE.progress]; if (!want) return null; let l = 0, h = i; while (l < h) { const m = l + h >> 1; (at(m, lead)?.[STATE.progress] || 0) < want ? l = m + 1 : h = m; } return max(0, Q.sum.t[i] - max(S.go, Q.sum.t[l])); }
let boardKey = '';
function live() {
  const i = Q.index(S.t), l = Q.racers.map((r, s) => ({ r, s, v: at(i, s) })).filter(o => o.r).sort((a, b) => (a.v?.[STATE.place] || 99) - (b.v?.[STATE.place] || 99) || a.s - b.s), lead = l[0]?.s;
  const html = l.map(({ r, s, v }) => { const g = v && s !== lead ? behind(s, lead, i) : null; return `<li><button data-s="${s}" class="${s === S.who ? 'on' : ''} ${v && v[0] ? '' : 'gone'}" aria-pressed="${s === S.who}"><b>${v?.[STATE.place] > 0 ? v[STATE.place] : ''}</b><i style="background:${HUES[s % HUES.length]}"></i><span class="n">${esc(name(r))}</span><span class="g">${v?.[STATE.done] ? clock(v[STATE.time] / 1000) : g ? '+' + g.toFixed(1) : ''}</span></button></li>`; }).join(''); if (html !== boardKey) $('#board').innerHTML = boardKey = html;
  $('#clock').innerHTML = `${clock(max(0, S.t - S.go))} <span>/ ${clock(Q.end - S.go)}</span>`; line(); if (S.pad) pad(i);
}
$('#board').addEventListener('pointerdown', e => { const b = e.target.closest('button'); if (b) { S.who = +b.dataset.s; dirty = true; live(); } }); $('#board').addEventListener('click', e => { const b = e.target.closest('button'); if (b && !e.detail) { S.who = +b.dataset.s; dirty = true; live(); } });

// the line of time: laps, and where the followed racer drifted, boosted and hit something
const tl = $('#tl'); let strip = null;
function line() {
  const r = tl.getBoundingClientRect(), k = S.r, w = round(r.width * k), h = round(r.height * k); if (!w) return; if (tl.width !== w || tl.height !== h) { tl.width = w; tl.height = h; strip = null; } const x = tl.getContext('2d'), P = t => (t - Q.start) / (Q.end - Q.start || 1) * w;
  if (!strip || strip.who !== S.who || strip.c.width !== w) {
    const c = document.createElement('canvas'); c.width = w; c.height = h; const y = c.getContext('2d'); y.fillStyle = C.line; y.fillRect(0, h * .46, w, h * .3); const n = Q.sum.n; let a = 0; for (let i = 1; i <= n; i++) { const g = j => { const v = at(min(j, n - 1), S.who), f = v ? v[STATE.flags] : 0; return f & 8 ? 3 : f & 2 ? 2 : f & 1 ? 1 : 0; }; if (i < n && g(i) === g(a)) continue; const v = g(a); if (v) { y.fillStyle = [0, C.acc2, C.good, C.bad][v]; y.globalAlpha = v === 1 ? .55 : 1; y.fillRect(P(Q.sum.t[a]), h * .46, max(k, P(Q.sum.t[min(i, n - 1)]) - P(Q.sum.t[a])), h * .3); y.globalAlpha = 1; } a = i; }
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
cv.addEventListener('contextmenu', e => e.preventDefault()); cv.addEventListener('pointerdown', e => { cv.focus(); cv.setPointerCapture(e.pointerId); drag = [e.clientX, e.clientY]; });
cv.addEventListener('pointermove', e => { if (!drag) return; const dx = e.clientX - drag[0], dy = e.clientY - drag[1]; drag = [e.clientX, e.clientY]; if (S.cam === 'free') { S.free.yaw += dx * .004 * S.free.fov; S.free.pit = clamp(S.free.pit + dy * .004 * S.free.fov, -1.5, 1.5); } else if (S.cam === 'chase') { S.yaw -= dx * .006; S.pit = clamp(S.pit + dy * .004, -.05, 1.35); } dirty = true; });
cv.addEventListener('pointerup', () => drag = null); cv.addEventListener('dblclick', () => { S.yaw = 0; S.pit = PIT; S.dist = DIST; S.zoom = 1; dirty = true; });
cv.addEventListener('wheel', e => { e.preventDefault(); const k = exp(clamp(e.deltaY, -240, 240) * .0012); if (S.cam === 'chase') S.dist = clamp(S.dist * k, 1.4, 90); else if (S.cam === 'free') S.free.fov = clamp(S.free.fov * k, .12, 1.4); else S.zoom = clamp(S.zoom / k, S.cam === 'map' ? .7 : .35, 14); dirty = true; }, { passive: false });
function fly(dt) { const f = S.free, k = (a, b) => (held.has(a) ? 1 : 0) - (held.has(b) ? 1 : 0), x = k('KeyD', 'KeyA'), z = k('KeyW', 'KeyS'), y = k('KeyE', 'KeyQ'); if (!x && !y && !z) return false; const v = (held.has('ShiftLeft') || held.has('ShiftRight') ? 70 : 20) * dt; f.e[0] += (-sin(f.yaw) * cos(f.pit) * z + cos(f.yaw) * x) * v; f.e[2] += (-cos(f.yaw) * cos(f.pit) * z - sin(f.yaw) * x) * v; f.e[1] += (sin(f.pit) * z + y) * v; return true; }
addEventListener('keydown', e => {
  if (!Q || !$('#boot').hidden) return; held.add(e.code); if (e.ctrlKey || e.altKey || e.metaKey) return; const other = d => { const l = Q.racers.map((r, s) => ({ s, p: at(Q.index(S.t), s)?.[STATE.place] || 99 })).sort((a, b) => a.p - b.p), i = l.findIndex(o => o.s === S.who); S.who = l[(i + d + l.length) % l.length].s; dirty = true; live(); };
  const on = { Space: play, KeyP: play, ArrowLeft: () => go(S.t - 5), ArrowRight: () => go(S.t + 5), ArrowUp: () => other(-1), ArrowDown: () => other(1), Comma: () => step(-1), Period: () => step(1), Home: () => go(Q.start), End: () => go(Q.end), KeyN: () => $('#tnames').click(), KeyI: () => $('#tpad').click(), KeyH: () => bare(!document.body.classList.contains('bare')), Escape: () => document.body.classList.contains('bare') ? bare(false) : null, Minus: () => { S.speed = SPEEDS[max(0, SPEEDS.indexOf(S.speed) - 1)]; ui(); }, Equal: () => { S.speed = SPEEDS[min(SPEEDS.length - 1, SPEEDS.indexOf(S.speed) + 1)]; ui(); } }[e.code] || (/^Digit[1-5]$/.test(e.code) ? () => cut(CAMS[e.code[5] - 1][0]) : null); if (!on) return; if (e.code === 'Space' && document.activeElement?.tagName === 'BUTTON') document.activeElement.blur(); e.preventDefault(); on();
}); addEventListener('keyup', e => held.delete(e.code)); addEventListener('blur', () => held.clear());
