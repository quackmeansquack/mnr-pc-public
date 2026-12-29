// What the game's weapons look like, in replays and behind the editor's test karts: missiles, lightning, sonic waves, portals, shields, and what a hit does to a
// kart. The models and pictures are the game's own; how they move, how big and how long they are is after its scripts (LUA/ITEMPARAMETERS, ITEMSETUP).
import { cross, rnd } from './fx.js';
import { hashU } from './pack.js';
import { unseen } from './decals.js';
const { min, max, hypot, floor, sin, cos, exp, abs, PI } = Math, clamp = (v, a, b) => min(b, max(a, v));
/** The weapons in the order a replay counts them (re/recomp/replay.h), and the four kinds a kart can hold with their colours. */
export const KINDS = ['', 'Straight_MkII', 'Seekr', 'HydraBase', 'HydraDrone', 'GunSecondary', 'BoltSeek', 'BoltChain', 'BoltStorm', 'BoltSecondary', 'SonicBomb', 'SonicCannon', 'SonicQuake', 'SonicSecondary', 'Portal', 'TetheredPortal', 'SuperCrgSecondary', 'ItemPod', 'FuelTrap', 'PropBolt'];
export const HELD = [null, ['Missiles', '#ff7a2f'], ['Lightning', '#b45cff'], ['Sonic', '#35b8ff'], ['Super charge', '#8fdc1e']];
const GUN = [1, .45, .14], BOLT = [.62, .3, 1], SONIC = [.3, .75, 1], SUPER = [.6, 1, .12], WHITE = [1, 1, 1], OF = k => /^Bolt|PropBolt/.test(k) ? BOLT : /^Sonic/.test(k) ? SONIC : /Super|Portal|Fuel/.test(k) ? SUPER : GUN;
const PICS = { core: 'FX_SPR_EXPLOSIONCORE_01', mid: 'FX_SPR_EXPLOSIONMID_01', outer: 'FX_SPR_EXPLOSIONOUTER_01', puff: 'FX_SPR_MISSILE_01', jericho: 'FX_SPR_JERICHO_01', bolt: 'FX_LIGHTNING', plasma: 'FX_FLR_PLASMABALL_01', wave: 'FX_GEO_SONICGRAD_01', portal: 'FX_SPR_SUPERCHARGEPORTAL_04', head: 'FX_FLR_SONICCANNONHEAD_01', burst: 'FX_FLR_SONICCANNONBURST_01', hole: 'FX_SPR_SONICLEVEL3CENTER_01', sun: 'FX_SPR_SHIELDSUNRING_02', rim: 'FX_FLR_SONICEVENTHORIZONGLOW_01', clouds: 'FX_SPR_EVENTHORIZONCLOUDS_01', flare: 'FX_FLR_FLARE_04', blast: 'FX_FLR_GUNBLAST_03', impact: 'FX_SPR_WALLIMPACT_01', fuel: 'FX_ANIM_FUELTRAP_D_01' };
const MODELS = { Straight_MkII: 'StraightShot', Seekr: 'Seeker', HydraDrone: 'Seeker', HydraBase: 'Hydra', BoltStorm: 'Hydra', SonicCannon: 'SonicCannon', ItemPod: 'FX_CapsulePickup_Geo' };
/** How long something is still seen after it is gone, in seconds. */
export const AFTER = 1.1;

/** The meshes of one of the game's models with their pictures, to be put somewhere with gl.put. */
const SHINES = 0x19b62a8d; // (lamps and lit signs: a second picture says which parts shine by themselves)
export const solid = (gl, res, m) => m.done ||= Promise.all(m.meshes.map(async x => { if (unseen(x)) return null; const c = x.textures.find(t => t.slot === 0xdce06689)?.id, t = c && await res.picture(c); if (c && !t && x.textures.some(t => t.slot === 0x19410f73) || /^GEN_TRANSPARENT/i.test(t?.name)) return null; const f = x.shader === SHINES && x.textures.find(t => t.slot === 0x19410f73)?.id, s = f && await res.picture(f), made = Object.assign(gl.mesh(x, t?.t, t?.cut || (/_trans/i.test(x.material) ? -2 : 0)), { anim: x.anim, glow: s?.t }); if (gl.real) made.real = await gl.real.material(x, id => res.picture(id), 'inst').catch(e => (console.warn(x.material, e), null)); return made; })).then(l => l.filter(Boolean));

export class WeaponFx {
  constructor(gl, res) { this.gl = gl; this.res = res; this.pic = {}; this.mod = {}; }
  load() {
    return this.ready ||= Promise.all([...Object.entries(PICS).map(async ([k, n]) => { this.pic[k] = (await this.res.picture(hashU(n)))?.t; }), ...[...new Set(Object.values(MODELS))].map(async n => { const m = await this.res.model(hashU(n)); if (m) this.mod[n] = await solid(this.gl, this.res, m); })]).catch(e => console.warn('Weapons', e));
  }
  // ---- shapes: textured triangles, nine numbers a corner (place, picture, colour and strength) ----
  list(name, add) { const k = name + add; return this.out[k] ||= (this.out[k] = { tex: this.pic[name], add, v: [] }); }
  quad(name, add, a, b, c, d, k, al, uv = [0, 0, 1, 1]) { const l = this.list(name, add).v, [u0, v0, u1, v1] = uv, [r, g, h] = k; l.push(...a, u0, v0, r, g, h, al, ...b, u1, v0, r, g, h, al, ...c, u1, v1, r, g, h, al, ...a, u0, v0, r, g, h, al, ...c, u1, v1, r, g, h, al, ...d, u0, v1, r, g, h, al); }
  /** How far a place is from the eye. */
  off(p) { return hypot(p[0] - this.e[0], p[1] - this.e[1], p[2] - this.e[2]); }
  /** Facing the eye. size: half as wide as it is. Fades when the eye gets into it, or it would cover the whole picture. */
  disc(name, p, size, spin, k, al, add = 1, uv) { al *= clamp(this.off(p) / size - .5, 0, 1); if (al > .004) this.flat(name, p, this.r, this.u, size, spin, k, al, add, uv); }
  /** In the plane of x and y. */
  flat(name, p, x, y, size, spin, k, al, add = 1, uv) { const c = cos(spin) * size, s = sin(spin) * size, a = [0, 1, 2].map(i => x[i] * c + y[i] * s), b = [0, 1, 2].map(i => y[i] * c - x[i] * s), q = (i, j) => [p[0] + a[0] * i + b[0] * j, p[1] + a[1] * i + b[1] * j, p[2] + a[2] * i + b[2] * j]; this.quad(name, add, q(-1, -1), q(1, -1), q(1, 1), q(-1, 1), k, al, uv); }
  /** A strip through some points. w and al: width and strength at each, 0 (first) to 1. */
  strip(name, P, w, k, al, add = 1) {
    let was = null; for (let i = 0; i < P.length; i++) { const p = P[i], a = P[max(0, i - 1)], b = P[min(P.length - 1, i + 1)], s = cross([b[0] - a[0], b[1] - a[1], b[2] - a[2]], [p[0] - this.e[0], p[1] - this.e[1], p[2] - this.e[2]]), u = i / (P.length - 1 || 1), far = this.off(p), l = min(w(u), far * .06) / (hypot(...s) || 1), now = [p.map((v, j) => v - s[j] * l), p.map((v, j) => v + s[j] * l), u * 2, al(u) * clamp((far - 1.2) / 3, 0, 1)]; // (thin and faint close to the eye)
      if (was) { const [r, g, h] = k, v = this.list(name, add).v, c = (p, u, z) => v.push(...p, u, z[2], r, g, h, z[3]); c(was[0], 0, was); c(was[1], 1, was); c(now[1], 1, now); c(was[0], 0, was); c(now[1], 1, now); c(now[0], 0, now); } was = now; }
  }
  /** A bolt from one place to another that never looks the same twice. */
  bolt(a, b, seed, wide, amp, k, al = 1) {
    const d = [b[0] - a[0], b[1] - a[1], b[2] - a[2]], L = hypot(...d); if (L < .05 || al < .01) return; const n = clamp(floor(L / .9) + 3, 4, 18), x = cross(d, abs(d[1]) > L * .8 ? [1, 0, 0] : [0, 1, 0]), lx = hypot(...x) || 1, y = cross(d, x), ly = hypot(...y) || 1, P = [];
    for (let i = 0; i <= n; i++) { const u = i / n, e = amp * sin(PI * u) ** .5, p = (rnd(seed + i * 7) - .5) * 2 * e / lx, q = (rnd(seed + i * 7 + 3) - .5) * 2 * e / ly; P.push([0, 1, 2].map(j => a[j] + d[j] * u + x[j] * p + y[j] * q)); } this.strip('bolt', P, () => wide, k, () => .9 * al); this.strip('bolt', P, () => wide * .38, WHITE, () => al);
  }
  /** Part of a ball. look(up, facing): [across the picture, strength] for a height of -1 to 1 and how squarely the eye sees it. */
  ball(name, p, r, k, look, low = -1, add = 1) {
    const N = 20, H = 10, [cr, cg, cb] = k, v = this.list(name, add).v, at = (i, j) => { const e = low * PI / 2 + (1 - low) * PI / 2 * j / H, a = i / N * 2 * PI, n = [cos(a) * cos(e), sin(e), sin(a) * cos(e)], q = [p[0] + n[0] * r, p[1] + n[1] * r, p[2] + n[2] * r], d = [q[0] - this.e[0], q[1] - this.e[1], q[2] - this.e[2]], f = abs(d[0] * n[0] + d[1] * n[1] + d[2] * n[2]) / (hypot(...d) || 1), [w, al] = look(n[1], f); return [...q, i / N * 4, w, cr, cg, cb, al]; };
    let was = null; for (let j = 0; j <= H; j++) { const row = Array.from({ length: N + 1 }, (_, i) => at(i, j)); if (was) for (let i = 0; i < N; i++) v.push(...was[i], ...was[i + 1], ...row[i + 1], ...was[i], ...row[i + 1], ...row[i]); was = row; }
  }

  // ---- what they are made of ----
  /** One that goes off. a: how long ago. */
  explode(p, a, size, seed) {
    if (a < 0 || a > AFTER) return; const g = 1 - exp(-a * 8), hot = clamp(1 - a / .55, 0, 1), s = i => rnd(seed * 31 + i); if (a < .16) this.disc('flare', p, size * 3.4 * (1 - a / .3), s(1) * 6, [1, .8, .5], .8 * (1 - a / .16));
    for (let i = 0; i < 12; i++) { const y = s(i * 5) * 2 * PI, e = s(i * 5 + 1) * 1.45 - .1, r = size * (.25 + 1.25 * s(i * 5 + 2)) * g, q = [p[0] + cos(y) * cos(e) * r, p[1] + sin(e) * r + a * .5, p[2] + sin(y) * cos(e) * r], w = size * (.55 + .75 * s(i * 5 + 3)) * (.45 + g); if (i < 8) this.disc('outer', [q[0], q[1] + a * 1.1, q[2]], w * 1.35, s(i * 5 + 4) * 6 + a, [.32, .3, .28], .75 * clamp(a / .12, 0, 1) * clamp(1.05 - a / AFTER, 0, 1), 0); if (hot) this.disc(i % 3 ? 'mid' : 'core', q, w, s(i * 5 + 4) * 6 + a * 2, [1, .78, .56], hot * (i % 3 ? .5 : .6)); }
  }
  /** A wave of sound that runs out to `far`, `long` seconds long. */
  wave(p, a, far, long) { if (a < 0 || a > long) return; const u = a / long, r = far * (1 - (1 - u) ** 2.4) + .3, k = (1 - u) ** 1.4; this.ball('wave', p, r, SONIC, (y, f) => [clamp(.5 + y * .9, 0, 1), k * (.22 + .75 * (1 - f) ** 1.5)], -.1); this.disc('burst', [p[0], p[1] + .4, p[2]], min(6, r), a * 3, WHITE, k * .9); }
  /** Smoke along the way something came. shot.at(u): where it was. */
  trail(S, t, long, size, name, k, al) { const step = 1 / 40; for (let n = floor(t / step); n > (t - long) / step; n--) { const u = n * step, a = t - u; if (u < S.born) break; if (S.died !== null && u > S.died) continue; const q = S.at(u); if (!q) continue; const h = S.id % 9973 + n, w = size * (.35 + 1.5 * a / long); this.disc(name, [q.p[0] + (rnd(h) - .5) * .16, q.p[1] + (rnd(h + 1) - .5) * .16 + a * .25, q.p[2] + (rnd(h + 2) - .5) * .16], w, rnd(h + 3) * 6 + a, k, al * (1 - a / long) * min(1, a * 25), 0); } }
  /** The way it came as points, the newest first. */
  way(S, t, long, n) { const l = []; for (let i = 0; i <= n; i++) { const u = t - long * i / n; if (u < S.born) break; const q = S.at(min(u, S.died ?? u)); if (q) l.push(q.p); } return l; }

  /** One weapon on its way, or just gone. */
  shot(S, t) {
    const k = KINDS[S.kind], a = t - S.born, gone = S.died === null ? -1 : t - S.died; if (a < 0 || gone > AFTER || !k) return; const alive = gone < 0, q = S.at(alive ? t : S.died); if (!q || hypot(q.p[0] - this.e[0], q.p[1] - this.e[1], q.p[2] - this.e[2]) * this.fov > 260) return; const { p, f, u } = q, K = OF(k), seed = S.id % 9973 + floor(t * 24) * 13, tail = [0, 1, 2].map(i => p[i] - f[i] * .62), m = alive && this.mod[MODELS[k]] && MODELS[k];
    if (m) { const s = cross(u, f), z = k === 'BoltStorm' ? 1.4 : 1; (this.mats[m] ||= []).push(f[0] * z, s[0] * z, u[0] * z, p[0], f[1] * z, s[1] * z, u[1] * z, p[1], f[2] * z, s[2] * z, u[2] * z, p[2]); }
    if (alive && a < .13 && /^(Straight|Seekr|Hydra|Bolt|SonicC)/.test(k)) this.disc('blast', p, 1.1, seed, K, 1 - a / .13);
    if (k === 'Straight_MkII' || k === 'Seekr' || k === 'HydraDrone' || k === 'HydraBase') {
      const big = k === 'HydraBase' ? 1.5 : k === 'Straight_MkII' ? 1.1 : .75; this.trail(S, t, k === 'HydraBase' ? 1.1 : .8, .5 * big, k === 'HydraBase' ? 'jericho' : 'puff', [.86, .84, .8], .5); if (alive) { const y = .8 + .4 * rnd(seed); this.disc('flare', tail, .85 * big * y, 0, [1, .6, .3], .9); this.disc('core', tail, .34 * big * y, seed, [1.4, 1.1, .8], 1); } else this.explode(p, gone, big * 1.35, S.id % 997);
    } else if (/^Bolt(Seek|Chain)|PropBolt/.test(k)) {
      const long = k === 'BoltChain' ? .42 : .26, P = this.way(S, t, long, 14), fade = alive ? 1 : clamp(1 - gone / .25, 0, 1); if (fade) { for (let j = 0; j < (k === 'BoltChain' ? 4 : 3); j++) { const l = P.map((c, i) => c.map((v, n) => v + (rnd(seed + i * 11 + j * 101 + n) - .5) * (i ? .75 : .1))); this.strip('bolt', l, u => .34 * (1 - u * .7), K, u => fade * (1 - u)); this.strip('bolt', l, u => .13 * (1 - u * .7), WHITE, u => fade * (1 - u)); } }
      if (alive) { this.disc('plasma', p, .95 + .25 * rnd(seed), seed, WHITE, .95); for (let j = 0; j < 3; j++) this.bolt(p, [0, 1, 2].map(i => p[i] + (rnd(seed + j * 17 + i) - .5) * 2.6), seed + j * 41, .12, .3, K, .8); } else if (gone < .3) { this.disc('plasma', p, 1.6 + gone * 5, 0, WHITE, 1 - gone / .3); for (let j = 0; j < 6; j++) this.bolt(p, [0, 1, 2].map(i => p[i] + (rnd(seed + j * 17 + i) - .5) * 4.4), seed + j * 41, .16, .5, K, 1 - gone / .3); }
    } else if (k === 'BoltStorm') { this.trail(S, t, .9, .6, 'jericho', [.75, .65, .95], .5); if (alive) { this.disc('plasma', p, 1.8 + .5 * rnd(seed), seed, WHITE, .9); for (let j = 0; j < 6; j++) this.bolt(p, [p[0] + (rnd(seed + j * 17) - .5) * 9, p[1] + (rnd(seed + j * 17 + 1) - .3) * 4, p[2] + (rnd(seed + j * 17 + 2) - .5) * 9], seed + j * 41, .2, .9, K, .9); } }
    else if (k === 'SonicBomb') this.wave(p, a, 30, .85);
    else if (k === 'SonicCannon') { if (alive) { this.disc('head', p, 1.5 + .25 * sin(t * 40), 0, WHITE, .75); const l = this.way(S, t, .5, 8); l.forEach((c, i) => i && this.disc('burst', c, 1.5 * (1 - i / 9), i + t * 4, WHITE, .5 * (1 - i / 9))); this.wave([p[0], p[1] - .5, p[2]], a % .35, 10, .35); } else this.wave(p, gone, 12, .6); }
    else if (k === 'SonicQuake') {
      const o = alive ? min(1, a * 2) : clamp(1 - gone / .5, 0, 1), c = [p[0], p[1] + 1, p[2]]; if (!o) return; this.disc('rim', c, 11 * o, 0, SONIC, .8 * o); this.disc('hole', c, 3.4 * o, 0, [.05, .1, .2], .95, 0); this.disc('head', c, 5.2 * o, 0, WHITE, .7 * o);
      for (let i = 0; i < 9; i++) { const v = ((i / 9 + t * .6) % 1), r = 14 * (1 - v) * o + 2, y = i * 2.4 + t * 3; this.disc('clouds', [c[0] + cos(y) * r, c[1] + sin(i * 1.7 + t) * 1.4, c[2] + sin(y) * r], 2.6 * (1.2 - v), y, [.45, .75, 1], .5 * sin(PI * v) * o, 0); } for (let j = 0; j < 4; j++) { const y = rnd(seed + j) * 6.3, r = 9 * o; this.bolt(c, [c[0] + cos(y) * r, c[1] + (rnd(seed + j + 9) - .3) * 5, c[2] + sin(y) * r], seed + j * 41, .16, .9, SONIC, .8 * o); }
    } else if (/Portal$/.test(k)) { const o = alive ? min(1, a * 4) : clamp(1 - gone / .6, 0, 1), x = cross(u, f), c = [p[0], p[1] + .8, p[2]]; if (o) { this.flat('portal', c, x, u, 2.5 * o, t * 2.2, SUPER, 1); this.flat('portal', c, x, u, 2.1 * o, -t * 3.1, [.9, 1, .5], 1); this.flat('rim', c, x, u, 2.6 * o, 0, SUPER, .5 * o); for (let j = 0; j < 14; j++) { const v = (rnd(S.id % 997 + j) + t * 1.4) % 1, y = j * 2.4 + t, r = 2.5 * o * (1 - v * .6); this.disc('flare', [0, 1, 2].map(i => c[i] + (x[i] * cos(y) + u[i] * sin(y)) * r + f[i] * v * -1.5), .2, 0, SUPER, 1 - v); } } }
    else if (k === 'FuelTrap') { const o = (alive ? min(1, a * 3) : clamp(1 - gone, 0, 1)); this.flat('fuel', [p[0], p[1] + .06, p[2]], [1, 0, 0], [0, 0, 1], 2.6 * o, S.id % 6, [.9, 1, .5], .85 * o, 0, [0, 0, .25, .25]); }
    else if (alive) { this.disc('flare', p, .9, t, K, .9); this.disc('core', p, .4, seed, K, .8); if (/Secondary$/.test(k)) this.trail(S, t, .4, .3, 'puff', K, .35); }
    if (/^(Gun|Bolt|Sonic|SuperCrg)Secondary$/.test(k) && !alive && k === 'GunSecondary') this.explode(p, gone, 1.2, S.id % 997);
  }
  /** A kart's shield, and what is left on it of a hit. c: { p, f, u, seed, shield, hit: the game's number for it or 0, since: how long } */
  kart(c, t) {
    const at = (r, f, u) => { const x = cross(c.f, c.u); return [0, 1, 2].map(i => c.p[i] + x[i] * r + c.f[i] * f + c.u[i] * u); }, seed = c.seed * 131 + floor(t * 24) * 13, mid = at(0, 0, .42), h = c.hit;
    if (c.shield) { const y = .9 + .1 * sin(t * 18 + c.seed); this.ball('', mid, 1.3, [1, .66, .1], (_, f) => [0, y * (.07 + .8 * (1 - f) ** 2.4)]); this.disc('sun', mid, 1.72, t * .8, [1, .8, .4], .55 * y); }
    if (h >= 6 && h <= 8) { for (let j = 0; j < 4 + h - 6; j++) { const q = i => rnd(seed + j * 19 + i) - .5; this.bolt(at(q(1) * 1.1, q(2) * 1.5, .1 + q(3) + .4), at(q(4) * 1.1, q(5) * 1.5, .1 + q(6) + .4), seed + j * 41, .09, .22, BOLT, .95); } this.disc('plasma', mid, 1.1 + .3 * rnd(seed), 0, WHITE, .35); }
    if (h === 8 && c.since < .4) { const k = 1 - c.since / .4; for (let j = 0; j < 3; j++) this.bolt([mid[0] + (rnd(c.seed + j) - .5) * 3, mid[1] + 11, mid[2] + (rnd(c.seed + j + 5) - .5) * 3], at(0, 0, 0), seed + j * 41, .5, 1.1, BOLT, k); this.disc('flare', mid, 4.5, 0, BOLT, k); }
    if (h >= 9 && h <= 11 && c.since < .35) this.disc('burst', mid, 2.4 + c.since * 6, t * 5, WHITE, 1 - c.since / .35);
    if (h >= 12 && h <= 14 && c.since > .15) for (let j = 0; j < 14; j++) { const v = (j / 14 + t * .9) % 1; this.disc('puff', at((rnd(j + c.seed) - .5) * .7, (rnd(j * 3 + c.seed) - .5) * .9, .3 + v * 1.6), .25 + v * .5, j + t, [.22, .21, .2], .45 * (1 - v), 0); }
  }
  /** Everything for one picture. shots: { id, kind, born, died (null while it is there), at(u): { p, f, u } or null }. cam: { e, t, fov }. */
  show(shots, karts, t, cam) {
    const d = [0, 1, 2].map(i => cam.t[i] - cam.e[i]), n = v => { const l = hypot(...v) || 1; return v.map(x => x / l); }; this.e = cam.e; this.fov = cam.fov; this.r = n(cross(d, abs(d[1]) > hypot(...d) * .999 ? [0, 0, -1] : [0, 1, 0])); this.u = n(cross(this.r, d)); this.out = {}; this.mats = {};
    for (const S of shots) this.shot(S, t); for (const c of karts) if (c.shield || c.hit) if (hypot(c.p[0] - this.e[0], c.p[1] - this.e[1], c.p[2] - this.e[2]) * this.fov < 160) this.kart(c, t);
    this.gl.glows = Object.values(this.out).filter(l => l.v.length && l.tex !== undefined || l === this.out['1']).map(l => ({ ...l, v: new Float32Array(l.v) })).sort((a, b) => a.add - b.add); for (const [k, m] of Object.entries(this.mod)) this.gl.put('wx' + k, m, new Float32Array(this.mats[k] || []));
  }
  hide() { this.gl.glows = null; for (const k of Object.keys(this.mod)) this.gl.put('wx' + k, this.mod[k], null); }
}
/** Something fired in a replay: s.t the times, s.p places, s.q turns, in the game's axes. */
export function flown(s) {
  // (the game makes some of them before it knows where they go: what lies before an impossible jump is not their place)
  let b = 0; for (let i = 1; i < s.t.length && s.t[i] - s.t[0] < 2; i++) { const d = hypot(...[0, 1, 2].map(k => s.p[3 * i + k] - s.p[3 * i - 3 + k])) / 4096; if (d > 12 && d > 400 * (s.t[i] - s.t[i - 1])) b = i; } if (b) s = { ...s, t: s.t.slice(b), p: s.p.slice(3 * b), q: s.q.slice(4 * b) };
  const n = s.t.length, at = u => {
    if (u < s.t[0] - .001 || u > s.t[n - 1] + .02) return null; let l = 0, h = n - 1; while (l < h) { const m = l + h + 1 >> 1; s.t[m] <= u ? l = m : h = m - 1; } const j = min(n - 1, l + 1), k = j > l ? clamp((u - s.t[l]) / (s.t[j] - s.t[l] || 1), 0, 1) : 0, g = i => (s.p[3 * l + i] + (s.p[3 * j + i] - s.p[3 * l + i]) * k) / 4096;
    const c = hypot(...[0, 1, 2, 3].map(i => s.q[4 * l + i])) || 1, [x, y, z, w] = [0, 1, 2, 3].map(i => s.q[4 * l + i] / c); return { p: [g(0), g(2), -g(1)], f: [1 - 2 * (y * y + z * z), 2 * (x * z - y * w), -2 * (x * y + z * w)], u: [2 * (x * z + y * w), 1 - 2 * (x * x + y * y), -2 * (y * z - x * w)] };
  }; return { id: s.id, kind: s.kind, born: s.t[0], died: s.t[n - 1] + 1 / 60, at };
}
