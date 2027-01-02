// The shapes of a design as things to draw, pick, move and bend. Places are those of the map: x east, y north. Nothing here changes an item: each gives a new one.
const { abs, min, max, hypot, cos, sin, atan2, PI, round } = Math, RAD = PI / 180;
export const NAMES = { land: 'Island', paint: 'Surface', hill: 'Hill', line: 'Painted line', block: 'Block', ramp: 'Ramp', pipe: 'Quarter pipe', tour: 'Route' };
export const isBox = s => s.t === 'block' || s.t === 'ramp' || s.t === 'pipe';
const r2 = v => round(v * 100) / 100;
export const local = (o, x, y) => { const c = cos(o.rot * RAD), s = sin(o.rot * RAD), a = x - o.x, b = y - o.y; return [a * c + b * s, b * c - a * s]; };
export const place = (o, u, v) => { const c = cos(o.rot * RAD), s = sin(o.rot * RAD); return [o.x + u * c - v * s, o.y + u * s + v * c]; };
/** the rectangle a box covers, in its own axes: [u0, u1, v0, v1] */
export const frame = s => s.t === 'pipe' ? [-2, 7, -s.w / 2, s.w / 2] : [-s.w / 2, s.w / 2, -(s.t === 'block' ? s.d : s.l) / 2, (s.t === 'block' ? s.d : s.l) / 2];
export const corners = s => { const [a, b, c, d] = frame(s); return [[a, c], [b, c], [b, d], [a, d]].map(([u, v]) => place(s, u, v)); };
/** how far a line reaches to each side */
export const half = s => s.t === 'line' ? s.w / 2 : s.t === 'tour' ? 2 : s.r || 0;
/** the lines a shape is made of, and whether they are closed */
export const lines = s => isBox(s) ? [corners(s)] : s.rings || [s.line];
export const closed = s => isBox(s) || !!s.rings || !!s.closed;
const along = (l, loop) => loop ? l.map((a, i) => [a, l[(i + 1) % l.length]]) : l.slice(1).map((b, i) => [l[i], b]);
/** the edge of a stroke of a round brush, as closed lines */
export function hull(l, r, loop) {
  const n = l.length, arc = (c, a, b) => Array.from({ length: 9 }, (_, i) => { const t = a + (b - a) * i / 8; return [c[0] + cos(t) * r, c[1] + sin(t) * r]; }); if (n === 1) return [[...arc(l[0], 0, PI), ...arc(l[0], PI, 2 * PI)]];
  const at = i => loop ? l[(i + n) % n] : l[max(0, min(n - 1, i))], dir = i => { const a = at(i - 1), b = at(i + 1); return atan2(b[1] - a[1], b[0] - a[0]); }, side = e => l.map((p, i) => { const t = dir(i) + e * PI / 2; return [p[0] + cos(t) * r, p[1] + sin(t) * r]; }); const L = side(1), R = side(-1); if (loop) return [L, R];
  const a = dir(0), b = dir(n - 1); return [[...L, ...arc(l[n - 1], b + PI / 2, b - PI / 2), ...R.reverse(), ...arc(l[0], a - PI / 2, a - PI * 1.5)]];
}
/** the edges of a shape as closed lines */
export const edges = s => isBox(s) || s.rings ? lines(s) : half(s) > .3 ? hull(s.line, half(s), s.closed) : [s.line];
/** the place on a shape's lines that is nearest: { k: which line, i: which part, x, y, d } */
export function nearest(s, x, y) { let b = null; lines(s).forEach((l, k) => { if (l.length === 1) { const d = hypot(x - l[0][0], y - l[0][1]); if (!b || d < b.d) b = { k, i: 0, t: 0, x: l[0][0], y: l[0][1], d }; } along(l, closed(s)).forEach(([a, c], i) => { const u = c[0] - a[0], v = c[1] - a[1], t = max(0, min(1, ((x - a[0]) * u + (y - a[1]) * v) / (u * u + v * v || 1))), X = a[0] + u * t, Y = a[1] + v * t, d = hypot(x - X, y - Y); if (!b || d < b.d) b = { k, i, t, x: X, y: Y, d }; }); }); return b; }
const within = (rings, x, y) => { let on = false; for (const l of rings) for (const [a, b] of along(l, true)) if (a[1] > y !== b[1] > y && x < a[0] + (y - a[1]) / (b[1] - a[1]) * (b[0] - a[0])) on = !on; return on; };
/** whether a place is on a shape, or nearer to it than pad */
export const covers = (s, x, y, pad = 0) => { if (isBox(s)) { const [u, v] = local(s, x, y), f = frame(s); return u > f[0] - pad && u < f[1] + pad && v > f[2] - pad && v < f[3] + pad; } if (s.rings && within(s.rings, x, y)) return true; return nearest(s, x, y).d <= (s.rings ? 0 : half(s)) + pad; };
/** a place in the middle of it */
export const middle = s => { if (s.line) { const p = s.line[s.line.length >> 1]; return [p[0], p[1]]; } const b = box(s); return [(b[0] + b[1]) / 2, (b[2] + b[3]) / 2]; };
export const box = s => { const b = [1e9, -1e9, 1e9, -1e9], r = isBox(s) || s.rings ? 0 : half(s); for (const l of lines(s)) for (const [x, y] of l) { b[0] = min(b[0], x - r); b[1] = max(b[1], x + r); b[2] = min(b[2], y - r); b[3] = max(b[3], y + r); } return b; };
const each = (s, f) => s.rings ? { ...s, rings: s.rings.map((l, k) => l.map((p, i) => f(p, k, i))) } : { ...s, line: s.line.map((p, i) => f(p, 0, i)) };
export const shift = (s, dx, dy) => isBox(s) ? { ...s, x: r2(s.x + dx), y: r2(s.y + dy) } : each(s, p => [r2(p[0] + dx), r2(p[1] + dy), ...p.slice(2)]);
/** turned (degrees, against the clock) and sized round its middle */
export function turn(s, deg, k = 1) { if (isBox(s)) { const o = { ...s, rot: ((s.rot + deg) % 360 + 360) % 360 }; if (k !== 1) for (const e of ['w', 'd', 'l']) if (o[e]) o[e] = r2(o[e] * k); return o; } const b = box(s), X = (b[0] + b[1]) / 2, Y = (b[2] + b[3]) / 2, c = cos(deg * RAD) * k, n = sin(deg * RAD) * k; return each(s, p => { const u = p[0] - X, v = p[1] - Y; return [r2(X + u * c - v * n), r2(Y + u * n + v * c), ...p.slice(2)]; }); }
/** rounder */
export function smoother(s, times = 2) { if (isBox(s)) return s; const one = l => { let q = split(l, closed(s), 8); for (let t = 0; t < times; t++) q = q.map((p, i) => { const n = q.length; if (!closed(s) && (!i || i === n - 1)) return p; const a = q[(i - 1 + n) % n], b = q[(i + 1) % n]; return [r2((a[0] + 2 * p[0] + b[0]) / 4), r2((a[1] + 2 * p[1] + b[1]) / 4), ...p.slice(2)]; }); return q; }; return s.rings ? { ...s, rings: s.rings.map(one) } : { ...s, line: one(s.line) }; }
/** a line with no part longer than `most` */
export function split(l, loop, most, near = null) { const o = []; along(l, loop).forEach(([a, b]) => { const n = near && !near(a, b) ? 1 : max(1, Math.ceil(hypot(b[0] - a[0], b[1] - a[1]) / most)); for (let i = 0; i < n; i++) o.push(i ? a.map((v, k) => v + ((b[k] ?? v) - v) * i / n) : a); }); if (!loop) o.push(l.at(-1)); return o; }
/** Takes hold of a shape's line at a place. What comes back bends it: fn(dx, dy) -> the new item. reach: metres of line to each side that come along; 0: only a corner. */
export function grab(s, at, reach) {
  const loop = closed(s), get = q => q.rings ? q.rings[at.k] : q.line, near = (a, b) => { const c = [(a[0] + b[0]) / 2, (a[1] + b[1]) / 2]; return hypot(c[0] - at.x, c[1] - at.y) < reach + hypot(b[0] - a[0], b[1] - a[1]) / 2; };
  let l = get(s).slice(), g = -1; const close = p => hypot(p[0] - at.x, p[1] - at.y); l.forEach((p, i) => { if (close(p) < (reach ? 1.5 : 4) && (g < 0 || close(p) < close(l[g]))) g = i; }); if (g < 0 && l.length > 1) { const a = l[at.i], b = l[(at.i + 1) % l.length]; l.splice(at.i + 1, 0, [at.x, at.y, ...a.slice(2).map((v, i) => v + ((b[i + 2] ?? v) - v) * at.t)]); g = at.i + 1; } g = max(0, g);
  const hold = l[g]; if (reach && l.length > 1) l = split(l, loop, 5, near); g = l.indexOf(hold); const n = l.length, w = new Float32Array(n); w[g] = 1; for (const e of [1, -1]) { let d = 0, i = g; for (let c = 1; c < n; c++) { const j = i + e; if (!loop && (j < 0 || j >= n)) break; const k = (j + n) % n; d += hypot(l[k][0] - l[i][0], l[k][1] - l[i][1]); if (d >= reach) break; const t = 1 - d / reach; w[k] = max(w[k], t * t * (3 - 2 * t)); i = k; } }
  return (dx, dy) => { const q = l.map((p, i) => w[i] ? [r2(p[0] + dx * w[i]), r2(p[1] + dy * w[i]), ...p.slice(2)] : p); return s.rings ? { ...s, rings: s.rings.map((x, k) => k === at.k ? q : x) } : { ...s, line: q }; };
}
/** Pulls one side of a box: side 0 to 3 = its u0, u1, v0, v1. The side across stays. */
export function pull(s, side, x, y, snap = v => v) { const f = frame(s), p = local(s, x, y)[side >> 1], other = f[side ^ 1], e = side & 1 ? 1 : -1, len = max(3, snap(abs(p - other))), mid = other + e * len / 2, key = s.t === 'pipe' ? 'w' : side < 2 ? 'w' : s.t === 'block' ? 'd' : 'l', [X, Y] = side < 2 ? place(s, mid, 0) : place(s, 0, mid); if (s.t === 'pipe' && side < 2) return s; return { ...s, [key]: r2(len), x: r2(X), y: r2(Y) }; }
/** the handles of a box: its four sides and the one that turns it */
export const handles = s => { const f = frame(s), u = (f[0] + f[1]) / 2, v = (f[2] + f[3]) / 2, l = [[f[0], v], [f[1], v], [u, f[2]], [u, f[3]]].map(([a, b], i) => ({ id: i, p: place(s, a, b) })); return [...(s.t === 'pipe' ? l.slice(2) : l), { id: 4, p: place(s, s.t === 'pipe' ? f[1] + 6 : u, s.t === 'pipe' ? v : f[3] + 6) }]; };
// ---- whole sides, 0 to 3 = west, east, south, north: of the island, or of one shape ----
/** the rectangle all land is in: [west, east, south, north], or null without land */
export function island(list) { const b = [1e9, -1e9, 1e9, -1e9]; for (const s of list) if (s.t === 'land' && s.on) { const q = box(s); for (const i of [0, 2]) { b[i] = min(b[i], q[i]); b[i + 1] = max(b[i + 1], q[i + 1]); } } return b[0] < b[1] ? b : null; }
/** the middle of a side of some shapes, where they come out farthest: [x, y]. b: the rectangle they are in */
export function outermost(shapes, b, side) { const a = side >> 1, e = b[side], near = .1 * (b[2 * a + 1] - b[2 * a]), o = [1e9, -1e9]; for (const s of shapes) for (const l of edges(s)) for (const p of split(l, true, 8)) if (abs(p[a] - e) <= near) { o[0] = min(o[0], p[1 - a]); o[1] = max(o[1], p[1 - a]); } const m = (o[0] + o[1]) / 2; return a ? [m, e] : [e, m]; }
/** Where the rectangle is cut when a side moves: across its middle, but past what stays where it is (b[4], from west to east: the bridge). */
export function cutOf(b, side) { const a = side >> 1, e = side & 1 ? 1 : -1, mid = (b[2 * a] + b[2 * a + 1]) / 2, by = b[4] + e * 20; return !a && (by - mid) * e > 0 && (b[side] - by) * e > 5 ? by : mid; }
/** Where things go when a side moves d metres out (in, below 0): the rectangle is cut, the part with that side moves and a gap opens. Moving in, the part is pressed together (soft), or its shore keeps its form and stops at the cut. */
export function carry(b, side, d, soft = true) { const a = side >> 1, e = side & 1 ? 1 : -1, cut = cutOf(b, side), deep = abs(b[side] - cut) || 1; return v => { const f = (v - cut) * e; return f <= 0 ? v : r2(cut + e * (d >= 0 ? f + d : soft ? f * max(0, 1 + d / deep) : max(0, f + d))); }; }
function pulledLine(l, loop, b, side, d, soft) {
  const a = side >> 1, e = side & 1 ? 1 : -1, cut = cutOf(b, side), go = carry(b, side, d, soft), far = p => (p[a] - cut) * e, to = p => { const q = p.slice(); q[a] = go(p[a]); return q; }, o = [];
  along(l, loop).forEach(([p, q]) => { o.push(to(p)); const u = far(p), v = far(q); if (u > 0 === v > 0 || !u || !v) return; const c = p.map((n, i) => r2(n + ((q[i] ?? n) - n) * u / (u - v))); c[a] = cut; const m = c.slice(); m[a] = r2(cut + e * max(0, d)); o.push(...(d < 0 ? [c] : u > 0 ? [m, c] : [c, m])); }); if (!loop) o.push(to(l.at(-1)));
  return o.filter((p, i) => { const n = o.length; if (!loop && (!i || i === n - 1)) return true; const x = o[(i + n - 1) % n], y = o[(i + 1) % n]; return !(x[1 - a] === p[1 - a] && y[1 - a] === p[1 - a] && (p[a] - x[a]) * (y[a] - p[a]) >= 0); });
}
const pulledShape = (s, b, side, d, soft) => { if (isBox(s)) { const k = side >> 1 ? 'y' : 'x'; return { ...s, [k]: carry(b, side, d, soft)(s[k]) }; } return s.rings ? { ...s, rings: s.rings.map(l => pulledLine(l, true, b, side, d, soft)) } : { ...s, line: pulledLine(s.line, closed(s), b, side, d, soft) }; };
/** One drawn shape with a side moved. */
export const pullOne = (s, side, d) => d && !isBox(s) ? pulledShape(s, box(s), side, d, true) : s;
/** The list with a whole side of the island moved. The shore keeps its form. Ponds and what stands in them stay, and so does everything that isn't land, unless all of it comes along. hold: see cutOf */
export function pullSide(list, side, d, all = false, hold) {
  const b = island(list); if (!b || !d) return list; b.push(hold); if (all) return list.map(s => pulledShape(s, b, side, d, true));
  const ground = list.filter(s => s.t === 'land' && s.on), every = (s, test) => lines(s).every(l => l.every(test)), ponds = list.filter(s => s.t === 'land' && !s.on && every(s, p => ground.some(q => covers(q, p[0], p[1])))), stays = s => ponds.includes(s) || ponds.some(q => list.indexOf(q) < list.indexOf(s) && every(s, p => covers(q, p[0], p[1])));
  return list.map(s => s.t !== 'land' || stays(s) ? s : pulledShape(s, b, side, d, false));
}
/** how long a shape's own line is from west to east and from south to north */
export const extent = s => { const b = box({ ...s, r: 0, w: 0 }), h = s.t === 'tour' ? 4 : 0; return [b[1] - b[0] - h, b[3] - b[2] - h]; };
/** the other way round, west for east */
export function mirror(s) { if (isBox(s)) return { ...s, rot: (s.t === 'pipe' ? 540 - s.rot : 360 - s.rot) % 360 }; const b = box(s); return each(s, p => [r2(b[0] + b[1] - p[0]), ...p.slice(1)]); }
export const length = (l, loop) => along(l, loop).reduce((n, [a, b]) => n + hypot(b[0] - a[0], b[1] - a[1]), 0);
