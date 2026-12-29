// Branches and breadcrumbs: ways that leave the lap and come back to it. A branch is a road of its own. A trail of breadcrumbs has no road,
// it tells the game that karts out there are on the right way. The game stores both as lanes from one place of the lap to another.
// A branch meets the lap with a split and a merge piece, each two lap pieces long, that belong half to the lap and half to the branch.
import * as K from './track.js';

const { hypot, abs, max, min, round, floor, sin, cos, atan2 } = Math, RAD = Math.PI / 180, STEP = K.STEP, clamp = (v, a, b) => v < a ? a : v > b ? b : v, mod = (a, b) => (a % b + b) % b;
/** Road points and pieces of a way are counted from here: 1000 for the first way's first, 2000 for the second's. */
export const WAY = 1000;
/** What the game takes: ways on a track, 20 m pieces in a branch, metres of road in all on a big map. */
export const MOST = 16, LONGEST = 125, ROAD = 7500;
export const SPLIT = 0x100, MERGE = 0x200;
/** The lap's lanes are middle, right, left, right shoulder, left shoulder; a way's come left first. */
const SWAP = [0, 2, 1, 4, 3];
/** Where a branch's five lanes start on the edge of the lap, in metres past its first lap point, and in metres before its last one where it ends. (for one on the right) */
const JOIN = [18, 8, 28, 4, 32];
const V3 = (a, b, f) => a.map((v, k) => f(v, b[k]));

/** A place on a lane s metres along, counting 20 m for each piece. */
function lane(L, T, s) {
  const n = L.length - 1, i = mod(floor(s / STEP), n), t = s / STEP - floor(s / STEP), t2 = t * t, t3 = t2 * t, a = L[i], b = L[i + 1], u = T[i], v = T[i + 1];
  return [0, 1, 2].map(k => (2 * t3 - 3 * t2 + 1) * a[k] + (t3 - 2 * t2 + t) * u[k] + (3 * t2 - 2 * t3) * b[k] + (t3 - t2) * v[k]);
}
/** Direction of a way at a point, from the ones before and after, in the game's axes. */
const course = (a, b) => { const x = b.x - a.x, y = a.z - b.z, m = hypot(x, y) || 1; return [x / m, y / m]; };
/** The five lanes at a point, in the lap's order. One that came with the track keeps its own proportions. */
function section(a, p, b, flat) {
  const [tx, ty] = course(a, b), r = p.raw; if (!r) { const w = p.w / 2, h = flat ? w + 4 : w * 1.4, c = cos(-p.b * RAD), s = sin(-p.b * RAD), off = d => [p.x + ty * c * d, -p.z - tx * c * d, p.h + s * d]; return [[p.x, -p.z, p.h], off(w), off(-w), off(h), off(-h)]; }
  const f = p.w / (r.w || 1), t = -(p.b - r.b) * RAD, c = cos(t), s = sin(t); return r.off.map(o => { const R = (o[1] * c - o[2] * s) * f, U = (o[1] * s + o[2] * c) * f, F = o[0] * f; return [p.x + tx * F + ty * R, -p.z + ty * F - tx * R, p.h + U]; });
}
const sign = w => JSON.stringify([w.a, w.b, w.pts.map(p => [p.x, p.z, p.h, p.w, p.b])]), near = (a, b) => a.every((v, k) => Math.fround(v) === Math.fround(b[k]));
export const copyWays = l => l.map(w => ({ ...w, right: w.right.slice(), pts: w.pts.map(p => ({ ...p, s: p.s && { ...p.s } })) }));

/** Gives every point of the lap a name of its own, which ways are tied to. */
export function tag(D) { const seen = new Set(); for (const p of D.pts) { if (!p.id || seen.has(p.id)) p.id = D.tagged = max(D.tagged || 0, ...(D.tagged ? [] : D.pts.map(q => q.id || 0))) + 1; seen.add(p.id); } }

/** The ways of a track file. look(pieces): the style of a part of road. Records and pieces that are none of these stay as they are. */
export function fromTrack(t, D, look) {
  tag(D); const n = D.count, rest = []; D.ways = []; const taken = new Set();
  for (const a of t.alts) {
    const kind = a.key >>> 16, N = a.nodes.length, branch = kind === 2, c = k => a.nodes[clamp(k, 0, N - 1)][0][0], ia = round(a.from / STEP), ib = round(a.to / STEP);
    if (!(branch ? N >= 7 && ia >= 0 && ia < ib && ib <= n : kind === 3 && N > 1)) { rest.push(a); continue; }
    const w = { kind: branch ? 'branch' : 'crumb', n: a.key & 0xffff, alt: a, pts: [], right: [true, true] };
    for (let k = branch ? 2 : 0; k < N - (branch ? 2 : 0); k++) {
      const at = c(k), l = SWAP.map(j => a.nodes[k][j][0]), g = p => ({ x: p[0], z: -p[1] }), [tx, ty] = course(g(c(k - 1)), g(c(k + 1))), off = l.map(q => { const d = V3(q, at, (u, v) => u - v); return [d[0] * tx + d[1] * ty, d[0] * ty - d[1] * tx, d[2]]; });
      const wide = hypot(off[1][1] - off[2][1], off[1][2] - off[2][2]), b = -atan2(off[1][2] - off[2][2], off[1][1] - off[2][1]) / RAD; w.pts.push({ x: at[0], z: -at[1], h: at[2], w: wide, b, raw: { off, w: wide, b, x: at[0], z: -at[1] } });
    }
    if (branch) {
      w.a = D.pts[ia].id; w.b = D.pts[ib % n].id; const by = new Map(); for (const q of D.paths) if (q.path === w.n) { const k = round(q.at / STEP) - 2; if (k < 0 || k > w.pts.length - 2) continue; (by.get(k) || by.set(k, []).get(k)).push(q); taken.add(q); }
      w.pts.forEach((p, k) => { p.pieces = by.get(k) || []; p.s = look(p.pieces); }); w.pts.at(-1).s = { ...w.pts.at(-2).s };
      const forks = [[ia, SPLIT], [ib - 2, MERGE]].map(([i, f]) => D.pts[mod(i, n)].pieces.find(q => q.flags & f)); w.right = [0, 1].map(e => forks[e] ? !(forks[e].flags & 1) : right(D, w, e, ia, ib)); w.ia = ia; w.ib = ib;
      w.pts.forEach((p, k) => p.key = key(w.pts, k));
    }
    w.sig = sign(w); D.ways.push(w);
  }
  D.paths = D.paths.filter(q => !taken.has(q)); D.alts = rest;
}
/** What the pieces of a part of a branch depend on. */
export const key = (P, i) => { const f = q => { const s = q.s; return [s.theme, s.style, s.bridge, s.tunnel ? 1 : 0, s.left, s.right].join(); }; return f(P[max(0, i - 1)]) + ';' + f(P[i]) + ';' + f(P[min(P.length - 1, i + 1)]); };

/** Whether a branch leaves the lap on the right (e 0), or comes in from there (e 1). */
function right(D, w, e, ia, ib) { const n = D.pts.length, at = i => D.pts[mod(i, n)], i = e ? ib - 1 : ia + 1, c = at(i), a = at(i - 1), b = at(i + 1), p = e ? w.pts.at(-1) : w.pts[0], [tx, ty] = course(a, b); return (p.x - c.x) * ty + (p.z - c.z) * tx > 0; }
/** The lap point a branch is tied to. If that one is gone, the nearest to where it was. */
function tied(D, w, k) {
  let i = D.pts.findIndex(p => p.id === w[k]); const was = w['at' + k]; if (i < 0) { let q = 1e18; D.pts.forEach((p, j) => { const e = was ? (p.x - was.x) ** 2 + (p.z - was.z) ** 2 : j; if (e < q) { q = e; i = j; } }); w[k] = D.pts[i].id; }
  w['at' + k] = { x: D.pts[i].x, z: D.pts[i].z }; return i;
}
/** A way worked out: its lanes, and samples along it like the lap's. run: makes those from lanes. */
export function build(w, j, D, g, run) {
  const n = D.pts.length, G = g.lanes, GT = g.tangents, branch = w.kind === 'branch', m = w.pts.length; let L, T, N, ends, off = 0;
  if (branch) {
    const ia = tied(D, w, 'a'), ib = tied(D, w, 'b') || n, len = n * STEP; w.ia = ia; w.ib = ib; N = m + 4; off = 1;
    const join = (r, s, d) => JOIN.map((_, l) => { const v = JOIN[r ? l : SWAP[l]]; return lane(G[r ? 1 : 2], GT[r ? 1 : 2], mod(s + d * v, len)); }), all = () => [join(w.right[0], ia * STEP, 1), join(w.right[1], ib * STEP, -1)];
    ends = all(); const now = JSON.stringify([ends, G.map(l => [l[ia], l[ib]])]); w.was ??= now; w.keep = !!w.alt && w.was === now && w.sig === sign(w);
    if (!w.keep) {
      const r = [0, 1].map(e => right(D, w, e, ia, ib)); if (r[0] !== w.right[0] || r[1] !== w.right[1]) { w.right = r; ends = all(); } const P = w.pts, one = e => ({ x: ends[e][0][0], z: -ends[e][0][1] });
      const mid = P.map((p, k) => section(k ? P[k - 1] : one(0), p, k < m - 1 ? P[k + 1] : one(1))); L = [0, 1, 2, 3, 4].map(l => [G[l][ia], ends[0][l], ...mid.map(q => q[l]), ends[1][l], G[l][ib]]); T = L.map((l, q) => l.map((_, k) => k === 0 ? GT[q][ia].map(v => v * .01) : k === N - 1 ? GT[q][ib].map(v => v * .01) : k === 1 ? V3(l[2], l[1], (u, v) => u - v) : k === N - 2 ? V3(l[k], l[k - 1], (u, v) => u - v) : V3(l[k + 1], l[k - 1], (u, v) => (u - v) / 2))); // (straight on from the edge of the lap)
    }
  } else {
    N = m; const P = w.pts, near = p => { let b = null, q = 1e18; for (const s of g.S) { const e = (s.x - p.x) ** 2 + (s.z - p.z) ** 2; if (e < q) { q = e; b = s; } } return [b, Math.sqrt(q)]; }; ends = [near(P[0]), near(P[m - 1])]; const now = JSON.stringify(ends.map(([s]) => [s.x, s.z, s.h])); w.was ??= now; w.keep = !!w.alt && w.was === now && w.sig === sign(w);
    if (!w.keep) { ends.forEach(([s, d], e) => { const p = P[e ? m - 1 : 0]; if (d > s.w / 2 + 15 || p.raw && p.x === p.raw.x && p.z === p.raw.z) return; /* (an end that came with the track stays) */ p.h = s.h + .1; if (d > 1.5) { p.x = s.x; p.z = s.z; } }); const e = (a, b) => ({ x: 2 * a.x - b.x, z: 2 * a.z - b.z }), mid = P.map((p, k) => section(k ? P[k - 1] : e(P[0], P[1]), p, k < m - 1 ? P[k + 1] : e(P[m - 1], P[m - 2]), true)); L = [0, 1, 2, 3, 4].map(l => mid.map(q => q[l])); T = L.map(l => l.map((v, k) => k === 0 ? V3(l[1], v, (a, b) => a - b) : k === m - 1 ? V3(v, l[k - 1], (a, b) => a - b) : V3(l[k + 1], l[k - 1], (a, b) => (a - b) / 2))); }
    w.from = (ends[0][0].seg + ends[0][0].t) * STEP; w.to = (ends[1][0].seg + ends[1][0].t) * STEP; w.why = ends.some(([s, d]) => d > s.w / 2 + 15) ? 'It has to start and end on the road.' : !w.keep && w.from >= w.to ? 'It ends before it starts. Turn it round, or keep it on one side of the start line.' : '';
  }
  if (w.keep) { L = SWAP.map(l => w.alt.nodes.map(q => q[l][0])); T = SWAP.map(l => w.alt.nodes.map(q => q[l][1])); }
  const cut = l => off ? l.slice(1, N - 1) : l, y = run(L.map(cut), T.map(cut), N - 1 - 2 * off, false); for (const s of y.S) s.pt = clamp(s.seg - off, 0, max(0, m - 2));
  return Object.assign(y, { w, j, branch, N, off, mid: w.pts.map((_, k) => y.S[y.pi[k + off]]), all: { lanes: L, tangents: T }, ps: w.pts.map((_, k) => y.S[y.pi[k + off]]?.s ?? y.L), d: { pts: w.pts, closed: false, size: D.size } });
}
/** Sees whether the branches work where they are, once all of them are worked out. */
export function judge(D, g) { for (const y of g.ways) if (y.branch) y.w.why = fault(D, y.w, y.w.ia, y.w.ib, D.pts.length); }
/** What keeps a branch from working in the game, in words, or ''. */
function fault(D, w, ia, ib, n) {
  if (ia >= ib) return 'It goes past the start line. A branch has to leave and come back on the same side of it.'; if (ib - ia < 4) return 'It comes back too soon: leave at least 80 m of road between the two ends.'; if (ia < 2 || ib > n - 2) return 'It is too close to the start line. Leave 40 m on both sides of it.';
  if (w.pts.length > LONGEST) return `It is too long: the game takes ${LONGEST * STEP} m.`; if ([ia, ia + 1, ib - 2, ib - 1].some(i => D.pts[mod(i, n)].s.bridge)) return 'It leaves or meets the road on a bridge or in a tunnel. The game has no pieces for that.';
  const mine = spots(w, ia, ib); for (const o of D.ways) if (o !== w && o.kind === 'branch' && o.ia !== undefined && spots(o, o.ia, o.ib).some(s => mine.includes(s))) return 'It leaves or meets the road where another branch does.'; return '';
}
const spots = (w, ia, ib) => [ia, ia + 1].map(i => i + (w.right[0] ? 'r' : 'l')).concat([ib - 2, ib - 1].map(i => i + (w.right[1] ? 'r' : 'l')));

/** The parts of the lap that make room for a branch: lap piece -> [{ way, merge, first, right, style }]. */
export function zones(D) {
  const z = new Map(), n = D.pts.length; for (const w of D.ways || []) if (w.kind === 'branch' && w.ia !== undefined && w.ia < w.ib) for (const [i, merge, first] of [[w.ia, false, true], [w.ia + 1, false, false], [w.ib - 2, true, true], [w.ib - 1, true, false]]) { const k = mod(i, n); (z.get(k) || z.set(k, []).get(k)).push({ w, merge, first, right: w.right[merge ? 1 : 0], style: w.pts[merge ? w.pts.length - 2 : 0].s.style }); }
  return z;
}
export const zoneKey = l => l ? ';' + l.map(z => (z.merge ? 'm' : 's') + (z.first ? 1 : 0) + (z.right ? 'r' : 'l') + z.style).sort().join() : '';
/** The pieces of a part of the lap with room for the branches there: no edge or fence on their side, and the split or merge piece. */
export function fork(P, list, l, s, i, warn = () => { }) {
  for (const z of l || []) {
    list = list.filter(q => !(/OUTER|INNER|WALLRIDE/.test(P.byId.get(q.part)?.types.join()) && !!(q.flags & 1) === z.right)); if (!z.first) continue; const k = z.merge ? 'MERGE' : 'SPLIT';
    const p = P.find(s.theme, k, z.style, z.style === s.style ? 0 : s.style)[0] || P.find(s.theme, k, z.style)[0] || P.find(s.theme, k, s.style)[0] || P.find(s.theme, k, 1)[0]; if (p) list = [...list, { flags: 0x40000 | (z.merge ? MERGE : SPLIT) | (z.right ? 0 : 1), part: p.id, at: i * STEP, path: 0 }]; else warn('No split piece for theme ' + s.theme);
  }
  return list;
}
/** The way a split or merge piece on lap piece i belongs to. */
export const forkWay = (g, q, i) => { const merge = !!(q.flags & MERGE), r = !(q.flags & 1); return (g.ways || []).find(y => y.branch && (merge ? y.w.ib - 2 : y.w.ia) === i && y.w.right[merge ? 1 : 0] === r); };

// ---- making them ----
export const free = (D, kind) => { let n = 1; while (D.ways.some(w => w.kind === kind && w.n === n)) n++; return n; };
/** The same way driven from its end to its start: a branch when the lap is turned round, a trail when it was drawn the wrong way. */
export function turned(w) {
  const P = w.pts.slice().reverse(), m = P.length, q = { ...w, a: w.b, b: w.a, ata: w.atb, atb: w.ata, right: [!w.right[1], !w.right[0]], alt: null, was: undefined, sig: '' };
  q.pts = P.map((p, k) => { const s = w.pts[clamp(m - 2 - k, 0, m - 1)].s; return { x: p.x, z: p.z, h: p.h, w: p.w, b: -p.b, s: s && { ...s, left: s.right, right: s.left } }; }); return q;
}

// ---- back to a track file ----
/** The records of all ways. lap: the lap is as it was in the file. name: what new ones are called after. */
export function toAlts(D, g, t, lap, name) {
  const all = g.ways.map(y => record(y, D, t, lap, name)), same = all.length + D.alts.length === t.alts.length && all.every(a => t.alts.includes(a)); return same ? t.alts : [...all.filter((_, i) => g.ways[i].branch), ...all.filter((_, i) => !g.ways[i].branch), ...D.alts];
}
function record({ w, branch, N, all: { lanes: L, tangents: T } }, D, t, lap, name) {
  const key = (branch ? 0x20000 : 0x30000) | w.n, len = D.pts.length * STEP, old = w.alt; let from = w.ia * STEP, to = w.ib * STEP; if (!branch) { from = w.from; to = min(len, w.to + 10); if (w.keep && lap) { from = old.from; to = old.to; } }
  if (w.keep && old.key === key && old.from === from && old.to === to) return old; const zero = [[0, 0, 0], [0, 0, 0]], first = t.alts[0] || K.makeAlt(name);
  return { raw: first.raw, name: first.name, uid: first.uid, key, from, to, changed: true, nodes: Array.from({ length: N }, (_, k) => [...SWAP.map(l => [L[l][k], T[l][k]]), zero, zero, zero]) };
}

// ---- the shape of a split or merge piece ----
/**
 * Bends a split or merge piece, 40 m long, as the game does: each of its corners belongs either to the lap or to the branch.
 * lap, way: { lanes, tangents }, i: the lap piece it starts on. ref: the places that decide where a corner belongs, if not pos itself.
 */
export function bendFork(bend, pos, lap, i, way, merge, out = new Float32Array(pos.length), mirror = false, ref = pos) {
  const n = pos.length, A = [new Float32Array(n), new Float32Array(n)], N = way.lanes[0].length, B = new Map(), at = new Uint8Array(n / 3), get = s => B.get(s) || B.set(s, new Float32Array(n)).get(s);
  for (let k = 0; k < n; k += 3) {
    const rx = ref[k], ry = max(0, ref[k + 1]), x = pos[k], y = max(0, pos[k + 1]), z = pos[k + 2], mine = rx > 15.25 || rx > 10.35 && !(merge ? ry - 17.5 <= -rx || ry - 48 >= -rx : ry + 7.5 <= rx || ry - 22.5 >= rx);
    if (!mine) { const s = y >= 20 ? 1 : 0; A[s].set([x, y - 20 * s, z], k); at[k / 3] = s; continue; }
    let X, Y; if (merge) { X = x - 32 + y; const f = X + 22; Y = (f > 0 ? 20 * y / f : y) + (N - 3) * 20; } else { X = x - y + 8; const f = 18 - X; Y = f < 40 ? 20 + 20 * (y - f) / (40 - f) : y; }
    const s = clamp(floor(Y / 20), 0, N - 2); get(s).set([X, Y - 20 * s, z], k); at[k / 3] = 2 + s;
  }
  const L = lap.lanes, segs = L[0].length - 1, R = new Map(); for (const s of [0, 1]) if (at.includes(s)) R.set(s, bend(A[s], L, lap.tangents, mod(i + s, segs), undefined, mirror)); for (const [s, p] of B) R.set(2 + s, bend(p, way.lanes, way.tangents, s, undefined, mirror));
  for (let k = 0; k < n; k += 3) { const q = R.get(at[k / 3]); out[k] = q[k]; out[k + 1] = q[k + 1]; out[k + 2] = q[k + 2]; } return out;
}
