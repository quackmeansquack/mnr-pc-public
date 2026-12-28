// How props move: reads the game's own animation files (Havok 6.5, one per model that moves) and works out, from a prop's settings, what it does when.
const DIR = '/game/ANIMATION/KARTWORLD/', IDENT = [0, 0, 0, 0, 0, 0, 1, 1, 1, 1];

/** An animation file: its bones (each is a model; the first is the prop itself) and how they move. */
export function readMoves(d) {
  const v = new DataView(d.buffer, d.byteOffset, d.byteLength), txt = o => { let s = ''; while (d[o]) s += String.fromCharCode(d[o++]); return s; };
  const sec = Array.from({ length: v.getInt32(20) }, (_, i) => Array.from({ length: 7 }, (_, j) => v.getUint32(64 + 48 * i + 20 + 4 * j))), last = sec.at(-1), B = last[0], fix = new Map(), obj = [];
  for (let k = B + last[1]; k < B + last[2]; k += 8) if (v.getInt32(k) >= 0) fix.set(v.getInt32(k), v.getInt32(k + 4));
  for (let k = B + last[2]; k < B + last[3] - 11; k += 12) if (v.getInt32(k) >= 0) fix.set(v.getInt32(k), v.getInt32(k + 8));
  for (let k = B + last[3]; k < B + last[4] - 11; k += 12) if (v.getInt32(k) >= 0) obj.push([v.getInt32(k), txt(sec[v.getInt32(k + 4)][0] + v.getInt32(k + 8))]);
  const u = o => v.getUint32(B + o), f = o => v.getFloat32(B + o), out = { bones: [], clips: [] };
  for (const [o, c] of obj) {
    if (c === 'hkaSkeleton') { const par = fix.get(o + 4), names = fix.get(o + 12), ref = fix.get(o + 20); out.bones = Array.from({ length: u(o + 16) }, (_, i) => ({ name: txt(B + fix.get(fix.get(names + 4 * i))), up: v.getInt16(B + par + 2 * i), rest: [0, 1, 2, 4, 5, 6, 7, 8, 9, 10].map(j => f(ref + 48 * i + 4 * j)) })); }
    else if (c === 'hkaDeltaCompressedAnimation') out.clips.push(delta(d, v, B, o, u, f, fix.get(o + 0x68)));
    else if (c === 'hkaInterleavedUncompressedAnimation') { const n = u(o + 16), p = fix.get(o + 0x24), m = u(o + 0x28) / n; out.clips.push({ dur: f(o + 12), n: m, tr: Array.from({ length: n }, (_, t) => [0, 1, 2, 4, 5, 6, 7, 8, 9, 10].map(j => Float32Array.from({ length: m }, (_, i) => f(p + 48 * (i * n + t) + 4 * j)))) }); }
  }
  return out;
}
/** Blocks of poses: for each number that changes, its first value and then small steps of a few bits. */
function delta(d, v, B, o, u, f, at) {
  const nt = u(o + 16), np = u(o + 36), bs = u(o + 40), pr = d[B + o + 45], [nd, oi, si, bi, qi] = [0, 1, 2, 3, 4].map(i => u(o + 48 + 4 * i)), P = B + at, L = i => v.getFloat32(P + i, true), dyn = Array.from({ length: nd }, () => new Float32Array(np)); let q = qi;
  for (let from = 0; from < np; from += bs) {
    const n = Math.min(bs, np - from);
    for (let k = 0; k < nd; k++) {
      let x = 0; for (let i = 0; i < pr; i++, q += 4) if (i < n) dyn[k][from + i] = x = L(q); const w = d[P + bi + k], off = L(oi + 4 * k), sc = L(si + 4 * k), top = 2 ** w - 1, m = Math.max(0, n - pr);
      for (let i = 0; i < m; i++) { let b = i * w, s = 0; for (let j = 0; j < w; j++, b++) s += (d[P + q + (b >> 3)] >> (b & 7) & 1) * 2 ** j; dyn[k][from + pr + i] = x += off + s / top * sc; }
      q += m * w + 7 >> 3;
    }
  }
  const mk = u(o + 72), st = u(o + 80); let di = 0, s = 0;
  const tr = Array.from({ length: nt }, (_, t) => { const m = v.getUint16(P + mk + 2 * t, true), ch = []; for (const [a, n, sh] of [[0, 3, 0], [3, 4, 2], [7, 3, 4]]) { const ty = m >> sh & 3; for (let i = 0; i < n; i++) ch.push(ty === 2 ? IDENT[a + i] : ty === 0 && m >> (6 + a + n - 1 - i) & 1 ? dyn[di++] : L(st + 4 * s++)); } return ch; });
  return { dur: f(o + 12), n: np, tr };
}
/** One bone's place in a clip at a time: rows of three numbers and how far it is moved. */
function place(ch, clip, t) {
  const k = Math.min(1, Math.max(0, t / clip.dur)) * (clip.n - 1), i = Math.min(clip.n - 1, Math.floor(k)), j = Math.min(clip.n - 1, i + 1), z = k - i, g = (c, i) => typeof c === 'number' ? c : c[i], quat = i => { const q = [3, 4, 5, 6].map(n => g(ch[n], i)); if (Math.abs(q[3]) > 1.5) q[3] = Math.sign(q[3]) * Math.sqrt(Math.max(0, 1 - q[0] * q[0] - q[1] * q[1] - q[2] * q[2])); return q; };
  const a = quat(i), b = quat(j), s = a.reduce((x, c, n) => x + c * b[n], 0) < 0 ? -1 : 1, m = n => g(ch[n], i) * (1 - z) + g(ch[n], j) * z;
  return trs([m(0), m(1), m(2), ...a.map((c, n) => c * (1 - z) + b[n] * s * z), m(7), m(8), m(9)]);
}
function trs(p) {
  let [x, y, z, w] = p.slice(3, 7); const l = Math.hypot(x, y, z, w) || 1, [a, b, c] = p.slice(7); x /= l; y /= l; z /= l; w /= l;
  return [(1 - 2 * (y * y + z * z)) * a, 2 * (x * y - w * z) * b, 2 * (x * z + w * y) * c, p[0], 2 * (x * y + w * z) * a, (1 - 2 * (x * x + z * z)) * b, 2 * (y * z - w * x) * c, p[1], 2 * (x * z - w * y) * a, 2 * (y * z + w * x) * b, (1 - 2 * (x * x + y * y)) * c, p[2]];
}
/** a then b, both as three rows of four. */
export const mul = (a, b) => { const o = new Array(12); for (let i = 0; i < 3; i++) for (let j = 0; j < 4; j++) o[4 * i + j] = a[4 * i] * b[j] + a[4 * i + 1] * b[4 + j] + a[4 * i + 2] * b[8 + j] + (j === 3 ? a[4 * i + 3] : 0); return o; };

// ---- which files a prop uses ----
const TWO = { // [there, back]
  ai_stomper_single: ['AI_STOMPER_SINGLE', 'AI_STOMPER_SINGLE_UP'], ai_stomper_double_01: ['AI_STOMPER_DOUBLESYNC_01', 'AI_STOMPER_DOUBLESYNC_02'], ai_piledriver: ['AI_PILEDRIVER', 'AI_PILEDRIVERRESET'], ai_carcrusher: ['AI_CARCRUSHER', 'AI_CARCRUSHER_RESET'], ai_bearier: ['AI_BEARIER', 'AI_BEARIER2'],
  ai_popupblocker_01: ['AI_POPUPBLOCKER_01', 'AI_POPUPBLOCKER_01DOWN'], ai_popupblocker_02: ['AI_POPUPBLOCKER_02', 'AI_POPUPBLOCKER_02DOWN'], ai_popupblocker_03: ['AI_POPUPBLOCKER_03', 'AI_POPUPBLOCKER_03DOWN'], ai_popupclown: ['AI_POPUPCLOWN', 'AI_POPUPCLOWN_DOWN'], arc_drawbridge: ['ARC_DRAWBRIDGE', 'ARC_DRAWBRIDGEDOWN'],
  ai_slidingplatform: ['AI_SLIDINGPLATFORM', 'AI_SLIDINGPLATFORMB'], ai_solarpanel: ['AI_SOLARPANEL', 'AI_SOLARPANELB'], ai_tiltingplatform_01: ['AI_TILTINGPLATFORM_01A', 'AI_TILTINGPLATFORM_01B'], ai_giantmagnet: ['AI_GIANTMAGNET_IN', 'AI_GIANTMAGNET_OUT', 'AI_GIANTMAGNET'],
  prop_robosaurus: ['PROP_ROBOSAURUS_ATTACK1', 'PROP_ROBOSAURUS_AIRRESET', 'PROP_ROBOSAURUS_ATTACK2', 'PROP_ROBOSAURUS_GROUNDRESET', 'PROP_ROBOSAURUS_ATTACK3', 'PROP_ROBOSAURUS_FLAME', 'PROP_ROBOSAURUS_RESET'] };
/** What a wanderer's spot sends out. */
export const WANDERER = { ai_bouncerspawner: 'AI_Bouncer', ai_emberspawner: 'AI_Ember', ai_pounderspawner: 'AI_Pounder_01' };
const key = m => String(m || '').toLowerCase();

export class Moves {
  constructor(names) { this.have = new Set((names || []).map(n => n.toUpperCase())); this.done = new Map(); this.values = new Map(); }
  file(n) { let q = this.done.get(n); if (!q) { q = { now: null, p: fetch(DIR + n + '.HKX').then(async r => { if (!r.ok) throw new Error(n + ' ' + r.status); return q.now = readMoves(new Uint8Array(await r.arrayBuffer())); }).catch(e => { console.warn(n, e); return null; }) }; this.done.set(n, q); } return q; }
  /** A model's moving parts, or null: { bones, clips } once its files are there; then() is called when they arrive. */
  of(model, then) {
    const m = key(model); let q = this.values.get(m); if (q !== undefined) return q?.ready ? q : null;
    const names = (TWO[m] || [m.toUpperCase()]).filter(n => this.have.has(n)); if (!names.length) { this.values.set(m, null); return null; }
    q = { ready: false, two: !!TWO[m] }; this.values.set(m, q); q.p = Promise.all([...names, ...this.have.has(m.toUpperCase()) ? [m.toUpperCase()] : []].map(n => this.file(n).p)).then(l => { l = l.filter(x => x?.clips.length); const b = [...l].reverse().find(x => x.bones.length); if (!b) return this.values.set(m, null); q.bones = b.bones; q.root = Math.max(0, b.bones.findIndex(x => key(x.name) === m)); q.clips = l.slice(0, names.length).map(x => x.clips[0]); if (q.clips.length < names.length) q.two = false; q.ready = true; then?.(); }); return null;
  }
  /** The same, once it is there. */
  async whole(model) { this.of(model); await this.values.get(key(model))?.p; return this.of(model); }
  /** Where every bone is, against the prop: [clip, time] or null for at rest. The prop itself is only moved by what loops (balloons that bob). */
  pose(q, at) {
    const g = [], c = at && q.clips[at[0]], own = at && c && !q.two && q.bones.length === 1; q.bones.forEach((b, i) => { const l = c?.tr[i] ? place(c.tr[i], c, at[1]) : trs(b.rest); g[i] = i === q.root ? own ? mul(l, back(trs(b.rest))) : [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0] : b.up >= 0 ? mul(g[b.up], l) : l; }); return g;
  }
}
/** The other way round, for a place without a stretch. */
function back(m) { const o = [m[0], m[4], m[8], 0, m[1], m[5], m[9], 0, m[2], m[6], m[10], 0]; for (let i = 0; i < 3; i++) o[4 * i + 3] = -(o[4 * i] * m[3] + o[4 * i + 1] * m[7] + o[4 * i + 2] * m[11]); return o; }

// ---- what happens when ----
/** Steps one after another, again and again: [clip, seconds, from, to] with from and to as parts of the clip. */
function round(t, first, steps) {
  if (t < first) return [steps[0][0], steps[0][2] || 0, 0]; const all = steps.reduce((a, s) => a + s[1], 0) || 1; let x = (t - first) % all;
  for (const [i, [c, s, a = 0, b = a]] of steps.entries()) { if (x <= s) return [c, a + (b - a) * (s ? x / s : 1), i]; x -= s; } return [steps.at(-1)[0], steps.at(-1)[3] ?? 0, 0];
}
/** What a prop shows t seconds into a race: [clip, time], or null at rest. set(name) is one of its settings; clips are its files. */
export function phase(kind, model, q, set, t) {
  const b = kind.behaviour, d = i => q.clips[i]?.dur || 0, on = n => +set(n) > 0;
  if (['SingleStomper', 'Bearier'].includes(b) && q.two) return round(t, +set('InitialDelay'), [[0, .5, 0], [0, d(0), 0, d(0)], [0, +set('PauseTime'), d(0)], [1, d(1), 0, d(1)]]);
  if (b === 'GateAnimator' && q.two) { const out = on('StartsExtended'), p = +set('PauseLength'), a = out ? 1 : 0, c = 1 - a; if (!on('Cycles')) return [0, out ? d(0) : 0]; return round(t, +set('InitialDelay'), [[a, d(a), 0, d(a)], [a, p, d(a)], [c, d(c), 0, d(c)], [c, p, d(c)]]); }
  if (b === 'AdjustableRamp') { const top = +set('Angle') / 10 * d(0), s = +set('Angle') / 10, p = +set('PauseLength'), up = on('OnByDefault'); if (!on('Cycles')) return [0, up ? top : 0]; return round(t, p, up ? [[0, s, top, 0], [0, p, 0], [0, s, 0, top], [0, p, top]] : [[0, s, 0, top], [0, p, top], [0, s, top, 0], [0, p, 0]]); }
  if (['SlidingPlatform', 'TiltingPlatform', 'SolarPanel'].includes(b) && q.two) { if (!on('Cycles')) return [0, 0]; const p = +set('Duration'); return round(t, +set('InitialDelay'), [[0, d(0), 0, d(0)], [0, p, d(0)], [1, d(1), 0, d(1)], [1, p, d(1)]]); }
  if (b === 'RotatingPlatform') { const x = t % d(0); return [0, +set('StartBehaviour') === 0 ? d(0) - x : x]; }
  if (b === 'Magnet' && q.two) return round(t, +set('PauseBetweenAttacks'), [[0, d(0), 0, d(0)], [0, +set('Duration'), d(0)], [1, d(1), 0, d(1)], [1, +set('PauseBetweenAttacks'), d(1)]]);
  if (b === 'Robosaurus' && q.two) { const k = Math.min(2, Math.max(0, +set('AttackType') - 1)), a = 2 * k, l = k === 2 ? [[4, d(4), 0, d(4)], [5, d(5), 0, d(5)], [6, d(6), 0, d(6)]] : [[a, d(a), 0, d(a)], [a + 1, d(a + 1), 0, d(a + 1)]]; return round(t, 0, [...l, [l.at(-1)[0], +set('PauseBetweenAttacks'), d(l.at(-1)[0])]]); }
  if (b === 'Digger') { const p = +set('PauseTime'); return round(t, +set('InitialDelay'), [[0, d(0), 0, d(0)], [0, p, d(0)]]); }
  if (/Launcher/.test(b || '')) { const f = +set('Frequency') || 5; return [0, Math.min(d(0), t % f)]; }
  return d(0) ? [0, t % d(0)] : null;
}
/** Whether a prop that spits fire does so now: 0 no, a little while it lights, 1 fully. */
export function burning(kind, set, t) {
  const b = kind.behaviour; if (!['FlameVent', 'Incinerator', 'UFOwithLaser'].includes(b)) return 0; const j = +set('JetDuration'), p = +set('PauseBetweenJets'), x = t - +set('InitialDelay'); if (x < 0) return 0; const c = x % (j + p + 1); return c < p ? 0 : c < p + 1 ? .15 : 1;
}
/** Where a wanderer is, in metres right and ahead of its spot, and which way it looks. */
export function wander(kind, set, t, speed = 6) {
  const r = +set('Range') || 6; if (+set('Motion') === 0) { const c = 4 * r, x = t * speed % c; return x < 2 * r ? { x: x - r, y: 0, turn: -90 } : { x: 3 * r - x, y: 0, turn: 90 }; } const a = t * speed / r; return { x: r * Math.cos(a) - r, y: r * Math.sin(a), turn: a * 180 / Math.PI };
}
/** Which way a launcher points, in its own axes: x, but for these two. */
const AIM = { CannonLauncher: [0, -1], SnowballLauncher: [-1, 0] };
/** The way something thrown takes, in metres along `aim` and up, until it is as low as it started. */
export function flight(kind, set) {
  const G = 9.81; if (kind.behaviour === 'Launcher') { const L = +set('LandingX'), H = +set('MaxHeight'); return { aim: [1, 0], path: Array.from({ length: 33 }, (_, i) => { const x = i / 32; return [L * x, 4 * H * x * (1 - x)]; }), time: 2 * Math.sqrt(2 * H / G) }; }
  if (!/Launcher/.test(kind.behaviour || '')) return null; const v = +set('Speed'), a = +set('Angle') * Math.PI / 180, T = Math.min(5, Math.max(.8, 2 * v * Math.sin(a) / G + .3)); return { aim: AIM[kind.behaviour] || [1, 0], path: Array.from({ length: 33 }, (_, i) => { const t = T * i / 32; return [v * Math.cos(a) * t, v * Math.sin(a) * t - G * t * t / 2]; }), time: T };
}
