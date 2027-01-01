// A hub island from its design. The design is a list of shapes, the newest on top, in the places of the map (x east, y north, metres):
//   land  { on, line + r | rings }          adds to the island or takes away from it
//   paint { look, kerb, line + r | rings }  a surface, with or without a kerb round it
//   hill  { h, slope, line + r | rings }    raised ground
//   line  { look, w, dash, closed, line }   a painted line
//   block { x, y, w, d, rot, h, top, side, rim }, ramp { x, y, w, l, rot, a, b, top, side, rim }, pipe { x, y, w, rot, h, side }
// From that come the pieces that are drawn, what karts drive on and run into, and the height of the ground. Border and bridge: edge.js.
import * as E from './edge.js';

export const TOP = 4.29, FLOOR = 4.3633, PAVE = 4.374, KERB = 4.405, LINE = 4.42; // the ground, what karts stand on, what is drawn
const BAND = 4, RAD = Math.PI / 180, { abs, min, max, hypot, floor, ceil, round, cos, sin } = Math, clamp = (v, a, b) => max(a, min(b, v));
const COLOUR = 0xdce06689;

// ---- surfaces: the game's pictures ----
/** A surface by its name: the picture's number, the theme it comes from (99: the ModSpot itself), how many metres one picture covers, how light. */
export const look = s => { const q = /^([0-9a-f]{1,8})\.(\d{1,2})\.(\d{1,2}(?:\.\d)?)(?:\.(\d{2,3}))?$/.exec(s || ''); return q && { tex: parseInt(q[1], 16), theme: +q[2], size: +q[3] || 8, light: +(q[4] || 138) }; };
const P = E.PICTURE, name = (tex, theme, size, light = 138) => `${tex.toString(16)}.${theme}.${size}` + (light === 138 ? '' : '.' + light);
export const LOOKS = { paving: name(0x69043d8c, 99, 5), asphalt: name(P.road, 99, 8, 128), planks: name(P.plank, 99, 4, 150), concrete: name(P.wall, 99, 6, 128), white: name(P.white, 99, 2, 150), red: name(0x9f4806ef, 99, 2, 150), dark: name(P.dark, 99, 4, 128), grass: name(0x1506d7bb, 1, 16, 150) };
export const BARE = 'bare'; // nothing laid: the game's own ground

// ---- shapes on a grid of whole metres ----
/** the corners of a shape, grown by m: x0, x1, y0, y1 */
export function bounds(s, m = 0) { const b = [1e9, -1e9, 1e9, -1e9]; for (const l of s.rings || [s.line]) for (const [x, y] of l) { b[0] = min(b[0], x); b[1] = max(b[1], x); b[2] = min(b[2], y); b[3] = max(b[3], y); } m += s.r || 0; return [b[0] - m, b[1] + m, b[2] - m, b[3] + m]; }
/** metres to a shape's edge, more than 0 inside, cut off at +-band: { i0, i1, j0, j1, w, d } of the grid, or null */
export function raster(g, s, band = BAND) {
  const b = bounds(s, band), i0 = max(0, floor(b[0] - g.X0)), i1 = min(g.W - 1, ceil(b[1] - g.X0)), j0 = max(0, floor(b[2] - g.Y0)), j1 = min(g.H - 1, ceil(b[3] - g.Y0)); if (i0 > i1 || j0 > j1) return null;
  const w = i1 - i0 + 1, h = j1 - j0 + 1, d = new Float32Array(w * h), reach = (s.line ? s.r : 0) + band, D = new Float32Array(w * h).fill(reach * reach), segs = s.rings ? s.rings.flatMap(l => l.map((p, i) => [p, l[(i + 1) % l.length]])) : s.line.length > 1 ? s.line.slice(1).map((p, i) => [s.line[i], p]) : [[s.line[0], s.line[0]]];
  if (s.closed && s.line?.length > 2) segs.push([s.line.at(-1), s.line[0]]);
  for (const [p, q] of segs) { const u = q[0] - p[0], v = q[1] - p[1], n = u * u + v * v || 1, x0 = max(i0, floor(min(p[0], q[0]) - reach - g.X0)), x1 = min(i1, ceil(max(p[0], q[0]) + reach - g.X0)), y0 = max(j0, floor(min(p[1], q[1]) - reach - g.Y0)), y1 = min(j1, ceil(max(p[1], q[1]) + reach - g.Y0));
    for (let j = y0; j <= y1; j++) for (let i = x0, k = (j - j0) * w + x0 - i0; i <= x1; i++, k++) { const a = g.X0 + i - p[0], c = g.Y0 + j - p[1], t = clamp((a * u + c * v) / n, 0, 1), e = (a - u * t) ** 2 + (c - v * t) ** 2; if (e < D[k]) D[k] = e; } }
  if (s.line) { for (let k = 0; k < d.length; k++) d[k] = s.r - Math.sqrt(D[k]); return { i0, i1, j0, j1, w, d }; }
  for (let j = 0; j < h; j++) { const y = g.Y0 + j0 + j + 1e-5, c = []; for (const [p, q] of segs) if (p[1] > y !== q[1] > y) c.push(p[0] + (y - p[1]) / (q[1] - p[1]) * (q[0] - p[0])); c.sort((a, b) => a - b); for (let i = 0, k = 0, on = false; i < w; i++) { const x = g.X0 + i0 + i; while (k < c.length && c[k] <= x) { on = !on; k++; } const e = Math.sqrt(D[j * w + i]); d[j * w + i] = on ? e : -e; } }
  return { i0, i1, j0, j1, w, d };
}
const each = (g, q, fn) => { if (q) for (let j = q.j0; j <= q.j1; j++) for (let i = q.i0, k = (j - q.j0) * q.w, n = j * g.W + q.i0; i <= q.i1; i++, k++, n++) fn(n, q.d[k]); };
/** a point of the map in a piece's own axes, and back */
const own = (o, x, y) => { const c = cos(o.rot * RAD), s = sin(o.rot * RAD), a = x - o.x, b = y - o.y; return [a * c + b * s, b * c - a * s]; }, out = (o, u, v) => { const c = cos(o.rot * RAD), s = sin(o.rot * RAD); return [o.x + u * c - v * s, o.y + u * s + v * c]; };
export { own, out };
const deep = o => o.t === 'ramp' ? o.l : o.d, rect = (o, x, y) => { const [u, v] = own(o, x, y); return min(o.w / 2 - abs(u), deep(o) / 2 - abs(v)); };
/** how high a block or a ramp is at a place, over the map's zero, or null beside it. gap: that much further out counts too */
export function level(list, x, y, gap = 0) { let z = null; for (const o of list) { if (rect(o, x, y) < -gap) continue; const h = o.t === 'ramp' ? plane(o, own(o, x, y)[1]) : TOP + o.h; if (z === null || h > z) z = h; } return z; }
const foot = h => h < .05 ? FLOOR : TOP + h, plane = (o, v) => foot(o.a) + (foot(o.b) - foot(o.a)) * clamp(v / o.l + .5, 0, 1);

// ---- pieces ----
const { mesh, face, wall, normals, evenly, strip } = E;
const quad = (m, a, b, c, d, s = 4) => face(m, [a, b, c, d], [a, b, c, d].map(p => [p[0] / s, p[1] / s]));
/** An edge from a to b in steps, run together where test says the same: fn(from, to, what test said). test gets the place, metres along */
function runs(a, b, test, fn, step = .5) { const L = hypot(b[0] - a[0], b[1] - a[1]), n = max(1, round(L / step)), at = t => [a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t]; let from = 0, was = test(at(.5 / n)); for (let i = 1; i <= n; i++) { const now = i < n ? test(at((i + .5) / n)) : null; if (now === was) continue; fn(at(from / n), at(i / n), was); from = i; was = now; } }

/** Everything of a design. props: [{ name, x, y, z, rot, s }], for what belongs to a prop: openings over boost pads, the slope round a spin table. was: what came out the last time, for what did not change. */
export function build(items, props = [], was = null, base = LOOKS.paving) {
  const by = t => items.filter(s => s.t === t), lands = by('land'), solid = [], solidOf = (name, m, drive) => { if (m.index.length) solid.push({ name, pos: m.pos, index: m.index, drive }); };
  // ---- the island and its border ----
  let isle = was?.isle; if (!isle || isle.list.length !== lands.length || isle.list.some((s, i) => s !== lands[i])) {
    const b = [E.BRIDGE.x - 64, E.BRIDGE.x + 64, E.BRIDGE.y - 80, E.BRIDGE.y + 16]; for (const s of lands) if (s.on) { const q = bounds(s, 32); b[0] = min(b[0], q[0]); b[1] = max(b[1], q[1]); b[2] = min(b[2], q[2]); b[3] = max(b[3], q[3]); }
    const lo = v => max(-512, floor(v / 16) * 16), hi = v => min(512, ceil(v / 16) * 16), g = E.field(lo(b[0]), hi(b[1]), lo(b[2]), hi(b[3])), L = new Float32Array(g.n).fill(-1); for (const s of lands) each(g, raster(g, s), (n, d) => { if (d > 0) L[n] = s.on ? 1 : -1; });
    const sd = E.shore(g, (x, y) => L[(y - g.Y0) * g.W + x - g.X0]), edge = E.border(g, sd); isle = { list: lands, g, sd, edge, pieces: E.dress(edge.O), key: {} };
  }
  const { g, sd } = isle, NF = g.n, blocks = [...by('block'), ...by('ramp')], hills = by('hill');
  // ---- heights ----
  const T = new Float32Array(NF).fill(TOP); let rough = false;
  if (hills.length) { const H = new Float32Array(NF); for (const s of hills) each(g, raster(g, s, min(60, s.h / s.slope) + 1), (n, d) => { const v = min(s.h, s.h + s.slope * d, (sd[n] - 3) * .7); if (v > H[n]) { H[n] = v; rough = true; } }); if (rough) { const B = g.blur(H, 1); for (let i = 0; i < NF; i++) if (B[i] > .06) T[i] = TOP + B[i]; } }
  const zt = (x, y) => g.look(T, x, y), flat = new Uint8Array(NF).fill(1); if (rough) for (let j = 0; j < g.H; j++) for (let i = 0; i < g.W; i++) { let m = TOP; for (const [a, b] of [[0, 0], [2, 0], [-2, 0], [0, 2], [0, -2]]) m = max(m, T[clamp(j + b, 0, g.H - 1) * g.W + clamp(i + a, 0, g.W - 1)]); if (m > TOP + .01) flat[j * g.W + i] = 0; }
  const even = (x, y) => !!flat[(round(y) - g.Y0) * g.W + round(x) - g.X0], over = (x, y) => { let t = -9; for (const [u, v] of [[0, 0], [1.5, 0], [-1.5, 0], [0, 1.5], [0, -1.5]]) t = max(t, zt(x + u, y + v)); return min(t, zt(x, y) + .5); }, lie = h => (x, y) => even(x, y) ? h : over(x, y) + h - TOP + .025;
  const blk = new Float32Array(NF).fill(-BAND); for (const o of blocks) { const r = hypot(o.w, deep(o)) / 2 + BAND, i0 = max(0, floor(o.x - r - g.X0)), i1 = min(g.W - 1, ceil(o.x + r - g.X0)), j0 = max(0, floor(o.y - r - g.Y0)), j1 = min(g.H - 1, ceil(o.y + r - g.Y0)); for (let j = j0; j <= j1; j++) for (let i = i0; i <= i1; i++) { const d = rect(o, g.X0 + i, g.Y0 + j), n = j * g.W + i; if (d > blk[n]) blk[n] = d; } }
  // ---- surfaces: each place belongs to the newest one over it, and two that meet share their edge exactly ----
  const F = new Map(), K = new Map(), ground = new Float32Array(NF).fill(BAND); F.set(base, ground);
  for (const s of by('paint')) { const q = raster(g, s); if (!q) continue; if (!F.has(s.look)) F.set(s.look, new Float32Array(NF).fill(-BAND)); for (const [k, f] of F) each(g, q, k === s.look ? (n, d) => { if (d > f[n]) f[n] = d; } : (n, d) => { if (-d < f[n]) f[n] = -d; }); const c = s.kerb || ''; if (c && !K.has(c)) K.set(c, new Float32Array(NF).fill(-BAND)); for (const [k, f] of K) each(g, q, k === c ? (n, d) => { if (d > f[n]) f[n] = d; } : (n, d) => { if (-d < f[n]) f[n] = -d; }); }
  const O = new Map(), O_ = k => O.get(k) || O.set(k, mesh()).get(k), surf = new Map(), pads = props.filter(p => /BoostPad/i.test(p.name)).map(p => ({ x: p.x, y: p.y, r: p.rot * RAD, h: 3 * (p.s || 1) - .03 }));
  for (const [k, f] of F) { if (k === BARE) continue; const l = look(k); if (!l) continue; const m = mesh(), C = new Float32Array(NF); for (let i = 0; i < NF; i++) C[i] = min(f[i], sd[i] - E.PAVED, .01 - blk[i]); g.cover(m, C, lie(PAVE), l.size, even); surf.set(k, opened(m, pads)); }
  // ---- kerbs ----
  const near = (x, y) => g.look(blk, x, y) > -.4 || g.look(sd, x, y) < 1.2, zk = (x, y, h) => (even(x, y) ? h : over(x, y) + h - TOP + .03);
  for (const [c, f] of K) { const m = O_(LOOKS[c] || LOOKS.white), w = c === 'red' ? .4 : .45, h = c === 'red' ? KERB + .01 : KERB; for (const l0 of g.lines(f, 0)) { const l = evenly(l0, 2); let r = []; const flush = () => { if (r.length > 2) { const q = Object.assign(r, { open: true }), N = normals(q); strip(m, q, 0, w, (x, y) => zk(x, y, h), 2, true); for (const s of [0, 1]) { const Q = s ? q.map((p, i) => [p[0] + N[i][0] * w, p[1] + N[i][1] * w]) : q; for (let i = 0; i + 1 < Q.length; i++) { const a = s ? Q[i] : Q[i + 1], b = s ? Q[i + 1] : Q[i]; wall(m, a, b, [zk(...a, TOP), zk(...a, h)], [zk(...b, TOP), zk(...b, h)], 2); } } } r = []; }; for (const q of l.open ? l : [...l, l[0]]) near(...q) ? flush() : r.push(q); flush(); } }
  // ---- painted lines ----
  for (const s of by('line')) { const k = look(s.look) ? s.look : LOOKS.white, m = O_(k), size = look(k).size, l = s.line.length > 1 && evenly(s.closed ? s.line : Object.assign(s.line.slice(), { open: true }), 1); if (!l) continue; const N = normals(l), n = l.length, z = (x, y) => level(blocks, x, y) !== null ? level(blocks, x, y) + .03 : zk(x, y, LINE); let u = 0; for (let i = 0; i < n - (l.open ? 1 : 0); i++) { const j = (i + 1) % n, d = hypot(l[j][0] - l[i][0], l[j][1] - l[i][1]); if (!s.dash || u % (2 * s.dash) < s.dash) { if (g.look(sd, ...l[i]) > 0) { const p = (k, e) => { const x = l[k][0] + N[k][0] * e * s.w / 2, y = l[k][1] + N[k][1] * e * s.w / 2; return [x, y, z(x, y)]; }; face(m, [p(i, -1), p(i, 1), p(j, 1), p(j, -1)], [[u / size, 0], [u / size, s.w / size], [(u + d) / size, s.w / size], [(u + d) / size, 0]]); } } u += d; } }
  // ---- blocks: sides, a top, a rim that is open where a ramp comes up ----
  const LOW = 2.79, rest = o => blocks.filter(q => q !== o);
  for (const o of by('block')) {
    const h = TOP + o.h, c = [[-1, -1], [1, -1], [1, 1], [-1, 1]].map(([a, b]) => out(o, a * o.w / 2, b * o.d / 2)), top = O_(look(o.top) ? o.top : base), size = look(look(o.top) ? o.top : base).size, side = O_(look(o.side) ? o.side : LOOKS.concrete), others = rest(o), hit = mesh(), sides = mesh();
    for (let v = -o.d / 2; v < o.d / 2 - .01; v += 12) for (let u = -o.w / 2; u < o.w / 2 - .01; u += 12) { const a = min(o.w / 2, u + 12), b = min(o.d / 2, v + 12); quad(top, ...[[u, v], [a, v], [a, b], [u, b]].map(q => [...out(o, ...q), h]), size); }
    face(hit, c.map(q => [...q, h]), c.map(() => [0, 0])); for (let k = 0; k < 4; k++) { const a = c[k], b = c[(k + 1) % 4], L = hypot(b[0] - a[0], b[1] - a[1]), t = [(b[0] - a[0]) / L, (b[1] - a[1]) / L], N = [-t[1], t[0]], joined = p => { const z = level(others, p[0] - N[0] * .35, p[1] - N[1] * .35); return z !== null && z > h - .6; };
      wall(side, a, b, [TOP - 1.5, h], [TOP - 1.5, h], 6); runs(a, b, joined, (p, q, open) => { const z = h - (open ? .8 : .06); wall(sides, p, q, [LOW, z], [LOW, z]); if (open || o.rim === false) return; const m = O_(LOOKS.white), R = p => [p[0] + N[0] * .5, p[1] + N[1] * .5], u = hypot(q[0] - p[0], q[1] - p[1]) / 2, P = R(p), Q = R(q), z1 = [h - .1, h + .22]; face(m, [[...p, h + .22], [...q, h + .22], [...Q, h + .22], [...P, h + .22]], [[0, 0], [u, 0], [u, .25], [0, .25]]); wall(m, p, q, z1, z1, 2); wall(m, Q, P, z1, z1, 2); }); }
    solidOf('HUB_BLOCK', hit, true); solidOf('HUB_BLOCK_SIDE', sides, false);
  }
  for (const o of by('ramp')) {
    const others = rest(o), at = (u, v, up = 0) => [...out(o, u, v), plane(o, v) + up], W = o.w / 2, L = o.l / 2, side = O_(look(o.side) ? o.side : LOOKS.concrete), key = look(o.top) ? o.top : LOOKS.asphalt, top = O_(key), size = look(key).size, hit = mesh(), sides = mesh(), n = max(2, round(o.l / 4)); // (a slope that ends on the ground goes on into it: no bare edge at its foot)
    for (let k = 0; k < n; k++) { const a = -L + o.l * k / n, b = -L + o.l * (k + 1) / n; quad(top, at(-W, a, .008), at(W, a, .008), at(W, b, .008), at(-W, b, .008), size); }
    const E0 = o.a < .05 ? 1.5 : 0, E1 = o.b < .05 ? 1.5 : 0, s = (foot(o.b) - foot(o.a)) / o.l, far = (u, v) => [...out(o, u, v), foot(o.a) + s * (v + L)]; face(hit, [far(-W, -L - E0), far(W, -L - E0), far(W, L + E1), far(-W, L + E1)], [0, 0, 0, 0].map(() => [0, 0]));
    for (const e of [-1, 1]) { const a = out(o, e * W, -e * L * -1 * -1), b = out(o, e * W, e * L), N = [0, 1].map(k => out(o, e, 0)[k] - out(o, 0, 0)[k]), zat = p => plane(o, own(o, ...p)[1]); wall(side, a, b, [TOP - 1.5, zat(a)], [TOP - 1.5, zat(b)], 6);
      runs(a, b, p => { const z = level(others, p[0] + N[0] * .35, p[1] + N[1] * .35); return z !== null && z > zat(p) - .3; }, (p, q, open) => { const d = open ? .8 : .06; wall(sides, p, q, [LOW - 3, zat(p) - d], [LOW - 3, zat(q) - d]); if (open || o.rim === false) return; const m = O_(LOOKS.white), R = p => [p[0] - N[0] * .4, p[1] - N[1] * .4], P = R(p), Q = R(q), u = hypot(q[0] - p[0], q[1] - p[1]) / 2; face(m, [[...p, zat(p) + .25], [...q, zat(q) + .25], [...Q, zat(q) + .25], [...P, zat(p) + .25]], [[0, 0], [u, 0], [u, .2], [0, .2]]); wall(m, p, q, [zat(p) - .1, zat(p) + .25], [zat(q) - .1, zat(q) + .25], 2); wall(m, Q, P, [zat(q) - .1, zat(q) + .25], [zat(p) - .1, zat(p) + .25], 2); }); }
    for (const e of [-1, 1]) { const h = e < 0 ? o.a : o.b; if (h < .05) continue; const a = out(o, e > 0 ? W : -W, e * L), b = out(o, e > 0 ? -W : W, e * L), z = TOP + h, N = [0, 1].map(k => out(o, 0, e)[k] - out(o, 0, 0)[k]); wall(side, a, b, [TOP - 1.5, z], [TOP - 1.5, z], 6); runs(a, b, p => level(others, p[0] + N[0] * .35, p[1] + N[1] * .35) !== null, (p, q, open) => { if (!open) wall(sides, p, q, [LOW, z - .06], [LOW, z - .06]); }); }
    solidOf('HUB_RAMP', hit, true); solidOf('HUB_RAMP_SIDE', sides, false);
  }
  for (const o of by('pipe')) { const m = O_(look(o.side) ? o.side : LOOKS.concrete), one = mesh(); pipe(one, o); const k = m.pos.length / 3; m.pos.push(...one.pos); m.nor.push(...one.nor); m.uv.push(...one.uv); m.index.push(...one.index.map(i => i + k)); const q = [mesh(), mesh()]; for (let i = 0; i < one.index.length; i += 3) { const t = [0, 1, 2].map(k => one.index[i + k]), up = one.nor[3 * t[0] + 2] > .2, d = q[up ? 0 : 1], s = d.pos.length / 3; for (const j of t) d.pos.push(one.pos[3 * j], one.pos[3 * j + 1], one.pos[3 * j + 2] - (up ? (one.pos[3 * j + 2] < 4.361 ? .035 : 0) : .06)); d.index.push(s, s + 1, s + 2); } solidOf('HUB_PIPE', q[0], true); solidOf('HUB_PIPE_SIDE', q[1], false); }
  // ---- the floor karts stand on ----
  const bare = F.get(BARE), laid = (x, y) => { const n = (y - g.Y0) * g.W + x - g.X0, c = f => (f[n] + f[n + 1] + f[n + g.W] + f[n + g.W + 1]) / 4; return c(sd) > E.PAVED && c(blk) < 0 && (!bare || c(bare) < 0); }, plain = (x, y) => even(x, y) && even(x + 1, y) && even(x, y + 1) && even(x + 1, y + 1);
  const S = 48, on = new Uint8Array(NF), up = []; for (let j = 0; j < g.H - 1; j++) for (let i = 0; i < g.W - 1; i++) { const x = g.X0 + i, y = g.Y0 + j; if (!laid(x, y)) continue; if (plain(x, y)) on[j * g.W + i] = 1; else if (rough) up.push([x, y]); } if (rough) { const q = on.slice(); for (const [x, y] of up) { const n = (y - g.Y0) * g.W + x - g.X0; if ([1, -1, g.W, -g.W, 2, -2, 2 * g.W, -2 * g.W].some(k => q[n + k])) on[n] = 1; } } /* (two metres of it go on into a hill) */
  for (let ty = 0; ty < g.H; ty += S) for (let tx = 0; tx < g.W; tx += S) { const done = new Uint8Array(S * S), R = [], is = (x, y) => x < min(g.W, tx + S) && y < min(g.H, ty + S) && on[y * g.W + x] && !done[(y - ty) * S + x - tx]; for (let y = ty; y < min(g.H, ty + S); y++) for (let x = tx; x < min(g.W, tx + S); x++) { if (!is(x, y)) continue; let w = 1; while (is(x + w, y)) w++; let h = 1; grow: for (; ; h++) for (let k = 0; k < w; k++) if (!is(x + k, y + h)) break grow; for (let b = 0; b < h; b++) for (let a = 0; a < w; a++) done[(y - ty + b) * S + x - tx + a] = 1; R.push([x + g.X0, x + g.X0 + w, y + g.Y0, y + g.Y0 + h]); } for (let i = 0; i < R.length; i += 36) { const m = mesh(); for (const [x0, x1, y0, y1] of R.slice(i, i + 36)) face(m, [[x0, y0, FLOOR], [x1, y0, FLOOR], [x1, y1, FLOOR], [x0, y1, FLOOR]], [[0, 0], [0, 0], [0, 0], [0, 0]]); solidOf('HUB_FLOOR', m, true); } }
  if (rough) { const tiles = new Map(); for (const m of surf.values()) for (let i = 0; i < m.index.length; i += 3) { const t = [0, 1, 2].map(k => m.pos.slice(3 * m.index[i + k], 3 * m.index[i + k] + 3)); if (max(t[0][2], t[1][2], t[2][2]) < PAVE + .02) continue; const k = floor(t[0][0] / 24) + ',' + floor(t[0][1] / 24); (tiles.get(k) || tiles.set(k, []).get(k)).push(t); } for (const l of tiles.values()) for (let i = 0; i < l.length; i += 72) { const m = mesh(); for (const t of l.slice(i, i + 72)) { const o = m.pos.length / 3; for (const p of t) m.pos.push(p[0], p[1], p[2] - .012); m.index.push(o, o + 1, o + 2); } solidOf('HUB_FLOOR', m, true); } }
  for (const p of props) if (/^(PROP_)?MS_RAMP$/i.test(p.name) && p.y < E.BRIDGE.y + 50 && abs(p.s - 1) < .2) for (const m of collar(p.x, p.y, p.z)) solidOf('HUB_RAMPCOLLAR', m, true);
  const pieces = [], add = (k, m) => { if (!m.index.length) return; const l = look(k), n = m.pos.length / 3; pieces.push({ name: 'HUB_' + k, tex: [[COLOUR, l.tex]], theme: l.theme, link: true, flat: true, pos: new Float32Array(m.pos), normal: new Float32Array(m.nor), uv: new Float32Array(m.uv), uv1: new Float32Array(2 * n).map((_, i) => i & 1 ? .948 : .42), color: new Uint8Array(4 * n).map((_, i) => i % 4 === 3 ? 255 : l.light), index: new Uint32Array(m.index) }); }; for (const [k, m] of surf) add(k, m); for (const [k, m] of O) add(k, m);
  return { isle, g, sd, T, blocks, pieces, border: isle.pieces, solids: [...isle.edge.solid, ...solid], base, /** the height of the ground, or null where it isn't the island's business */ ground: (x, y) => { const d = g.look(sd, clamp(x, g.X0, g.X1), clamp(y, g.Y0, g.Y1)), inside = x >= g.X0 && x <= g.X1 && y >= g.Y0 && y <= g.Y1; if (inside && d > 0) return zt(x, y); const e = E.fringe(x, y); if (e !== null) return e; return E.kept(x, y) && !(inside && d > -20 && E.free(x, y)) ? null : inside ? max(-6, TOP - .8 * max(0, -d)) : -6; },
    /** what karts stand on at a place of the island, or null beside it */ top: (x, y) => { if (x <= g.X0 || x >= g.X1 || y <= g.Y0 || y >= g.Y1) return null; const z = level(blocks, x, y); if (z !== null) return z; const d = g.look(sd, x, y); return d > -8 ? even(x, y) ? FLOOR : over(x, y) + .1 : abs(x - E.BRIDGE.x) < 10 && y > isle.edge.yb - 8 && y < E.BRIDGE.y ? TOP + .06 : null; } };
}

/** a concrete quarter pipe; its riders come from the way it faces (rot: 0 east, 90 north) */
function pipe(m, o) { const z0 = TOP + .07, hw = o.w / 2, a = o.rot * RAD, f = [cos(a), sin(a)], s = [-f[1], f[0]], Q = (u, v, z) => [o.x + f[0] * u + s[0] * v, o.y + f[1] * u + s[1] * v, z0 + z], k = 6, R = 7, pr = []; for (let i = 0; i <= k; i++) { const t = i / k * 1.02; pr.push([R * (1 - sin(t)), R * (1 - cos(t))]); } const e = o.h / pr[k][1]; for (const q of pr) q[1] *= e;
  for (let i = 0; i < k; i++) face(m, [Q(pr[i][0], -hw, pr[i][1]), Q(pr[i][0], hw, pr[i][1]), Q(pr[i + 1][0], hw, pr[i + 1][1]), Q(pr[i + 1][0], -hw, pr[i + 1][1])], [[0, i / 3], [hw / 2, i / 3], [hw / 2, (i + 1) / 3], [0, (i + 1) / 3]]); const b = pr[k][0], B = b - 3, h = o.h; face(m, [Q(b, -hw, h), Q(b, hw, h), Q(B, hw, h), Q(B, -hw, h)], [[0, 0], [hw / 2, 0], [hw / 2, .7], [0, .7]]); face(m, [Q(B, -hw, h), Q(B, hw, h), Q(B, hw, -.1), Q(B, -hw, -.1)], [[0, 1], [hw / 2, 1], [hw / 2, 0], [0, 0]]);
  for (const g of [-1, 1]) { const l = [...pr.map(q => Q(q[0], g * hw, q[1])), Q(B, g * hw, h), Q(B, g * hw, -.1)]; if (g > 0) l.reverse(); face(m, l, l.map(q => [(q[0] + q[1]) / 4, q[2] / 4])); } }
/** The game's spin table stops fast karts at its rim: a thin still slope over that, and over the steep middle (see the notes on the released hub). */
function collar(cx, cy, z0) { const sl = (5.755 - 1.76 - 1.2 * .43) / 3.9, N = 80, l = [], Mz = 1.76 + 1.2 * .43; for (const R of [[[20.9, -2 * 1.775 / 3.65], [15.25, 1.775], [14.95, 1.785], [14.55, 1.745], [13.4, .5]], [[9.9, Mz - 1.5 * sl], [4.5, 5.755], [4.3, 5.745], [4.1, 5.72], [3.3, 4.9]]]) for (let s = 0; s < N; s += 10) { const m = mesh(); for (let i = s; i <= s + 10; i++) for (const [r, z] of R) { const a = i * 2 * Math.PI / N; m.pos.push(cx + r * cos(a), cy + r * sin(a), z0 + z); } for (let i = 0; i < 10; i++) for (let k = 0; k < 4; k++) { const a = i * 5 + k, b = a + 1, c = a + 5, d = a + 6; m.index.push(a, c, d, a, d, b); } l.push(m); } return l; }
/** The game paints boost pads on its own ground: what lies on top gets an opening there, exactly as big. */
function opened(m, pads) {
  if (!pads.length) return m; const o = { pos: m.pos, nor: m.nor, uv: m.uv, index: [] };
  for (let i = 0; i < m.index.length; i += 3) {
    const t = [0, 1, 2].map(k => m.index[i + k]), X = t.map(j => m.pos[3 * j]), Y = t.map(j => m.pos[3 * j + 1]), hit = pads.filter(q => min(...X) < q.x + 1.5 * q.h && max(...X) > q.x - 1.5 * q.h && min(...Y) < q.y + 1.5 * q.h && max(...Y) > q.y - 1.5 * q.h); if (!hit.length) { o.index.push(...t); continue; }
    let l = [t.map(j => [...m.pos.slice(3 * j, 3 * j + 3), ...m.nor.slice(3 * j, 3 * j + 3), ...m.uv.slice(2 * j, 2 * j + 2)])];
    for (const q of hit) { const next = []; for (let poly of l) for (let k = 0; k < 4 && poly.length > 2; k++) { const a = q.r + k * Math.PI / 2, c = cos(a), s = sin(a), f = v => (v[0] - q.x) * c + (v[1] - q.y) * s - q.h, A = [], B = []; poly.forEach((v, n) => { const e = poly[(n + 1) % poly.length], d0 = f(v), d1 = f(e); if (d0 >= 0) A.push(v); if (d0 <= 0) B.push(v); if (d0 > 0 && d1 < 0 || d0 < 0 && d1 > 0) { const w = v.map((x, c) => x + (e[c] - x) * d0 / (d0 - d1)); A.push(w); B.push(w); } }); if (A.length > 2) next.push(A); poly = B; } l = next; }
    for (const p of l) { const n = o.pos.length / 3; for (const v of p) { o.pos.push(v[0], v[1], v[2]); o.nor.push(v[3], v[4], v[5]); o.uv.push(v[6], v[7]); } for (let k = 1; k + 1 < p.length; k++) o.index.push(n, n + k, n + k + 1); }
  }
  return o;
}
