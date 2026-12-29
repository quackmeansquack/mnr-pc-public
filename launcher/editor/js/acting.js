// How characters and karts move: the game's own animations (ANIMATION/KART.BIN, Havok 6.5, spline compressed), played by the game's own rules (GLOBAL/ACT/*.ACT).
const { floor, sqrt, min, max, abs } = Math;

/** The animations of a bank: name in small letters -> { name, dur, frames, tracks, at(): poses }. A clip is unpacked when somebody asks for it. */
export function readBank(d) {
  const v = new DataView(d.buffer, d.byteOffset, d.byteLength), out = new Map(), txt = o => { let s = ''; while (d[o]) s += String.fromCharCode(d[o++]); return s; };
  for (let o = 0; o + 16 < d.length;) { const size = v.getUint32(o + 4); if (v.getUint32(o) === 0x8acf9964) { const name = txt(o + 44); let p = o + 48; while (v.getUint32(p) !== 0x57e0e057) p += 4; out.set(name.toLowerCase(), clip(name, d.subarray(p, o + 16 + size))); } o += 16 + size; }
  return out;
}
function clip(name, d) {
  let q = null; const get = () => q ||= unpack(d); return { name, get dur() { return get().dur; }, get frames() { return get().frames; }, get bones() { return get().bones; }, get data() { return get().data; }, get add() { return get().add; } };
}
/** (The packed part has its low bytes first.) { dur, frames, bones: the bone of every track, data: seven numbers (place, turn) a track a frame }. */
function unpack(d) {
  const v = new DataView(d.buffer, d.byteOffset, d.byteLength), txt = o => { let s = ''; while (d[o]) s += String.fromCharCode(d[o++]); return s; }, sec = Array.from({ length: v.getInt32(20) }, (_, i) => Array.from({ length: 7 }, (_, j) => v.getUint32(64 + 48 * i + 20 + 4 * j))), last = sec.at(-1), B = last[0], fix = new Map(); let an = -1, bi = -1;
  for (let k = B + last[1]; k < B + last[2]; k += 8) if (v.getInt32(k) >= 0) fix.set(v.getInt32(k), v.getInt32(k + 4));
  for (let k = B + last[3]; k < B + last[4] - 11; k += 12) if (v.getInt32(k) >= 0) { const c = txt(sec[v.getInt32(k + 4)][0] + v.getInt32(k + 8)); if (c === 'hkaSplineCompressedAnimation') an = v.getInt32(k); if (c === 'hkaAnimationBinding') bi = v.getInt32(k); }
  const u = o => v.getUint32(B + an + o), f = o => v.getFloat32(B + an + o), nt = u(0x10), nf = u(0x24), nb = u(0x28), most = u(0x2c), masks = u(0x30), starts = B + fix.get(an + 0x40), D = B + fix.get(an + 0x70), data = new Float32Array(nf * nt * 7), tb = fix.get(bi + 8), bones = Int16Array.from({ length: nt }, (_, i) => tb === undefined ? i : v.getInt16(B + tb + 2 * i));
  for (let b = 0; b < nb; b++) {
    const S = D + v.getUint32(starts + 4 * b), from = b * (most - 1), n = min(most, nf - from); let p = S + masks; const to4 = () => { p = D + (p - D + 3 & ~3); };
    const knots = () => { const c = v.getUint16(p, true), deg = d[p + 2], k = d.subarray(p + 3, p + 3 + c + deg + 2); p += 3 + c + deg + 2; return { c, deg, k }; };
    for (let t = 0; t < nt; t++) {
      const q = d[S + 4 * t], pm = d[S + 4 * t + 1], rm = d[S + 4 * t + 2], sm = d[S + 4 * t + 3];
      const three = (m, wide, set, none) => {
        if (m & 0xf0) { const K = knots(); to4(); const lo = [0, 0, 0], hi = [0, 0, 0], on = []; for (let c = 0; c < 3; c++) { if (m & 0x10 << c) { lo[c] = v.getFloat32(p, true); hi[c] = v.getFloat32(p + 4, true); p += 8; on.push(c); } else { lo[c] = hi[c] = m & 1 << c ? v.getFloat32(p, true) : none; if (m & 1 << c) p += 4; } }
          const P = Array.from({ length: K.c + 1 }, () => { const x = lo.slice(); for (const c of on) { const g = wide ? v.getUint16(p, true) / 65535 : d[p] / 255; p += wide ? 2 : 1; x[c] = lo[c] + (hi[c] - lo[c]) * g; } return x; }); to4(); for (let i = 0; i < n; i++) set?.(i, curve(K, P, i)); }
        else { const x = [none, none, none]; for (let c = 0; c < 3; c++) if (m & 1 << c) { x[c] = v.getFloat32(p, true); p += 4; } for (let i = 0; i < n; i++) set?.(i, x); } };
      three(pm, q & 3, (i, x) => data.set(x, ((from + i) * nt + t) * 7), 0);
      const rt = q >> 2 & 15, turn = () => { const x = quat(v, d, p, rt); p += [4, 5, 6, 3, 2, 16][rt]; return x; }, put = (i, x) => data.set(x, ((from + i) * nt + t) * 7 + 3), line = [4, 1, 2, 1, 2, 4][rt], al = () => { p = D + Math.ceil((p - D) / line) * line; };
      if (rm & 0xf0) { const K = knots(); al(); const P = Array.from({ length: K.c + 1 }, turn); to4(); for (let i = 0; i < n; i++) { const x = curve(K, P, i), l = Math.hypot(...x) || 1; put(i, x.map(e => e / l)); } }
      else { let x = [0, 0, 0, 1]; if (rm & 15) { al(); x = turn(); to4(); } for (let i = 0; i < n; i++) put(i, x); }
      three(sm, q >> 6 & 3, null, 1);
    }
  }
  return { dur: f(12), frames: nf, bones, data, add: bi >= 0 && v.getInt8(B + bi + 0x18) > 0 };
}
/** A place on a B-spline: knots in frames, control points of three or four numbers. */
function curve({ c, deg, k }, P, x) {
  let s = c; if (x < k[c + 1]) { s = deg; while (s < c && x >= k[s + 1]) s++; } const Q = []; for (let j = 0; j <= deg; j++) Q.push(P[s - deg + j].slice());
  for (let r = 1; r <= deg; r++) for (let j = deg; j >= r; j--) { const lo = k[j + s - deg], w = k[j + 1 + s - r] - lo, a = w ? (x - lo) / w : 0; for (let i = 0; i < Q[j].length; i++) Q[j][i] = Q[j - 1][i] * (1 - a) + Q[j][i] * a; } return Q[deg];
}
/** A packed turn: three of its four numbers, which one is missing and its sign. */
function quat(v, d, p, how) {
  if (how === 1) { let n = 0n; for (let i = 4; i >= 0; i--) n = n << 8n | BigInt(d[p + i]); return fill([0, 12, 24].map(b => (Number(n >> BigInt(b) & 0xfffn) - 2047) * .000345436), Number(n >> 36n & 3n), Number(n >> 38n & 1n)); }
  if (how === 2) { const a = [0, 2, 4].map(i => v.getUint16(p + i, true)); return fill(a.map(x => ((x & 0x7fff) - 0x3fff) * .000043161), a[1] >> 14 & 2 | a[0] >> 15 & 1, a[2] >> 15); }
  if (how === 5) return [0, 4, 8, 12].map(i => v.getFloat32(p + i, true)); throw new Error('turn ' + how);
}
const fill = (a, at, neg) => { const w = sqrt(max(0, 1 - a[0] * a[0] - a[1] * a[1] - a[2] * a[2])); a.splice(at, 0, neg ? -w : w); return a; };

// ---- The game's rules: which animation when. A tree of actions, each with what must hold for it, the clips it plays, where it can go from there and what it does with the hands.
/** The elements of a plain XML text: { tag, a: attributes, kids }. */
function xml(t) {
  const top = { tag: '', a: {}, kids: [] }, open = [top], re = /<(\/?)([A-Za-z_][\w.]*)((?:\s+[\w:]+\s*=\s*"[^"]*")*)\s*(\/?)>/g; let m; while (m = re.exec(t)) {
    if (m[1]) { open.pop(); continue; } const e = { tag: m[2], a: {}, kids: [] }; for (const [, k, x] of m[3].matchAll(/([\w:]+)\s*=\s*"([^"]*)"/g)) e.a[k] = x.replace(/&(lt|gt|quot|apos|amp);/g, (_, n) => ({ lt: '<', gt: '>', quot: '"', apos: "'", amp: '&' })[n]); open.at(-1).kids.push(e); if (!m[4]) open.push(e); }
  return top;
}
const NUMBER = { VehicleSpeed: 'Speed', KartAirTime: 'AirTime', WeaponShoulderCheck: 'ShoulderCheck' }, kid = (e, tag) => e.kids.find(k => k.tag === tag), low = p => p.toLowerCase();
/** What must hold, as lists of which one has to be true each ("or" stands between two that belong together), with the odds and whether they take turns. */
function rules(e) {
  const out = { all: [], odds: null, turn: false }; let not = false, or = false; const walk = l => { for (const c of l) {
    if (c.tag === 'ConditionGroup' || c.tag === 'Conditions') walk(c.kids); else if (c.tag === 'NotCondition') not = !not; else if (c.tag === 'ORCondition') or = true; else if (c.tag === 'RandomCondition') out.odds = +c.a.Weight; else if (c.tag === 'AnimationCycleCondition') out.turn = true;
    else if (c.tag.endsWith('Condition')) { const k = c.tag.slice(0, -9), q = { k, not, what: c.a.ActionRequest, than: c.a.Inequality, x: +(c.a[NUMBER[k] || k] ?? 0) }; if (or && out.all.length) out.all.at(-1).push(q); else out.all.push([q]); not = or = false; } } };
  walk(e ? [e] : []); return out;
}
/** The actions of an .ACT file: path -> action. */
export function readActs(text, out = new Map()) {
  const num = (e, k, d = 0) => e.a[k] === undefined ? d : +e.a[k], node = (e, path) => {
    const n = { path: path + '\\' + e.a.Name, play: e.tag === 'ActionNodePlayable', ...rules(kid(e, 'Conditions')), clips: [], opps: [], hands: [], spawns: [], faces: [], next: null, kids: [] }; out.set(low(n.path), n);
    const tracks = l => { for (const t of l) {
      if (t.tag === 'TrackGroup' || t.tag === 'Tracks') tracks(t.kids); else if (t.tag === 'AnimationTrack' || t.tag === 'BlendTreeTrack') n.clips.push({ clip: low(t.a.Animation || t.a.BlendTreeName || ''), tree: t.tag === 'BlendTreeTrack', lead: t.a.Master === 'true', from: num(t, 'TimeBegin'), to: num(t, 'TimeEnd', -1), start: num(t, 'StartTime'), in: num(t, 'BlendInTime'), out: num(t, 'BlendOutTime'), how: t.a.PlayMode, add: t.a.BlendMode === 'ADD', set: /^(none)?$/i.test(t.a.WeightSet || '') ? null : low(t.a.WeightSet) });
      else if (t.tag === 'OpportunityTrack') n.opps.push({ to: low(t.a.Node), from: num(t, 'TimeBegin'), till: num(t, 'TimeEnd', -1), first: num(t, 'Priority'), ...rules(kid(t, 'Conditions')) });
      else if (t.tag === 'FacialAnimTrack') n.faces.push({ at: num(t, 'TimeBegin'), name: low(t.a.FacialName), loop: t.a.PlayMode === 'CYCLIC' });
      else if (t.tag === 'SequenceTrack') n.next = low(t.a.Node); else if (t.tag === 'SpawnTrack') n.spawns.push({ at: num(t, 'TimeBegin'), node: low(t.a.Node), lead: t.a.Master === 'true' });
      else if (/^Target(At|De)tachTrack$/.test(t.tag) && / Hand$/.test(t.a.AttachJoint)) n.hands.push({ at: num(t, 'TimeBegin'), hand: / L /.test(t.a.AttachJoint) ? 0 : 1, on: t.tag === 'TargetAttachTrack' }); } };
    tracks(e.kids.filter(k => k.tag === 'Tracks')); n.opps.sort((a, b) => b.first - a.first); n.hands.sort((a, b) => a.at - b.at); for (const k of kid(e, 'Children')?.kids || []) n.kids.push(node(k, n.path)); return n; };
  for (const e of xml(text).kids) if (e.a.Name) node(e, '\\Global'); return out;
}
/** The game's face script: name -> { L, R, M: what each eye and the mouth do, [from, expression], till: when the last of it starts }. What is said counts as the mouth. */
export function readFaces(text) {
  const out = new Map(); for (const m of text.matchAll(/<DialogTrack2 Name="([^"]*)"([\s\S]*?)<\/DialogTrack2>/g)) {
    const f = { L: [], R: [], M: [], till: 0 }; for (const t of m[2].matchAll(/<(MouthTrack|PhonemeTrack|EyeLeftTrack|EyeRightTrack)\s([^>]*)>/g)) { const at = +(/TimeBegin="([^"]*)"/.exec(t[2])?.[1] || 0), name = /Name="([^"]*)"/.exec(t[2])?.[1]; if (name) { f[t[1][0] === 'E' ? t[1][3] : 'M'].push([at, name]); f.till = max(f.till, at); } }
    for (const k of 'LRM') f[k].sort((a, b) => a[0] - b[0]); out.set(low(m[1]), f);
  }
  return out;
}
/** Clips that go over into one another with the steering wheel: name -> [{ at: angle, clip }]. */
export function readBlends(text) { const out = new Map(), walk = e => { if (e.tag === 'BlendDirectionNode') out.set(low(e.a.Name), kid(e, 'Children').kids.map((k, i) => ({ at: +e.a['Weight' + i], clip: low(k.a.Name) }))); else e.kids.forEach(walk); }; walk(xml(text)); return out; }
/** Parts of a skeleton: name -> bones that belong to it. */
export function readSets(text) { const out = new Map(); for (const s of xml(text).kids[0]?.kids || []) out.set(low(s.tag), new Set(s.kids.filter(b => +b.a.id > 0).map(b => b.a.name))); return out; }

const DIR = '/game/GLOBAL/ACT/', HOME = { driver: ['\\global\\player\\kart\\master', '\\global\\playerlite\\kart\\master'], kart: ['\\global\\chassis\\steering\\idle', '\\global\\chassislite\\steering\\idle'] };
/** Everything there is to know about how racers move. get: path -> bytes. */
export async function readActing(get) {
  const text = async n => new TextDecoder().decode(await get(DIR + n)), [bank, blends, sets, ...acts] = await Promise.all([get('/game/ANIMATION/KART.BIN').then(readBank), text('KARTBLEND.BTR').then(readBlends), text('CHASSISWEIGHTSETS.XML').then(readSets), ...['ROBOTOY', 'ROBOTOYLITE', 'CHASSIS', 'CHASSISLITE'].map(n => text(n + '.ACT'))]), nodes = new Map(); acts.forEach(t => readActs(t, nodes)); return { bank, blends, sets, nodes, faces: await text('ROBOTOY.AUD').then(readFaces).catch(() => new Map()) };
}
/** What a hit looks like: which actions, by the state it leaves a racer in. */
const HITS = { driver: ['\\global\\player\\kart\\reactions\\hits\\stunstate\\', { Stunned: 'stun', CrushStunned: 'exploded', ExplodeStunned: 'exploded', SlideStunned: 'slide', OnFire: 'onfire', ElectoStunned: 'electro', SonicStunned: '\\global\\player\\kart\\reactions\\weapon\\sonic\\lvl1' }], kart: ['\\steering\\hit_reactions\\stunstate\\', { Stunned: 'stall', CrushStunned: 'exploded', ExplodeStunned: 'exploded', SlideStunned: 'slide', OnFire: 'onfire', ElectoStunned: 'electro', SonicStunned: 'sonic' }] };
const than = (a, how, b) => how === '<' ? a < b : how === '>' ? a > b : how === '<=' ? a <= b : how === '>=' ? a >= b : a === b, ease = w => w * w * (3 - 2 * w);
/** One thing that is animated by the rules: a driver or a kart. what it knows of the race comes with every step:
 *  { ask: names of what happens just now, speed, air: seconds until it lands, place, gained: places won or lost last, since: seconds since then, dir: how far the steering wheel is turned, right is positive }. */
export class Actor {
  constructor(A, kind, lite, names, rnd = Math.random) {
    this.A = A; this.kind = kind; this.hits = (kind === 'kart' ? '\\global\\chassis' + (lite ? 'lite' : '') : '') + HITS[kind][0]; this.names = names; this.n = names.length; this.rnd = rnd; this.p = new Float32Array(this.n * 7); this.s = new Float32Array(this.n * 7); this.has = new Uint8Array(this.n); for (let i = 0; i < this.n; i++) this.p[7 * i + 6] = 1;
    this.voices = []; this.turns = new Map(); this.hands = [1, 1]; this.on = [true, true]; this.main = { home: A.nodes.get(HOME[kind][lite ? 1 : 0]), node: null, kids: [] }; this.parts = Array.from({ length: 4 }, () => ({ d: null, map: null, o: 0, w: 0 })); this.mien = null; this.looks = { L: 'STANDARD', R: 'STANDARD', M: 'REST' };
  }
  holds(l) {
    const w = this.w, one = c => c.k === 'ActionRequest' ? w.ask.has(c.what) : c.k === 'VehicleSpeed' ? than(w.speed, c.than, c.x) : c.k === 'KartAirTime' ? than(w.air, c.than, c.x) : c.k === 'RacePosition' ? than(w.place, c.than, c.x) : c.k === 'LastRacePositionChange' ? than(w.gained, c.than, c.x) : c.k === 'TimeSinceChangeRacePosition' ? than(w.since, c.than, c.x) : c.k === 'WeaponShoulderCheck' ? than(0, c.than, c.x) : false;
    return l.every(a => a.some(c => one(c) !== c.not));
  }
  /** The action to play out of this one, or null: a bank gives the first that may, or draws lots among those that leave it to luck. */
  pick(n) {
    if (!n || !this.holds(n.all)) return null; if (n.play) return n; const may = []; for (const k of n.kids) { const to = this.pick(k); if (!to) continue; if (k.odds === null && !k.turn) { if (!may.length) return to; } else may.push([k, to]); } if (!may.length) return null;
    if (may[0][0].turn) { const [k, to] = may.reduce((a, b) => (this.turns.get(b[0]) || 0) < (this.turns.get(a[0]) || 0) ? b : a); this.turns.set(k, (this.turns.get(k) || 0) + 1); return to; }
    let x = this.rnd() * may.reduce((a, [k]) => a + (k.odds || 0), 0); for (const [k, to] of may) if ((x -= k.odds || 0) < 0) return to; return may.at(-1)[1];
  }
  /** A branch leaves what it plays, for n or nothing. What it added on top fades, the rest stays until something else has taken over. */
  go(b, n) {
    if (b.node) { for (const h of b.node.hands) if (h.at < 0) this.on[h.hand] = h.on; for (const f of b.node.faces) if (f.at < 0) this.wear(f); } const drop = x => { for (const v of this.voices) if (v.by === x && (v.add || v.set)) v.gone = true; x.kids.forEach(drop); x.kids = []; }; drop(b); b.node = n; b.t = 0; b.odds = null; if (!n) return;
    b.clips = n.clips.map(c => ({ c, len: this.long(c) })).filter(c => c.len > 0); b.hands = n.hands.filter(h => h.at >= 0); b.spawns = n.spawns.slice(); b.faces = n.faces.filter(f => f.at >= 0); const lead = b.clips.filter(c => c.c.lead); b.end = n.spawns.some(s => s.lead) ? Infinity : lead.length ? max(...lead.map(c => c.c.from + c.len)) : 0;
  }
  /** Starts a face. One that goes round starts again a moment after its last change. */
  wear(f) { const q = this.A.faces.get(f.name); if (q) this.mien = { q, t: 0, round: f.loop ? q.till + .5 : 0 }; }
  /** How long a clip of an action lasts, 0 if the game doesn't have it. */
  long(c) { if (c.tree) return this.A.blends.has(c.clip) ? Infinity : 0; const k = this.A.bank.get(c.clip); return !k ? 0 : c.to >= 0 ? max(.01, c.to - c.from) : c.how === 'CYCLIC' || c.how === 'HOLDLASTFRAME' ? Infinity : max(.01, k.dur - c.start); }
  run(b, dt) {
    let d = dt; for (let hop = 0; hop < 9; hop++) {
      const n = b.node; if (!n) { const to = this.pick(b.home); if (!to) return; this.go(b, to); continue; } b.t += d; d = 0;
      b.clips = b.clips.filter(({ c, len }) => { if (b.t < c.from) return true; this.voices.push({ by: b, c, clips: c.tree ? this.A.blends.get(c.clip) : null, clip: c.tree ? null : this.A.bank.get(c.clip), t: 0, len, w: 0, add: c.add, set: c.set, gone: false }); return false; });
      while (b.hands.length && b.t >= b.hands[0].at) { const h = b.hands.shift(); this.on[h.hand] = h.on; } b.faces = b.faces.filter(f => b.t < f.at || this.wear(f)); b.spawns = b.spawns.filter(s => { if (b.t < s.at) return true; b.kids.push({ home: this.A.nodes.get(s.node), node: null, kids: [] }); return false; });
      let to = null; for (const o of n.opps) { if (b.t < o.from || o.till >= 0 && b.t > o.till || !this.holds(o.all)) continue; if (o.odds !== null) { b.odds ||= new Map(); if (!b.odds.has(o)) b.odds.set(o, this.rnd() * 100 < o.odds); if (!b.odds.get(o)) continue; } if (to = this.pick(this.A.nodes.get(o.to))) break; }
      if (to) this.go(b, to); else if (b.t >= b.end) this.go(b, n.next ? this.pick(this.A.nodes.get(n.next)) : null); else break;
    }
    for (const k of b.kids.slice()) this.run(k, dt);
  }
  step(dt, w) {
    this.w = w; if (w.hit) { const to = this.pick(this.A.nodes.get(HITS[this.kind][1][w.hit][0] === '\\' ? HITS[this.kind][1][w.hit] : this.hits + HITS[this.kind][1][w.hit])); if (to) this.go(this.main, to); } const more = w.bump ? `reactions\\hits\\${w.bump[0]}\\${w.bump[1]}` : w.act ? 'actions\\' + w.act : ''; if (more && this.kind === 'driver' && !this.main.kids.some(k => !k.home && k.node)) { const n = this.pick(this.A.nodes.get('\\global\\player\\kart\\' + more)), k = { home: null, node: null, kids: [] }; if (n) { this.main.kids = this.main.kids.filter(k => k.home || k.node); this.main.kids.push(k); this.go(k, n); } }
    this.run(this.main, dt); const V = this.voices; let over = -1;
    V.forEach((v, i) => { v.t += dt; const c = v.c; if (v.add && !v.gone && v.t >= v.len) v.gone = true; v.w = v.gone ? c.out > 0 ? v.w - dt / c.out : 0 : c.in > 0 ? min(1, v.w + dt / c.in) : 1; if (!v.add && !v.set && v.w >= 1) over = i; });
    this.voices = V.filter((v, i) => (v.add || v.set ? !v.gone || v.w > 0 : i >= over)); for (let h = 0; h < 2; h++) this.hands[h] = max(0, min(1, this.hands[h] + (this.on[h] ? dt : -dt) / .15));
    const m = this.mien; if (m) { m.t += dt; if (m.round && m.t >= m.round) m.t %= m.round; for (const k in this.looks) for (const [at, name] of m.q[k]) { if (at > m.t) break; this.looks[k] = name; } }
    this.pose();
  }
  /** What a voice looks like just now goes into s: one clip, or two next to each other round the steering wheel. */
  look(v) {
    let n = 0; const P = this.parts, add = (k, t, w, round) => { const all = k.frames - 1, d = k.data; let f = all > 0 ? t / k.dur * all : 0; f = round && all > 0 ? f % all : min(f, all); const i = min(floor(f), all), j = min(i + 1, all), m = this.map(k), q = k.bones.length * 7; f -= i; for (const [o, x] of [[i, 1 - f], [j, f]]) if (x * w > 1e-4) { const p = P[n++]; p.d = d; p.map = m; p.o = o * q; p.w = x * w; } };
    if (v.clip) add(v.clip, v.c.start + min(v.t, v.len), 1, v.c.how === 'CYCLIC'); else { const C = v.clips, a = (this.w.dir % 6.2832 + 6.2832) % 6.2832; let i = C.length - 1; while (i > 0 && C[i].at > a) i--; const j = (i + 1) % C.length, e = j ? C[j].at : 6.2832, k = max(0, min(1, (a - C[i].at) / (e - C[i].at))); for (const [c, w] of [[C[i], 1 - k], [C[j], k]]) { const b = this.A.bank.get(c.clip); if (b && w > 0) add(b, v.t, w, true); } }
    const { s, has } = this; for (let b = 0; b < this.n; b++) { let o = 7 * b, x = 0, y = 0, z = 0, a = 0, e = 0, f = 0, g = 0, all = 0; for (let i = 0; i < n; i++) { const p = P[i], t = p.map[b]; if (t < 0) continue; const d = p.d, q = p.o + 7 * t; let w = p.w; all += w; x += d[q] * w; y += d[q + 1] * w; z += d[q + 2] * w; if (a * d[q + 3] + e * d[q + 4] + f * d[q + 5] + g * d[q + 6] < 0) w = -w; a += d[q + 3] * w; e += d[q + 4] * w; f += d[q + 5] * w; g += d[q + 6] * w; }
      has[b] = all > 0 ? 1 : 0; if (!has[b]) continue; const l = sqrt(a * a + e * e + f * f + g * g) || 1; s[o] = x / all; s[o + 1] = y / all; s[o + 2] = z / all; s[o + 3] = a / l; s[o + 4] = e / l; s[o + 5] = f / l; s[o + 6] = g / l; }
  }
  /** The track of every bone in a clip, -1 without one. */
  map(k) { k.map ||= new Map(); let m = k.map.get(this.n); if (!m) { m = new Int16Array(this.n).fill(-1); k.bones.forEach((b, t) => { if (b < this.n) m[b] = t; }); k.map.set(this.n, m); } return m; }
  /** Everything that plays, one over the other: whole poses first, then parts, then what is only added. */
  pose() {
    const { p, s, has, n } = this; let first = true; for (const how of [0, 1, 2]) for (const v of this.voices) {
      if ((v.add ? 2 : v.set ? 1 : 0) !== how) continue; const w = how || !first ? ease(v.w) : 1; if (w <= 0) continue; this.look(v); if (!how) first = false; const only = v.set ? this.A.sets.get(v.set) : null;
      for (let b = 0; b < n; b++) { if (!has[b] || only && !only.has(this.names[b])) continue; const o = 7 * b; let q = w;
        if (how === 2) { for (let j = 0; j < 3; j++) p[o + j] += s[o + j] * w; const g = s[o + 6] < 0 ? -1 : 1; let x = s[o + 3] * w * g, y = s[o + 4] * w * g, z = s[o + 5] * w * g, k = 1 - w + s[o + 6] * w * g; const l = sqrt(x * x + y * y + z * z + k * k) || 1; x /= l; y /= l; z /= l; k /= l; const X = p[o + 3], Y = p[o + 4], Z = p[o + 5], K = p[o + 6]; p[o + 3] = K * x + X * k + Y * z - Z * y; p[o + 4] = K * y - X * z + Y * k + Z * x; p[o + 5] = K * z + X * y - Y * x + Z * k; p[o + 6] = K * k - X * x - Y * y - Z * z; continue; }
        for (let j = 0; j < 3; j++) p[o + j] += (s[o + j] - p[o + j]) * w; if (p[o + 3] * s[o + 3] + p[o + 4] * s[o + 4] + p[o + 5] * s[o + 5] + p[o + 6] * s[o + 6] < 0) q = -w; let l = 0; for (let j = 3; j < 7; j++) { p[o + j] = p[o + j] * (1 - w) + s[o + j] * q; l += p[o + j] ** 2; } l = sqrt(l) || 1; for (let j = 3; j < 7; j++) p[o + j] /= l; } }
  }
}
const mul = (a, b) => [a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0], a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]], inv = q => [-q[0], -q[1], -q[2], q[3]], spin = (q, v) => { const x = 2 * (q[1] * v[2] - q[2] * v[1]), y = 2 * (q[2] * v[0] - q[0] * v[2]), z = 2 * (q[0] * v[1] - q[1] * v[0]); return [v[0] + q[3] * x + q[1] * z - q[2] * y, v[1] + q[3] * y + q[2] * x - q[0] * z, v[2] + q[3] * z + q[0] * y - q[1] * x]; };
const sub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]], dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2], cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]], one = q => { const l = Math.hypot(...q) || 1; return q.map(x => x / l); };
/** Where a bone is, { p, q }, through all the ones it hangs on. */
export function whole(P, parents, b) { let q = [0, 0, 0, 1], p = [0, 0, 0]; const l = []; for (let i = b; i >= 0; i = parents[i]) l.unshift(7 * i); for (const o of l) { const t = spin(q, [P[o], P[o + 1], P[o + 2]]); p = [p[0] + t[0], p[1] + t[1], p[2] + t[2]]; q = mul(q, [P[o + 3], P[o + 4], P[o + 5], P[o + 6]]); } return { p, q }; }
/** Lays a hand onto the steering wheel: the elbow bends and the arm turns until it is where it should be, w of the way. arm: upper arm, forearm, hand. */
export function hold(P, parents, arm, to, w) {
  if (w <= 0) return; const [u, f, h] = arm, U = whole(P, parents, u), F = whole(P, parents, f), H = whole(P, parents, h), T = H.p.map((x, i) => x + (to.p[i] - x) * w), a = sub(F.p, U.p), b = sub(H.p, F.p), l1 = Math.hypot(...a), l2 = Math.hypot(...b), far = max(abs(l1 - l2) + .002, min(l1 + l2 - .002, Math.hypot(...sub(T, U.p)))), at = d => Math.acos(max(-1, min(1, (l1 * l1 + l2 * l2 - d * d) / (2 * l1 * l2))));
  const n = cross(a, b), ln = Math.hypot(...n); let bend = [0, 0, 0, 1]; if (ln > 1e-6) { const g = (at(Math.hypot(...sub(H.p, U.p))) - at(far)) / 2, k = Math.sin(g) / ln; bend = [n[0] * k, n[1] * k, n[2] * k, Math.cos(g)]; }
  const c = one(a.map((x, i) => x + spin(bend, b)[i])), t = one(sub(T, U.p)), x = cross(c, t), swing = one([...x, 1 + dot(c, t)]), Uq = mul(swing, U.q), Fq = mul(swing, mul(bend, F.q)); let k = w; if (H.q.reduce((s, v, i) => s + v * to.q[i], 0) < 0) k = -w; const Hq = one(H.q.map((v, i) => v * (1 - w) + to.q[i] * k)), put = (b, q) => { one(q).forEach((v, i) => { P[7 * b + 3 + i] = v; }); };
  put(u, mul(inv(whole(P, parents, parents[u]).q), Uq)); put(f, mul(inv(Uq), Fq)); put(h, mul(inv(Fq), Hq));
}
/** A driver and its kart, both by the rules. bones: { kart, driver }, each with the names of its bones and what each hangs on; lite: the game's computer racers have a smaller set. */
export class Acting {
  constructor(A, pose, lite, rnd) { this.pose = pose; this.kart = new Actor(A, 'kart', lite, pose.kart.bones, rnd); this.driver = new Actor(A, 'driver', lite, pose.driver.bones, rnd); const D = n => pose.driver.bones.indexOf('Bip01 ' + n), K = n => pose.kart.bones.indexOf(n); this.arms = ['L', 'R'].map(s => ['UpperArm', 'Forearm', 'Hand'].map(n => D(`${s} ${n}`))); this.grip = ['Left', 'Right'].map(s => K('Marker_IK_Arm' + s)); this.sync = [K('Sync01'), pose.driver.bones.indexOf('Sync01')]; }
  step(dt, w) {
    const { kart, driver, pose } = this; kart.step(dt, w); driver.step(dt, w); const P = driver.p, up = pose.driver.parents;
    const k = whole(kart.p, pose.kart.parents, this.sync[0]), d = whole(P, up, this.sync[1]), q = mul(k.q, inv(d.q)), s = spin(q, d.p), p = spin(q, [P[0], P[1], P[2]]), r = mul(q, [P[3], P[4], P[5], P[6]]); for (let j = 0; j < 3; j++) P[j] = k.p[j] - s[j] + p[j]; for (let j = 0; j < 4; j++) P[3 + j] = r[j]; // (its own mark stays on the kart's)
    for (let h = 0; h < 2; h++) hold(P, up, this.arms[h], whole(kart.p, pose.kart.parents, this.grip[h]), ease(driver.hands[h]));
  }
}
