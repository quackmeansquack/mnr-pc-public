// A hub's design, opened for the page and made into the game's files. The design holds only what the player did:
//   { v, name, author, about, items: [shapes of build.js and tours], props: [...] }
// props: a number is a prop of the game's own ModSpot, as it stands there; [number, { what changed }] one that was changed; { n, at, ... } a new one.
// A tour { t: 'tour', line: [[x, y, half the lane]] } is a way for the computer's karts: from the front gate over the bridge, along the line, and back.
import * as M from '../doc.js';
import * as K from '../track.js';
import { hashU } from '../pack.js';
import { build, TOP, FLOOR } from './build.js';
import { back } from './back.js';
import { fringe } from './edge.js';
import { oldGround } from './old.js';
import { needed, problem } from './needs.js';
import { chop } from './solid.js';
import { kindOf, adopt } from './known.js';
import { packHub, FILES, themePack } from './pack.js';
import { look } from './build.js';

export const VERSION = 1, TRACK = 0x14a, THEMES = [3, 99];           // (the track can list one theme beside the ModSpot's; the seaside props need 3)
export const MAX = { props: 3000, dabs: 15000, tours: 3, nodes: 150, pictures: 8 };
const { abs, min, max, hypot, round, floor, sqrt, atan2 } = Math, RAD = M.RAD;
const BOARD = 'T7_PROPT7_AdBillboard02';                                // the one prop of theme 7: its model goes into the ModSpot's own pack
/** the props a hub can have: what the track lists, the ModSpot's own, what every track has, and the billboard */
export const allowed = k => !!k && (k.theme === 0 || THEMES.includes(k.theme) || k.part.name === BOARD);
const baked = k => k?.part.name === BOARD;

// ---- design <-> the page's track ----
const r3 = v => +v.toFixed(3), same = (a, b, e = 6e-4) => abs(a - b) < e, plain = v => JSON.stringify(Object.entries(v || {}).sort());
/** The design's props as the page's track has them. t: the game's own ModSpot, freshly read */
export function openHub(t, game, d) {
  const D = M.fromTrack(t, game.pieces, { name: d?.name || 'My ModSpot', about: d?.about || '', id: TRACK }); D.gate = null; D.noGate = true; D.hub = (d?.items || []).map(s => ({ ...s })); D.author = d?.author || '';
  const base = D.props.slice(); base.forEach((p, i) => { p.base = i; }); const gate = p => p.type === K.GATE.id;   const list = [], links = []; D.props = base;
  for (const e of d.props) {
    if (e === null) { list.push(null); continue; } const i = typeof e === 'number' ? e : Array.isArray(e) ? e[0] : -1, o = Array.isArray(e) ? e[1] : typeof e === 'number' ? null : e; let p;
    if (i >= 0) { p = base[i]; if (!p || gate(p) || list.includes(p)) { list.push(null); continue; } } else { const k = kindOf(game, o.n); if (!allowed(k) || needed(k.id)) { list.push(null); continue; } p = M.makeProp(D, game.def(k), {}); D.props = [...D.props, p]; }
    if (o) { if (o.at) [p.x, p.z, p.y] = [o.at[0], -o.at[1], o.at[2]]; if (o.r !== undefined) p.rot = o.r; if (o.tilt) [p.tx, p.tz] = o.tilt; if (o.s !== undefined) p.s = o.s; if (o.f !== undefined) p.flags = o.f >>> 0; if (o.q !== undefined) p.snap = o.q; if (o.v) p.values = { ...p.values, ...o.v }; if (o.l) links.push([p, o.l]); }
    list.push(p);
  }
  for (const [p, l] of links) p.links = l.filter(([i]) => list[i]).map(([i, when, then]) => ({ to: list[i].owner, when, then })); D.props = list.filter(Boolean); return D;
}
/** The page's track as a design. base: the game's own ModSpot (its props, as M.fromTrack gives them) */
export function toDesign(D, game, base) {
  const order = [...D.props], at = new Map(order.map((p, i) => [p.owner, i])), out = []; const ties = p => p.links.filter(l => at.has(l.to)).map(l => [at.get(l.to), l.when, l.then]);
  for (const p of order) {
    const b = p.base !== undefined && base[p.base]?.uid === p.uid ? base[p.base] : null, o = {}, k = b ? null : game.kind(p.type), def = b || { x: NaN, y: 0, z: 0, rot: 0, tx: 0, tz: 0, s: 1 }; if (!b) o.n = k ? k.part.name : p.type;
    if (!(same(p.x, def.x) && same(p.y, def.y) && same(p.z, def.z))) o.at = [r3(p.x), r3(-p.z), r3(p.y)]; if (!same(p.rot, def.rot)) o.r = r3(p.rot); if (!same(p.tx, def.tx) || !same(p.tz, def.tz)) o.tilt = [r3(p.tx), r3(p.tz)]; if (!same(p.s, def.s)) o.s = r3(p.s);
    const r = b || (k ? M.makeProp(D, game.def(k), {}) : p); if (p.flags >>> 0 !== r.flags >>> 0) o.f = p.flags >>> 0; if (p.snap !== r.snap) o.q = p.snap; if (plain(p.values) !== plain(r.values)) { o.v = {}; for (const [n, v] of Object.entries(p.values)) if (JSON.stringify(v) !== JSON.stringify(r.values?.[n])) o.v[n] = v; }
    const l = ties(p); if (b ? JSON.stringify(p.links.map(q => [q.to, q.when, q.then])) !== JSON.stringify(b.links.map(q => [q.to, q.when, q.then])) || l.length !== p.links.length : l.length) o.l = l;
    out.push(!b ? o : Object.keys(o).length ? [p.base, o] : p.base);
  }
  return { v: VERSION, name: D.name, author: D.author || '', about: D.about || '', items: D.hub, props: out };
}
/** the names and places build.js wants of the props */
export const placed = (D, game) => D.props.map(p => ({ name: game.kind(p.type)?.part.name || '', x: p.x, y: -p.z, z: p.y, rot: p.rot, s: p.s })).filter(p => /BoostPad/i.test(p.name) || /^(PROP_)?MS_RAMP$/i.test(p.name));

// ---- tours ----
// the way from the front gate over the bridge, and back: [x, y, z, half the lane]. All tours share it.
const OUT = [[-21.88, -14.21, 5.356, .7], [-20.49, -37.93, 4.44, .9], [-20.36, -53.93, 4.44, .9], [-20.1, -69.92, 4.44, 1.85], [-20.1, -85.92, 4.44, 1.75], [-20.1, -101.92, 4.44, 1.75], [-20.1, -117.92, 4.44, 1.75], [-20.1, -133.92, 4.44, 1.9]], HOME = [[-16.2, -129.9, 4.44, 1.9], [-16, -113.9, 4.44, 1.75], [-16, -97.9, 4.44, 1.75], [-16, -81.9, 4.44, 1.75], [-16, -65.9, 4.44, 1.85], [-16, -49.9, 4.44, .9], [-15, -34, 4.44, .7], [-13, -14, 5.356, .7]];
const FROM = [225, 231, 238], TO = [230, 230, 700 / 3], HALF = 1.6, NODE = 16, WIDEST = 24;
/** the line there is always room for, in metres */
export const FARTHEST = floor((MAX.nodes - OUT.length - HOME.length) * NODE / 100) * 100;
/** The points a tour's karts drive through, [x, y, z, half the lane]. top(x, y): what they stand on */
export function course(s, top) {
  const P = s.line, n = P.length, z = (x, y) => (top(x, y) ?? FLOOR) + .11, at = (a, b, c, d, t) => [0, 1].map(k => .5 * (2 * b[k] + (c[k] - a[k]) * t + (2 * a[k] - 5 * b[k] + 4 * c[k] - d[k]) * t * t + (3 * b[k] - a[k] - 3 * c[k] + d[k]) * t ** 3)), all = [OUT.at(-1), ...P, HOME[0]]; if (!n) return [...OUT, ...HOME];
  const mid = []; for (let i = 0; i + 1 < all.length; i++) { const a = all[max(0, i - 1)], b = all[i], c = all[i + 1], d = all[min(all.length - 1, i + 2)], m = max(1, round(hypot(c[0] - b[0], c[1] - b[1]) / NODE)); for (let q = i ? 0 : 1; q < m; q++) { const [x, y] = q ? at(a, b, c, d, q / m) : b; mid.push([x, y, z(x, y), ((b[2] && i ? b[2] : HALF) * (m - q) + (c[2] && i + 2 < all.length ? c[2] : HALF) * q) / m]); } }
  /* points close together use up the game's room before the way is too long: then the ones go where it bends and climbs least */
  for (const room = MAX.nodes - OUT.length - HOME.length; mid.length > room;) { let best = -1, low = 1e9; for (let i = 0; i < mid.length; i++) { const a = mid[i - 1] || OUT.at(-1), b = mid[i + 1] || HOME[0], p = mid[i], w = hypot(b[0] - a[0], b[1] - a[1]); if (w > WIDEST || w < .01) continue; const off = abs((b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0])) / w + 4 * abs(p[2] - (a[2] + b[2]) / 2); if (off < low) { low = off; best = i; } } if (best < 0) break; mid.splice(best, 1); }
  return [...OUT, ...mid, ...HOME];
}
function record(P, i, first) {
  const n = P.length, lane = (p, k, w) => { const a = P[max(0, k - 1)], b = P[min(n - 1, k + 1)], l = hypot(b[0] - a[0], b[1] - a[1]) || 1; return [p[0] - (b[1] - a[1]) / l * w, p[1] + (b[0] - a[0]) / l * w, p[2]]; }, L = [0, 1, -1, 2, -2].map(e => P.map((p, k) => lane(p, k, abs(e) < 2 ? e * p[3] : Math.sign(e) * (p[3] + 4)))), zero = [[0, 0, 0], [0, 0, 0]];
  const T = L.map(l => l.map((v, k) => { const a = l[max(0, k - 1)], b = l[min(n - 1, k + 1)], f = k && k < n - 1 ? .5 : 1; return v.map((_, q) => (b[q] - a[q]) * f); })); return { raw: first.raw, name: first.name, uid: first.uid, key: 0x30001 + i, from: FROM[i], to: TO[i], changed: true, nodes: P.map((_, k) => [...L.map((l, q) => [l[k], T[q][k]]), zero, zero, zero]) };
}

// ---- the ground: the game has room for 15000 dabs of the brush, so the old ones that the island covers go ----
// (all heights here are those before the game's last step, which makes the whole ground a little softer)
const N = 513, S = 2, DEEP = -5.9 /* (below it is all the same: open sea) */, at = i => i * S - 512;
function ground(D, game, r) {
  const g = M.compute(D), land = new M.Land(D, game.brushes), run = l => { land.strokes(l); return land.base; }, br = hashU('Terrain_Brush_Level_Square_CHUNK');
  const was = run(D.strokes).slice(), { aim, mine } = heights(r, was), cell = v => (v + 512) / S, slim = [];
  for (const s of D.strokes) { const R = s.size * max(18, game.brushes.get(s.brush)?.reach || 0) + 3, dabs = s.dabs.filter(q => { for (let y = max(0, floor(cell(q[1] - R))); y <= min(N - 1, cell(q[1] + R)); y++) for (let x = max(0, floor(cell(q[0] - R))); x <= min(N - 1, cell(q[0] + R)); x++) if (!mine[y * N + x] && hypot(at(x) - q[0], at(y) - q[1]) <= R) return true; return false; }); if (dabs.length) slim.push(dabs.length === s.dabs.length ? s : { ...s, dabs, changed: true }); }
  const now = run(slim).slice(), todo = new Uint8Array(N * N); let off = 0; for (let k = 0; k < N * N; k++) if (mine[k]) todo[k] = aim[k] < DEEP ? (now[k] < DEEP ? 2 : 1) : abs(now[k] - aim[k]) > .05 ? 1 : 2; else off = max(off, abs(now[k] - was[k]));
  const made = paint(D, br, aim, todo); let strokes = [...slim, ...made], end = run(strokes); const wrong = k => mine[k] && aim[k] < DEEP ? end[k] > DEEP : abs(end[k] - aim[k]) > (!mine[k] ? .05 : aim[k] > -2 ? .15 : .8), spilt = []; for (let k = 0; k < N * N; k++) if (wrong(k)) spilt.push([at(k % N), at(k / N | 0), aim[k]]); // (a dab reaches the points round it)
  if (spilt.length) { const more = []; for (let i = 0; i < spilt.length; i += 250) { const l = spilt.slice(i, i + 250); more.push(M.newStroke(D, br, { size: 1.9 * S / 40, mode: 1, pos: [l[0][0], l[0][1], 0], dabs: l })); } strokes = [...strokes, ...more]; end = run(strokes); } let miss = 0, side = 0; for (let k = 0; k < N * N; k++) { const e = mine[k] && aim[k] < DEEP ? max(0, end[k] - DEEP) : abs(end[k] - aim[k]); if (mine[k]) miss = max(miss, e); else side = max(side, e); }
  return { g, strokes, dabs: strokes.reduce((n, s) => n + s.dabs.length, 0), off, miss, side };
}
/** The heights of the hub's ground: { aim: at every point of the map, mine: where they are not the old ModSpot's }. now: the old ground.
 *  Where the cleared part meets land that stays, the land runs out into the sea instead of ending in a cliff. */
export function heights(r, now) {
  const aim = now.slice(), mine = new Uint8Array(N * N); for (let j = 0, k = 0; j < N; j++) for (let i = 0; i < N; i++, k++) { const z = r.ground(at(i), at(j)); if (z !== null) { mine[k] = 1; aim[k] = z; } }
  const L = new Float32Array(N * N).fill(-1e6), a = .8 * S, b = a * sqrt(2); for (let k = 0; k < N * N; k++) if (!mine[k]) L[k] = now[k]; const go = (k, o) => { if (mine[k]) for (const [j, d] of o) if (L[k + j] - d > L[k]) L[k] = L[k + j] - d; };
  for (let p = 0; p < 2; p++) { for (let y = 1; y < N - 1; y++) for (let x = 1; x < N - 1; x++) go(y * N + x, [[-1, a], [-N, a], [-N - 1, b], [-N + 1, b]]); for (let y = N - 2; y > 0; y--) for (let x = N - 2; x > 0; x--) go(y * N + x, [[1, a], [N, a], [N + 1, b], [N - 1, b]]); }
  for (let k = 0; k < N * N; k++) if (mine[k] && aim[k] < TOP - .01 && fringe(at(k % N), at(k / N | 0)) === null) aim[k] = max(aim[k], min(L[k], TOP)); return { aim, mine };
}
/** Square dabs that set the ground to aim wherever todo is 1: big where it is even, small where it is not. They may cover what is 2, not what is 0. */
function paint(D, brush, aim, todo) {
  const groups = new Map(), q = v => round(v * 24) / 24;
  const put = (x, y, k) => {
    const x1 = min(N, x + k), y1 = min(N, y + k), cx = x + (k - 1) / 2, cy = y + (k - 1) / 2; let any = 0, out = 0, n = 0, s = 0, sx = 0, sy = 0; for (let j = y; j < y1; j++) for (let i = x; i < x1; i++) { const o = j * N + i; any += todo[o] === 1; out += !todo[o]; n++; s += aim[o]; sx += aim[o] * (i - cx); sy += aim[o] * (j - cy); } if (!any) return;
    let gx = 0, gy = 0, ok = k === 1 || !out; const z = s / n; if (ok && k > 1) { if (n === k * k) { const d = k * k * (k * k - 1) / 12; gx = q(sx / d / S); gy = q(sy / d / S); if (hypot(gx, gy) > .85) ok = false; } const lim = n === k * k && z < -3 ? .8 : z > TOP - .1 && z < TOP + 1 ? .04 : .2; for (let j = y; j < y1 && ok; j++) for (let i = x; i < x1; i++) if (abs(aim[j * N + i] - z - gx * S * (i - cx) - gy * S * (j - cy)) > lim) { ok = false; break; } }
    if (!ok) { k >>= 1; put(x, y, k); put(x + k, y, k); put(x, y + k, k); put(x + k, y + k, k); return; } const key = [k, gx, gy, floor(z * 2)].join(); (groups.get(key) || groups.set(key, { k, gx, gy, z, l: [] }).get(key)).l.push([cx * S - 512, cy * S - 512, z]);
  };
  for (let y = 0; y < N; y += 32) for (let x = 0; x < N; x += 32) put(x, y, 32); const flat = t => !t.gx && !t.gy && abs(t.z - TOP) < .02 ? 1 : 0, out = []; // (the flat top comes last, so that it is flat up to its edge)
  for (const t of [...groups.values()].sort((a, b) => flat(a) - flat(b) || a.z - b.z)) for (let i = 0; i < t.l.length; i += 250) { const l = t.l.slice(i, i + 250); out.push(M.newStroke(D, brush, { size: (t.k * S + 2) / 40, mode: 1, tilt: [Math.atan(t.gy), -Math.atan(t.gx)], pos: [l[0][0], l[0][1], 0], dabs: l })); } return out;
}

// ---- the files ----
/** The pictures a design takes from other themes. */
export const borrowed = r => [...new Map(r.pieces.map(m => [m.tex[0][1], m.theme])).entries()].filter(([, t]) => t !== 99);
/** Makes the hub's eight files. read(name): a file of the game's 1.11 update (names as in pack.js). say: how far it is.
 *  Returns { files: Map(name -> bytes), pictures, dabs, ... }; throws in words when the design can't be a hub. */
export async function makeHub(design, game, read, say = () => { }) {
  const wait = s => { say(s); return new Promise(r => setTimeout(r, 0)); }; await wait('Reading the ModSpot');
  const files = new Map(); for (const f of Object.values(FILES)) files.set(f, await read(f)); const t = K.read(files.get(FILES.track)); await adopt(game, t); const D = openHub(t, game, design), lacks = problem(D.props.map(p => p.type)); if (lacks) throw new Error(lacks);
  if (!D.hub.some(s => s.t === 'land' && s.on)) throw new Error('There is no island yet.'); if (D.props.length > MAX.props) throw new Error(`That is ${D.props.length} props. The game takes ${MAX.props}.`);
  await wait('Building the island'); const r = build(D.hub, placed(D, game)), b = back(), solids = [...r.solids, ...b.solids];
  const boards = D.props.filter(p => baked(game.kind(p.type))), whole = boards.map(p => { const a = p.rot * RAD, c = Math.cos(a) * p.s, s = Math.sin(a) * p.s; return { model: game.kind(p.type).pieces[0].model, theme: 7, at: [p.x, -p.z, p.y], axes: [[c, s, 0], [-s, c, 0], [0, 0, p.s]] }; });
  for (const p of boards) { const w = .9, pos = []; for (const h of [-.5, 7]) for (const [u, v] of [[-w, -w], [w, -w], [w, w], [-w, w]]) pos.push(p.x + u, -p.z + v, p.y + h); solids.push({ name: 'BILLPOLE', drive: false, pos, index: [0, 1, 5, 0, 5, 4, 1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7, 4, 5, 6, 4, 6, 7] }); }
  if (boards.length) for (const e of ['MODELPACKSTREAMING.BIN', 'TEXTUREPACK.PERM.BIN', 'TEXTUREPACK.PERM.IDX']) files.set(themePack(7) + e, await read(themePack(7) + e));
  await wait('Shaping the ground'); const G = ground(D, game, r); if (G.off > .08 || G.side > .5) throw new Error('The ground of the old ModSpot would change.'); if (G.dabs > MAX.dabs) throw new Error(`The ground takes ${G.dabs} dabs of the brush and the game has room for ${MAX.dabs}. Make hills smoother or the coast simpler.`);
  D.strokes = G.strokes; D.themes = THEMES.slice(); D.props = D.props.filter(p => !boards.includes(p)); const k = M.toTrack(D, G.g, game.pieces, () => { }, TRACK), tours = D.hub.filter(s => s.t === 'tour').slice(0, MAX.tours);
  const ways = tours.map(s => course(s, r.top)); ways.forEach((w, i) => { if (w.length > MAX.nodes) throw new Error(`Route ${i + 1} for the computer's karts is too long.`); }); k.alts = [...k.alts, ...ways.map((w, i) => record(w, i, t.alts[0]))]; k.strokes = D.strokes; k.strokeList = D.strokes.map(s => s.uid); /* (old and new ones in this order: it makes the ground) */ const track = K.save(k);
  await wait('Packing'); const pictures = new Map(), need = borrowed(r); if (need.length > MAX.pictures) throw new Error(`The ground uses ${need.length} surfaces from other themes. ${MAX.pictures} fit.`); for (const [id, th] of need) { const q = await game.texture(id, game.packOf(th)); if (!q) throw new Error('A surface of this design is not in your game files.'); pictures.set(id, { ...q, id, theme: th }); }
  const own = await oldGround(n => game.model(n, 'THEME99')), o = packHub(files, { track, meshes: [...r.pieces, ...r.border, ...b.pieces], solids: solids.flatMap(s => chop(s)), ground: own, whole, pictures }); return { ...o, dabs: G.dabs, miss: G.miss, props: k.props.length, r };
}
