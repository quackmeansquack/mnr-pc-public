// The open track as the editor sees it, and back. x and z lie flat, y is up (the game's x, -y and z), turns are in degrees.
import * as K from './track.js';
import { layPieces, layLanes, Pieces } from './road.js';
import { Ground, Brushes, Cuts, bend } from './ground.js';
import { hashU, view } from './pack.js';
import * as W from './ways.js';

export const RAD = Math.PI / 180, STEP = K.STEP;
const { hypot, abs, max, min, round, sin, cos, atan2, PI } = Math, clamp = (v, a, b) => v < a ? a : v > b ? b : v, mod = (a, b) => (a % b + b) % b;
const smooth = t => { t = clamp(t, 0, 1); return t * t * (3 - 2 * t); };
export const SURFACE = { road: 1, look: 1, left: 'H', right: 'H', bridge: 0, tunnel: false };

// ---- from a track file ----
export function fromTrack(t, pieces, info = {}) {
  const D = { name: info.name || t.road.name || 'Track', about: info.about || '', tags: info.tags || [], id: info.id || 0, size: K.isBig(t) ? 2048 : 1024, closed: true, pts: [], pic: null };
  D.world = { ...t.world }; D.theme = t.road.theme; D.themes = t.world.themes.slice();
  const L = t.road.lanes, n = L[0].length - 1;
  for (let i = 0; i < n; i++) {
    const c = L[0][i], a = L[0][mod(i - 1, n)], b = L[0][(i + 1) % n], dx = b[0] - a[0], dy = b[1] - a[1], m = hypot(dx, dy) || 1, tx = dx / m, ty = dy / m;
    const off = L.map(l => { const q = [l[i][0] - c[0], l[i][1] - c[1], l[i][2] - c[2]]; return [q[0] * tx + q[1] * ty, q[0] * ty - q[1] * tx, q[2]]; });
    const w = hypot(off[1][1] - off[2][1], off[1][2] - off[2][2]), bank = -atan2(off[1][2] - off[2][2], off[1][1] - off[2][1]) / RAD;
    D.pts.push({ x: c[0], z: -c[1], h: c[2], w, b: bank, raw: { off, w, b: bank, at: c, lanes: L.map(l => l[i]) } });
  }
  const by = new Map(); for (const q of t.road.pieces) { const i = round(q.at / STEP); if (q.path || i >= n) continue; (by.get(i) || by.set(i, []).get(i)).push(q); }
  const look = l => {
    const s = { theme: D.theme, style: 1, bridge: 0, tunnel: false, left: 'H', right: 'H' }, own = l.some(q => pieces.byId.get(q.part)?.theme === D.theme);
    for (const q of l) { const p = pieces.byId.get(q.part); if (!p || q.flags & (W.SPLIT | W.MERGE) || own && strange(p.theme, D.theme)) continue; const ty = p.types.join(); s.theme = p.theme;
      if (/TUNNEL/.test(ty)) { s.tunnel = true; s.bridge = p.style; } else if (/BRIDGE/.test(ty)) s.bridge = p.style; else if (/OUTER|INNER|WALLRIDE/.test(ty)) s[q.flags & 1 ? 'right' : 'left'] = p.fence || 'H'; else s.style = p.style; }
    return s;
  };
  for (let i = 0; i < n; i++) { const l = by.get(i) || []; D.pts[i].s = look(l); D.pts[i].pieces = l; }
  D.paths = t.road.pieces.filter(q => q.path || round(q.at / STEP) >= n); D.count = n; W.fromTrack(t, D, look);
  const z = W.zones(D); for (const [i, l] of z) for (const f of l) { const k = f.right ? 'right' : 'left'; D.pts[i].s[k] = D.pts[f.merge ? f.w.ib % n : mod(f.w.ia - 1, n)].s[k]; } // (no fence there: it goes on where the branch is taken away)
  for (let i = 0; i < n; i++) D.pts[i].key = segKey(D.pts, i) + W.zoneKey(z.get(i));
  D.stored = t.strokes; const order = new Map(t.strokeList.map((u, i) => [u, i])); D.strokes = t.strokes.slice().sort((a, b) => (order.get(a.uid) ?? 1e9) - (order.get(b.uid) ?? 1e9));
  D.props = t.props.map(p => ({ r: p, uid: p.uid, type: p.type, x: p.pos[0], y: p.pos[2], z: -p.pos[1], rot: p.turn / RAD, tx: p.tilt[0] / RAD, tz: p.tilt[1] / RAD, s: p.size, flags: p.flags, snap: p.snap, values: p.values, links: p.links, owner: p.owner, on: '' }));
  D.t = t; takeGate(D); return D;
}
/** Road of another main theme than the track's: the game leaves it out, and karts drive on the bare ground. */
const strange = (t, theme) => t > 0 && t < 8 && t !== theme;
/** Puts the whole road into the track's theme, keeping the styles, bridges and fences that theme has. Where there is road of both, the part the game leaves out goes. Returns how many parts changed. */
export function ownRoad(D, P) {
  const T = D.theme, odd = q => strange(P.byId.get(q.part)?.theme, T), both = D.pts.filter(p => p.pieces?.some(odd) && !p.pieces.every(odd)), has = (k, st) => P.find(T, k, st).length > 0; let n = 0;
  for (const p of [...D.pts, ...D.ways.flatMap(w => w.pts.filter(p => p.s))]) if (strange(p.s.theme, T)) { const s = p.s, k = s.tunnel ? 'TUNNEL' : 'BRIDGE', bridge = !s.bridge || has(k, s.bridge) ? s.bridge : [6, 5, 7, 8, 9, 1, 2, 3, 4].find(x => has(k, x)) || 0; p.s = { ...s, theme: T, style: has('ROAD', s.style) ? s.style : 1, bridge, tunnel: !!bridge && s.tunnel }; n++; }
  if (both.length > D.pts.length / 2) { for (const p of both) p.pieces = p.pieces.filter(q => !odd(q)); D.paths = D.paths.filter(q => !odd(q)); D.fewer = true; n += both.length; } // (a few such pieces are in some of the game's own tracks and stay)
  return n;
}
const segKey = (P, i) => { const n = P.length, f = q => { const s = q.s; return [s.theme, s.style, s.bridge, s.tunnel ? 1 : 0, s.left, s.right].join(); }; return f(P[mod(i - 1, n)]) + ';' + f(P[i]) + ';' + f(P[(i + 1) % n]) + (i ? '' : ';start'); };

export function newDoc(name, theme, size) {
  const t = K.blankTrack(name, theme, size / 2);
  return { name, about: '', tags: [], id: 0, size, closed: false, pts: [], pic: null, world: { ...t.world }, theme, themes: [theme], paths: [], alts: [], ways: [], count: 0, strokes: [], stored: [], props: [], t };
}
export const newSeg = D => ({ theme: D.theme, style: 1, bridge: 0, tunnel: false, left: 'A', right: 'A' });

// ---- lanes ----
/** The game's five lanes for the road as it is now (closed, first point repeated). */
export function lanes(D) {
  const P = D.pts, n = P.length, L = [[], [], [], [], []];
  const nodes = P.map(p => ({ p: [p.x, -p.z, p.h], width: p.w, bank: -p.b * RAD })), plain = layLanes(nodes).lanes;
  for (let i = 0; i <= n; i++) {
    const k = i % n, p = P[k], r = p.raw; let same = false;
    if (r) { const q = P[mod(k - 1, n)], u = P[(k + 1) % n], ok = a => a.raw && Object.is(a.x, a.raw.at[0]) && Object.is(-a.z, a.raw.at[1] === 0 ? -a.z : a.raw.at[1]) && a.h === a.raw.at[2]; same = ok(q) && ok(p) && ok(u) && p.w === r.w && p.b === r.b && q.raw.i === r.i - 1 && u.raw.i === r.i + 1; if (n === D.count && ok(q) && ok(p) && ok(u) && p.w === r.w && p.b === r.b) same = true; }
    if (same) { for (let l = 0; l < 5; l++) L[l].push(r.lanes[l]); continue; }
    if (!r) { for (let l = 0; l < 5; l++) L[l].push(plain[l][k]); continue; }
    const a = P[mod(k - 1, n)], b = P[(k + 1) % n], dx = b.x - a.x, dy = -(b.z - a.z), m = hypot(dx, dy) || 1, tx = dx / m, ty = dy / m, f = p.w / (r.w || 1), t = -(p.b - r.b) * RAD, c = cos(t), s = sin(t);
    for (let l = 0; l < 5; l++) { const o = r.off[l], R = (o[1] * c - o[2] * s) * f, U = (o[1] * s + o[2] * c) * f, F = o[0] * f; L[l].push([p.x + tx * F + ty * R, -p.z + ty * F - tx * R, p.h + U]); }
  }
  return L;
}

// ---- worked out from the points: samples along the road, for drawing, driving and measuring ----
export function compute(D) {
  W.tag(D); const P = D.pts, n = P.length, segs = n < 2 ? 0 : D.closed ? n : n - 1; let La = null, Ta = null;
  if (n > 1) { if (D.closed) { La = lanes(D); Ta = La.map(K.tangents); } else { const e = (a, b) => ({ ...a, raw: null, x: 2 * a.x - b.x, z: 2 * a.z - b.z, h: a.h }), Q = [e(P[0], P[1]), ...P, e(P[n - 1], P[n - 2])], L = lanes({ ...D, pts: Q }), T = L.map(K.tangents); La = L.map(l => l.slice(1, n + 1)); Ta = T.map(l => l.slice(1, n + 1)); } }
  const g = run(La, Ta, segs, D.closed, n === 1 && P[0]); g.d = D; g.ways = D.closed && n > 4 ? D.ways.map((w, j) => W.build(w, j, D, g, run)) : []; W.judge(D, g); return g;
}
/** Samples along a road from its lanes: the lap, or a way beside it. */
function run(La, Ta, segs, closed, alone) {
  const S = [], pi = [], n = segs ? segs + (closed ? 0 : 1) : alone ? 1 : 0; const at = (l, i, t, d) => { const j = i + 1, a = La[l][i], b = La[l][j], u = Ta[l][i], v = Ta[l][j], t2 = t * t, t3 = t2 * t; return d ? [0, 1, 2].map(k => (6 * t2 - 6 * t) * (a[k] - b[k]) + (3 * t2 - 4 * t + 1) * u[k] + (3 * t2 - 2 * t) * v[k]) : [0, 1, 2].map(k => (2 * t3 - 3 * t2 + 1) * a[k] + (t3 - 2 * t2 + t) * u[k] + (3 * t2 - 2 * t3) * b[k] + (t3 - t2) * v[k]); };
  for (let i = 0; i < segs; i++) { const l = hypot(La[0][i + 1][0] - La[0][i][0], La[0][i + 1][1] - La[0][i][1]), m = max(2, round(l / 5)); pi[i] = S.length;
    for (let q = 0; q < m; q++) S.push(sample(i, q / m)); }
  function sample(i, t) { const c = at(0, i, t), r = at(1, i, t), l = at(2, i, t), d = at(0, i, t, 1), m = hypot(d[0], d[1]) || 1, w = hypot(r[0] - l[0], r[1] - l[1], r[2] - l[2]);
    return { seg: i, t, x: c[0], z: -c[1], h: c[2], w, b: -atan2(r[2] - l[2], hypot(r[0] - l[0], r[1] - l[1])) / RAD, tx: d[0] / m, tz: -d[1] / m, g: d[2] / m }; }
  if (n && !closed) { pi[n - 1] = S.length; S.push(n > 1 ? { ...sample(n - 2, 1), seg: n - 2 } : { seg: 0, t: 0, x: alone.x, z: alone.z, h: alone.h, w: alone.w, b: alone.b, tx: 1, tz: 0, g: 0 }); }
  const M = S.length, wrap = i => closed ? mod(i, M) : clamp(i, 0, M - 1); let L = 0;
  for (let i = 0; i < M; i++) { S[i].i = i; S[i].s = L; const b = S[wrap(i + 1)]; S[i].d = i < M - 1 || closed ? hypot(b.x - S[i].x, b.z - S[i].z) : 0; L += S[i].d; }
  let time = 0; for (let i = 0; i < M; i++) { const a = S[wrap(i - 2)], b = S[wrap(i + 2)]; let da = atan2(b.tz, b.tx) - atan2(a.tz, a.tx); da = mod(da + PI, 2 * PI) - PI; S[i].k = da / (a.d + S[wrap(i - 1)].d + S[i].d + S[wrap(i + 1)].d || 1); }
  for (let i = 0; i < M; i++) { let k = 0; for (let j = -2; j < 3; j++) k += S[wrap(i + j)].k; S[i].ks = k / 5; time += S[i].d / min(33, Math.sqrt(17 / (abs(S[i].ks) + 1e-4))); }
  /** The road's own surface: part i of the road, t of the way along it (0 to 1), off metres to the right. The same bend the road's pieces get. */
  const on = (i, t, off) => { const c = at(0, i, t), e = at(off >= 0 ? 1 : 2, i, t), f = abs(off) / (hypot(e[0] - c[0], e[1] - c[1], e[2] - c[2]) || 1); return [c[0] + (e[0] - c[0]) * f, c[2] + (e[2] - c[2]) * f, -(c[1] + (e[1] - c[1]) * f)]; };
  let box = [1e9, 1e9, -1e9, -1e9]; for (const s of S) { const r = s.w / 2 + 1; box = [min(box[0], s.x - r), min(box[1], s.z - r), max(box[2], s.x + r), max(box[3], s.z + r)]; }
  return { S, M, L, time, pi, ps: pi.map(i => S[i] ? S[i].s : 0), wrap, lanes: La, tangents: Ta, segs, on, box };
}
/** Works out one way again after its points were moved. */
export const rebuild = (D, g, j) => { g.ways[j] = W.build(D.ways[j], j, D, g, run); };
/** The branches of a track worked out, without the trails. */
export const branches = g => (g.ways || []).filter(y => y.branch);
/** The nearest road, on the lap or on a branch (way: which). */
export function nearAny(g, x, z, trails) { let b = nearRoad(g, x, z); for (const y of trails ? g.ways || [] : branches(g)) { const r = nearRoad(y, x, z); if (r && (!b || r.dist < b.dist)) b = { ...r, way: y }; } return b; }
/** What stands under a place where the ground is y high: the ground, or the road above it. open(): whether the ground is cut open there. top: roads that pass over that height don't count. */
export function onRoad(g, x, z, y, open, top = Infinity) {
  for (const q of g.ways?.length ? [g, ...branches(g)] : [g]) {
    if (q.M < 3 || q !== g && (x < q.box[0] || z < q.box[1] || x > q.box[2] || z > q.box[3])) continue; const r = nearRoad(q, x, z); if (!(r && r.dist < r.s.w / 2 + .5 && abs(r.off) <= r.s.w / 2 + .5)) continue;
    const s = (q.branch ? q.w.pts[r.s.pt] : g.d.pts[r.s.seg])?.s, h = roadY(r.s, r.off); if (h > top && h > y + 3) continue; if (s && s.tunnel && open(y)) y = h; else if (s && s.bridge && !s.tunnel ? true : h > y - 3) y = max(y, h);
  }
  return y;
}
export function nearRoad(g, x, z) { let b = null, q = 1e18; for (const s of g.S) { const e = (s.x - x) ** 2 + (s.z - z) ** 2; if (e < q) { q = e; b = s; } } if (!b) return null; return { s: b, dist: Math.sqrt(q), off: -(x - b.x) * b.tz + (z - b.z) * b.tx }; }
/** The parts of the road and its branches that are in tunnels. */
export const pipes = g => g && g.M > 2 ? [g, ...branches(g)].flatMap(q => q.S.filter(a => (q.branch ? q.w.pts[a.pt] : g.d.pts[a.seg])?.s?.tunnel)) : [];
/** The part of a tunnel a place is in: { s, off: metres to the right, h: how high the road is there }, or null. m: that much further out counts too. */
export function pipe(l, x, y, z, m = 0) {
  let b = null, q = 1e9; for (const s of l) { const dx = x - s.x, dz = z - s.z, d = hypot(dx, dz); if (d >= q || d > s.w / 2 + 12 + m) continue; const on = dx * s.tx + dz * s.tz, off = dz * s.tx - dx * s.tz, h = roadY(s, off) + s.g * on; if (abs(on) > s.d / 2 + 2 || abs(off) > s.w / 2 + .5 + m || y < h - 3 - m || y > h + 8 + m) continue; q = d; b = { s, off, h }; } return b;
}
export const roadY = (s, off) => s.h - off * Math.tan(s.b * RAD);
export function atS(g, s) { if (!g.M) return null; s = mod(s, g.L || 1); let a = 0, b = g.M - 1; while (a < b) { const m = a + b + 1 >> 1; g.S[m].s <= s ? a = m : b = m - 1; } return g.S[a]; }
export const heading = s => atan2(s.tz, -s.tx) / RAD - 90;
/** Turn of a prop along the road. back: it stands on the far side and looks the other way. Boost pads, jumps and ramps always point the way you drive, as on the game's own tracks. */
export const along = (k, s, back) => /^PROP_AI_(BoostPad(Directional)?DecalPlacer|Launcher(_Wide)?|Ramp(Thin|Wide)(Boost)?)$/.test(k?.part.name) ? heading(s) - 90 : heading(s) + (back ? 180 : 0);

// ---- pieces ----
/** One list of the game's road pieces per point. ways: the same for each branch, per part of it. */
export function pieces(D, g, P, warn) {
  const n = D.pts.length; if (n < 2) return Object.assign([], { ways: [] }); const bent = T => i => { const a = T[i], b = T[(i + 1) % T.length], c = a[0] * b[1] - a[1] * b[0]; return abs(c) > 60 ? c : 0; }, curve = bent(g.tangents[0]);
  const out = Array.from({ length: n }, () => []), over = crossings(g), z = g.ways.length ? W.zones(D) : new Map(); let laid = null; out.ways = g.ways.map(y => y.branch ? branch(y) : []);
  function branch(y) {
    const p = y.w.pts, m = p.length, own = Array.from({ length: y.N - 1 }, () => []), at = i => clamp(i - 2, 0, m - 2); let l = null; for (let i = 2; i < y.N - 3; i++) { const q = p[i - 2]; if (q.pieces && q.key === W.key(p, i - 2)) { own[i] = q.pieces; continue; }
      if (!l) { l = own.map(() => []); const x = crossings(g, y); for (const r of layPieces(P, own.map((_, k) => p[at(k)].s), bent(y.all.tangents[0]), warn, k => x(k - 1))) l[round(r.at / STEP)].push({ ...r, path: y.w.n }); } own[i] = l[i]; } return own;
  }
  for (let i = 0; i < g.segs; i++) { const p = D.pts[i]; if (p.pieces && p.key === segKey(D.pts, i) + W.zoneKey(z.get(i))) { out[i] = p.pieces; if (D.repair && p.s.bridge && p.pieces.some(q => P.byId.get(q.part)?.support) && over(i)) out[i] = p.pieces.map(q => { const a = P.byId.get(q.part), b = a && P.plain(a); return b && b !== a ? { ...q, part: b.id } : q; }); continue; }
    if (!laid) { laid = Array.from({ length: n }, () => []); for (const q of layPieces(P, D.pts.map(p => p.s), curve, warn, over)) laid[round(q.at / STEP)].push(q); } out[i] = W.fork(P, laid[i], z.get(i), p.s, i, warn); }
  return out;
}
/** The roads to lay: the lap, then the branches. Each with its lanes and its pieces per part. */
export const strips = (g, list) => [{ lanes: g.lanes, tangents: g.tangents, segs: g.segs, closed: g.d.closed, list, way: null }, ...(g.ways || []).filter(y => y.branch).map(y => ({ ...y.all, segs: y.N - 1, closed: false, list: list.ways[y.j], way: y }))];
/** How piece q on part i of a strip is bent: (pos, out, ref) => out. Null for a split or merge piece without a branch, which the game leaves out too. */
export function shape(g, s, q, i) {
  if (!s.way && q.flags & (W.SPLIT | W.MERGE)) { const y = W.forkWay(g, q, i); return y ? (pos, out, ref) => W.bendFork(bend, pos, s, i, y.all, !!(q.flags & W.MERGE), out, !!(q.flags & 1), ref) : null; }
  return (pos, out) => bend(pos, s.lanes, s.tangents, i, out, !!(q.flags & 1));
}
/** Whether a part of the road passes over another part: supports would stand on the road below. */
function crossings(g, me = g) {
  const by = new Map(), roads = [g, ...branches(g)]; return i => {
    let r = by.get(i); if (r !== undefined) return r; r = false; const from = me.pi[i], to = i + 1 < me.pi.length ? me.pi[i + 1] : me.M;
    for (let k = from; k <= to && !r; k++) { const a = me.S[me.wrap(k)]; for (const q of roads) for (const b of q.S) { const e = abs(b.seg - i); if (q === me && (min(e, me.segs - e) < 3 && (me === g && g.d.closed || e < 3)) || a.h - b.h < 3) continue; const w = (a.w + b.w) / 2 + 3, x = a.x - b.x, z = a.z - b.z; if (x * x + z * z < w * w) { r = true; break; } } }
    by.set(i, r); return r;
  };
}

// ---- the start gate ----
// It stands where the road starts and moves with it, so it is not one of the props to choose. A gate somewhere else stays a prop.
// Only the first version of this editor saved tracks without one, and it also put bridge supports on roads below: those are taken out again (repair).
const gateAt = r => { const c = r.lanes[0][0], t = r.tangents[0][0]; return [c[0], c[2], -c[1], atan2(t[1], t[0]) / RAD]; };
function takeGate(D) { D.repair = !D.props.some(p => p.type === K.GATE.id); const i = D.props.findIndex(p => p.uid === K.GATE.uid), p = D.props[i], a = D.pts[0]; if (p && a && hypot(p.x - a.x, p.y - a.h, p.z - a.z) < 1.5) { D.props.splice(i, 1); D.gate = { ...p, index: i, at: gateAt(D.t.road) }; } }
/** Brings the gate to the start of the road, or makes one. Returns it, or null while the loop is open. */
export function placeGate(D, g) {
  if (D.noGate || !D.closed || D.pts.length < 3 || !g.lanes) return null; if (!D.gate && D.props.some(p => p.type === K.GATE.id)) return null;
  const at = gateAt(g); if (!D.gate) D.gate = { ...makeProp(D, K.GATE, {}), index: 0 }; const G = D.gate;
  if (!(G.at && G.at.every((v, i) => abs(v - at[i]) < 1e-3))) { [G.x, G.y, G.z, G.rot] = at; G.tx = G.tz = 0; } G.at = at; return G;
}

// ---- ground ----
export class Land {
  constructor(D, brushes) { this.half = D.size / 2; this.br = brushes; this.cuts = new Cuts(this.half); this.g = new Ground(this.half, D.size > 1500 ? 4 : 2); this.marks = [{ n: 0, H: this.g.H.slice() }]; this.seq = []; this.base = this.g.H.slice(); this.bare = null; this.pads = []; this.key = ''; }
  /** Brings the ground up to date. Strokes that were there before are not worked out again. */
  strokes(list) {
    let k = 0; while (k < this.seq.length && k < list.length && this.seq[k] === list[k]) k++;
    if (k === this.seq.length && k === list.length) return false;
    const H = this.g.H; if (k && k === this.seq.length) H.set(this.base); else { while (this.marks.at(-1).n > k) this.marks.pop(); H.set(this.marks.at(-1).H); k = this.marks.at(-1).n; }
    for (; k < list.length; k++) { if (k - this.marks.at(-1).n >= 400 || k === list.length - 1 && k - this.marks.at(-1).n > 60) { if (this.marks.length > 14) this.marks.splice(1, 1); this.marks.push({ n: k, H: H.slice() }); } this.one(list[k]); }
    this.base.set(H); this.seq = list.slice(); return true;
  }
  one(s) { const b = this.br.get(s.brush); if (b) this.g.stroke(b, s); }
  /** A stroke that is still being drawn. */
  live(b, dab, s) { this.g.H.set(this.base); this.g.put(b, s, dab); this.base.set(this.g.H); }
  /** The ground props level under themselves. pads: [{ b, x, y, z, size, turn }] in the game's axes. Returns whether that changed. */
  level(pads) { const k = pads.map(p => [p.b.part.id, p.x.toFixed(2), p.y.toFixed(2), p.z.toFixed(2), p.size.toFixed(3), p.turn.toFixed(3)].join()).join(';'); if (k === this.key) return false; this.key = k; this.pads = pads; return true; }
  /** The road's own ground on top of the strokes: first as it is without the props, then with the places they level. */
  road(D, g, list, P) {
    const H = this.g.H; H.set(this.base); this.lay(g, list, P); if (!this.pads.length) { this.bare = null; return; }
    (this.bare ||= new Float32Array(H.length)).set(H); H.set(this.base); for (const p of this.pads) this.g.dab(p.b, p.x, p.y, p.z, p.size, p.turn); this.lay(g, list, P);
  }
  lay(g, list, P) {
    if (g.segs) for (const s of strips(g, list)) s.list.forEach((l, i) => { if (i < s.segs) for (const q of l) { const p = P.byId.get(q.part), put = p && shape(g, s, q, i); if (put) for (const b of this.br.of(p.id)) this.g.mesh(put(b.pos), b.index, b.blend, null, null, this.g.masked(b)); } });
    this.g.soften();
  }
  /** The holes tunnels make. Returns the part of their map that changed, or null. */
  holes(D, g, list, P) { const l = []; if (g.segs) for (const s of strips(g, list)) s.list.forEach((q, i) => { if (i < s.segs) for (const r of q) if (P.byId.has(r.part)) for (const mesh of this.br.cuts(r.part)) l.push({ mesh, i, s }); }); return this.cuts.set(l); }
  at(x, z) { return this.g.at(x, -z); }
  /** The height there if no prop had levelled the ground. */
  under(x, z) { const g = this.g, H = g.H; if (!this.bare) return this.at(x, z); g.H = this.bare; const y = g.at(x, -z); g.H = H; return y; }
  /** Whether the ground is cut open there. */
  open(x, z, y = this.at(x, z)) { return this.cuts.open(x, -z, y); }
}

// ---- ground above the road ----
const SPOTS = 50, spotX = c => -8.8 + 4.4 * (c % 5), spotT = c => 1 + 2 * (c / 5 | 0);
/** How high a road piece's surface lies above its lanes at those spots (NaN where it has none). Null until its model is there. */
function surface(q) {
  if (q.top || !q.src) return q.top || null; const s = q.top = new Float32Array(SPOTS).fill(NaN);
  for (const m of q.src.meshes) if (!/shadow/i.test(m.material)) for (let k = 0, p = m.pos; k < m.index.length; k += 3) {
    const a = 3 * m.index[k], b = 3 * m.index[k + 1], c = 3 * m.index[k + 2], bx = p[b] - p[a], by = p[b + 1] - p[a + 1], cx = p[c] - p[a], cy = p[c + 1] - p[a + 1], d = bx * cy - cx * by; if (abs(d) < 1e-6) continue;
    for (let i = 0; i < SPOTS; i++) { const x = spotX(i) - p[a], t = spotT(i) - p[a + 1], u = (x * cy - cx * t) / d, v = (bx * t - x * by) / d; if (u < -.001 || v < -.001 || u + v > 1.001) continue; const z = p[a + 2] + u * (p[b + 2] - p[a + 2]) + v * (p[c + 2] - p[a + 2]); if (z < 2 && !(z <= s[i])) s[i] = z; }
  }
  for (let i = 0; i < SPOTS; i++) if (s[i] < -.05) s[i] = NaN; // (where a road goes over into a dirt one it dives under the ground)
  return s;
}
/**
 * The stretches where the ground lies above the road, as it will in the game: the road is drawn a little too high here, so small ones can't be seen.
 * Returns [{ from, to: pieces, high: metres, x, y, z, s }]. Tunnels have ground above them and are left out, and so is the piece where the road ends or starts again at a gap (style 9).
 */
export function buried(g, list, P, land) {
  const out = [], at = new Float32Array(3);
  if (g.segs) for (const S of strips(g, list)) for (let i = 0; i < S.segs; i++) {
    let n = 0, high = 0, X = 0, Y = 0, Z = 0; const s = S.way ? S.way.ps[max(0, i - 2)] || 0 : g.ps[i], way = S.way;
    for (const r of S.list[i] || []) { const q = P.byId.get(r.part); if (!q || q.style === 9 || q.to === 9 || !q.types.some(t => /^(ROAD|START_?LINE|BRIDGE|BRIDGE_START|BRIDGE_END)$/.test(t))) continue; const top = surface(q), dirt = q.src?.meshes.some(m => m.material === 'paint'), least = dirt ? .8 : .15; if (!top) continue; // (a dirt road is the ground itself: only what blocks it counts)
      for (let c = 0; c < SPOTS; c++) { if (isNaN(top[c])) continue; at[0] = spotX(c); at[1] = spotT(c); at[2] = top[c]; bend(at, S.lanes, S.tangents, i, at, !!(r.flags & 1)); const y = land.g.at(at[0], at[1]), up = y - at[2]; if (up < least || up > 25 || land.cuts.open(at[0], at[1], y)) continue; n++; if (up > high) { high = up; X = at[0]; Y = y; Z = -at[1]; } } }
    if (n < 3 || high < .25) continue; const l = out.at(-1); if (l && l.way === way && i - l.to < 2) { l.to = i; if (high > l.high) Object.assign(l, { high, x: X, y: Y, z: Z, s: s + 10 }); } else out.push({ from: i, to: i, high, x: X, y: Y, z: Z, s: s + 10, way });
  }
  return out;
}

// ---- road editing ----
const mix = (a, b, t) => a + (b - a) * t;
/** Keeps the points about 20 m apart: long gaps get a point, crowded ones lose one. Returns where `keep` ended up. */
export function respace(D, g, keep = -1) {
  const P = D.pts, out = []; let k = -1; const n = P.length, segs = D.closed ? n : n - 1;
  for (let i = 0; i < n; i++) {
    const p = P[i], prev = out.at(-1); const close = prev && hypot(p.x - prev.x, p.z - prev.z) < 9 && i !== keep && i !== 0 && !(i === n - 1 && !D.closed); if (close && out.length > 2) continue;
    if (i === keep) k = out.length; out.push(p); if (i >= segs) continue;
    const q = P[(i + 1) % n], l = hypot(q.x - p.x, q.z - p.z), m = l > 34 ? round(l / 21) : 1;
    for (let j = 1; j < m; j++) { const t = j / m, a = P[D.closed ? mod(i - 1, n) : max(0, i - 1)], b = P[D.closed ? (i + 2) % n : min(n - 1, i + 2)], c = f => cr(a[f], p[f], q[f], b[f], t); out.push({ x: c('x'), z: c('z'), h: c('h'), w: mix(p.w, q.w, t), b: mix(p.b, q.b, t), s: { ...p.s } }); }
  }
  D.pts = out; return k;
}
const cr = (a, b, c, d, t) => { const u = (c - a) / 2, v = (d - b) / 2, t2 = t * t, t3 = t2 * t; return (2 * t3 - 3 * t2 + 1) * b + (t3 - 2 * t2 + t) * u + (3 * t2 - 2 * t3) * c + (t3 - t2) * v; };
/** The game's limits are circles around the middle of the map: road up to 450 m, props up to 475 m, and past 500 m a kart is put back on the road. A big map has twice that. */
export const far = (D, m) => m * D.size / 1024;
/** Pulls road points back into the circle for roads. One that was further out before (`base`) may stay there, but not go further. */
export function within(D, base) {
  const R = far(D, 450); D.pts.forEach((p, i) => { const b = base && base[i], m = b ? max(R, hypot(b.x, b.z)) : R, d = hypot(p.x, p.z); if (d > m) { p.x *= m / d; p.z *= m / d; } });
}
/** Moves one point and, fading out over `reach` metres of road, its neighbours. what: 'x','z','h','w' or 'b'. */
export function nudge(D, g, i, what, dv, reach, base) {
  const s0 = g.ps[i], P = D.pts; for (let j = 0; j < P.length; j++) { let e = abs(g.ps[j] - s0); if (D.closed) e = min(e, g.L - e); const f = j === i ? 1 : reach > 0 ? smooth(1 - e / (reach + .01)) : 0; const v0 = base ? base[j][what] : P[j][what]; if (!f) { if (base) P[j][what] = v0; continue; }
    const v = v0 + dv * f; P[j][what] = what === 'w' ? clamp(v, 8, 60) : what === 'b' ? clamp(v, -80, 80) : what === 'h' ? clamp(v, -48, 148) : clamp(v, -D.size / 2, D.size / 2); }
}
/** A drawn line as road points about 20 m apart. */
export function fromLine(raw, closed, step = STEP) {
  let q = resample(raw, 6, closed); for (let p = 0; p < 6; p++) q = q.map((a, j) => { if (!closed && (!j || j === q.length - 1)) return a; const u = q[mod(j - 1, q.length)], v = q[(j + 1) % q.length]; return { x: (u.x + a.x * 2 + v.x) / 4, z: (u.z + a.z * 2 + v.z) / 4 }; }); return resample(q, step, closed);
}
/** Road points about 20 m apart along a smooth curve through the places `a`; each says which place it leads to (k). */
export function curve(a, closed, step = STEP) {
  if (a.length < 2) return a.map(p => ({ x: p.x, z: p.z, k: 0 })); const n = a.length, at = i => closed ? a[mod(i, n)] : a[clamp(i, 0, n - 1)], q = [];
  for (let i = 0; i < (closed ? n : n - 1); i++) { // (centripetal Catmull-Rom: no loops or overshoot where places are close together)
    const P = [at(i - 1), at(i), at(i + 1), at(i + 2)], t = [0]; for (let j = 0; j < 3; j++) t.push(t[j] + max(.01, Math.sqrt(hypot(P[j + 1].x - P[j].x, P[j + 1].z - P[j].z)))); const d = hypot(P[2].x - P[1].x, P[2].z - P[1].z), m = max(1, round(d / 5));
    for (let s = 0; s < m; s++) { const u = t[1] + (t[2] - t[1]) * s / m, one = c => { const L = (i, j, A, B) => (A * (t[j] - u) + B * (u - t[i])) / (t[j] - t[i]), v = P.map(p => p[c]), A1 = L(0, 1, v[0], v[1]), A2 = L(1, 2, v[1], v[2]), A3 = L(2, 3, v[2], v[3]); return L(1, 2, L(0, 2, A1, A2), L(1, 3, A2, A3)); }; q.push({ x: one('x'), z: one('z'), k: (i + 1) % n }); }
  }
  if (!closed) q.push({ x: a[n - 1].x, z: a[n - 1].z, k: n - 1 }); const l = closed ? [...q, q[0]] : q, acc = [0]; for (let i = 1; i < l.length; i++) acc.push(acc[i - 1] + hypot(l[i].x - l[i - 1].x, l[i].z - l[i - 1].z)); const len = acc.at(-1), c = max(1, round(len / step)), o = []; let i = 0;
  for (let j = 0; j <= c - (closed ? 1 : 0); j++) { const s = len * j / c; while (i < l.length - 2 && acc[i + 1] < s) i++; const f = clamp((s - acc[i]) / (acc[i + 1] - acc[i] || 1), 0, 1); o.push({ x: mix(l[i].x, l[i + 1].x, f), z: mix(l[i].z, l[i + 1].z, f), k: l[i].k }); } return o;
}
function resample(r, step, closed) {
  const l = closed ? [...r, r[0]] : r, acc = [0]; for (let i = 1; i < l.length; i++) acc.push(acc[i - 1] + hypot(l[i].x - l[i - 1].x, l[i].z - l[i - 1].z)); const len = acc.at(-1), n = max(1, round(len / step)), o = []; let i = 0;
  for (let k = 0; k <= n - (closed ? 1 : 0); k++) { const s = len * k / n; while (i < l.length - 2 && acc[i + 1] < s) i++; const t = clamp((s - acc[i]) / (acc[i + 1] - acc[i] || 1), 0, 1); o.push({ x: mix(l[i].x, l[i + 1].x, t), z: mix(l[i].z, l[i + 1].z, t) }); } return o;
}

// ---- props ----
/** def.like: a prop that is copied instead, for those the list of parts doesn't have. */
export function makeProp(D, def, o) { if (def.like) return { ...copyProp(D, def.like), base: undefined, x: 0, y: 0, z: 0, rot: 0, tx: 0, tz: 0, s: 1, links: [], on: 'ground', ...o }; const id = K.ids(D.t), r = K.makeProp(def, () => { let u; do u = id(); while (D.props.some(p => p.uid === u)); return u; }); return { r, uid: r.uid, type: r.type, x: 0, y: 0, z: 0, rot: 0, tx: 0, tz: 0, s: 1, flags: r.flags, snap: r.snap, values: r.values, links: r.links, owner: r.owner, on: 'ground', ...o }; }
export function copyProp(D, p) { const r = K.copyProp(p.r, K.ids(D.t)); return { ...p, r, uid: r.uid, values: { ...p.values }, owner: r.owner, links: p.links.map(l => ({ ...l, to: l.to === p.owner ? r.owner : l.to })) }; }
export const newStroke = (D, brush, o) => ({ changed: true, ...K.strokeName(K.ids(D.t)), brush, pos: [0, 0, 0], size: 1, turn: 0, tilt: [0, 0], mode: 0, power: 0, dabs: [], ...o });

// ---- back to a track file ----
export function toTrack(D, g, P, warn, id = D.id) {
  const t = D.t, r = t.road, L = g.lanes, T = g.tangents, n = D.pts.length; if (!D.closed || n < 3) throw new Error('The loop has to be closed first.');
  const same = L[0].length === r.lanes[0].length && L.every((l, i) => l.every((p, j) => p === r.lanes[i][j] || p.every((v, k) => Math.fround(v) === Math.fround(r.lanes[i][j][k]))));
  const list = pieces(D, g, P, warn), flat = [], lay = (l, i) => l.forEach(q => flat.push(q.at === i * STEP ? q : { ...q, at: i * STEP })); list.forEach(lay); const lap = flat.length; list.ways.forEach(l => l.forEach(lay)); const more = flat.slice(lap), before = new Set(r.pieces);
  const old = r.pieces.filter(q => !q.path && round(q.at / STEP) < D.count), samePieces = (old.length === lap && old.every((q, i) => q === flat[i] || q.part === flat[i].part && q.at === flat[i].at && q.flags === flat[i].flags) || (!D.fewer && n === D.count && list.every((l, i) => l === D.pts[i].pieces))) && more.every(q => before.has(q)) && old.length + more.length + D.paths.length === r.pieces.length;
  let road = r; if (!same || !samePieces || D.theme !== r.theme) road = { ...r, theme: D.theme, lanes: L, tangents: T, pieces: samePieces ? r.pieces : [...flat, ...D.paths], changed: true };
  const gate = placeGate(D, g) || D.gate, all = D.props.slice(); if (gate) all.splice(min(gate.index, all.length), 0, gate);
  const props = all.map(p => { const f = (now, was) => abs(now - was) < 1e-4 ? was : now, q = p.r; Object.assign(q, { pos: [f(p.x, q.pos[0]), f(-p.z, q.pos[1]), f(p.y, q.pos[2])], size: f(p.s, q.size), turn: f(p.rot * RAD, q.turn), tilt: [f(p.tx * RAD, q.tilt[0]), f(p.tz * RAD, q.tilt[1])], flags: p.flags, snap: p.snap, values: { ...p.values }, links: p.links.map(l => ({ ...l })) }); return q; });
  const world = { ...D.world, themes: D.themes.slice(), raw: t.world.raw, min: D.size > 1500 === abs(t.world.min[0]) > 600 ? t.world.min : [-D.size / 2, -D.size / 2, t.world.min[2]] };
  const now = new Set(D.strokes), was = new Set(D.stored); // stored in the file's own order, new ones last
  const name = (id >>> 0).toString(16).padStart(8, '0') + '_' + (D.name.toUpperCase().replace(/[^A-Z0-9]/g, '').slice(0, 20) || 'TRACK');
  return { ...t, road, alts: W.toAlts(D, g, t, same, name), props, strokes: [...D.stored.filter(s => now.has(s)), ...D.strokes.filter(s => !was.has(s))], world };
}
export { Pieces, Brushes, clamp, mod, smooth, mix, hashU, W };
