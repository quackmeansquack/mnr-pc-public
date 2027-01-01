// What changes on the old ModSpot when the new island's bridge and boardwalk join it. Everything comes from the player's own copy of its models:
// the paving of the far shore is gone but for its last metre at the bridge, the quay ends where the boardwalk takes over, and the barrier stands open.
const PLANKS = [0xa2c5afd4, 0xab6e5100, 0xa2965639], COLOUR = 0xdce06689, KEYS = ['pos', 'normal', 'tangent', 'uv', 'uv1', 'color'];
const AT = [-3.1801968, -2.6926711], FAR = [49.430584, -4.288359]; // where the ModSpot's ground stands on the map, and its far shore from there
const JOINT = [105.59, 17.68], ALONG = [.8086, .5884], ARM = { first: 1458, last: 1529, axis: 1.489737, turn: 1.361357, from: [106.65278, -104.59983, -.24242], to: [112.74227, -105.09444, 7.27939] };

/** the triangles of a mesh, each through fn(three corners) -> what is left of it, as corners */
function recut(m, fn) {
  const keys = KEYS.filter(k => m[k]), nv = m.pos.length / 3, w = Object.fromEntries(keys.map(k => [k, m[k].length / nv])), o = Object.fromEntries(keys.map(k => [k, []])), index = [];
  for (let i = 0; i < m.index.length; i += 3) { const poly = fn([0, 1, 2].map(k => { const j = m.index[i + k]; return Object.fromEntries(keys.map(c => [c, [...m[c].slice(j * w[c], (j + 1) * w[c])]])); })); if (poly.length < 3) continue; const n = o.pos.length / 3; for (const v of poly) for (const c of keys) o[c].push(...v[c]); for (let k = 1; k + 1 < poly.length; k++) index.push(n, n + k, n + k + 1); }
  return { ...m, ...Object.fromEntries(keys.map(k => [k, new m[k].constructor(o[k])])), index: new Uint32Array(index), blocks: undefined };
}
/** the part of a polygon where f is not more than 0 */
function clip(poly, f) { const r = []; poly.forEach((a, k) => { const b = poly[(k + 1) % poly.length], da = f(a.pos), db = f(b.pos); if (da <= 0) r.push(a); if (da < 0 && db > 0 || da > 0 && db < 0) { const t = da / (da - db); r.push(Object.fromEntries(Object.keys(a).map(c => [c, a[c].map((v, j) => v + (b[c][j] - v) * t)]))); } }); return r; }

/** The far shore's paving: what is left of MS_GROUND_BG. */
export const farShore = meshes => { const x = p => p[0] + AT[0] + FAR[0], y = p => p[1] + AT[1] + FAR[1]; return meshes.map(m => recut(m, l => [p => -24 - x(p), p => x(p) + 12, p => -113 - y(p), y].reduce((q, f) => q.length < 3 ? [] : clip(q, f), l))); };
/** The quay: MS_GROUNDB up to where the new boardwalk begins. */
export const quay = meshes => meshes.map(m => !PLANKS.includes((m.textures || []).find(t => t.slot === COLOUR)?.id) ? m : recut(m, l => { const X = l.map(v => v.pos[0] + AT[0]), Y = l.map(v => v.pos[1] + AT[1]); return Math.max(...X) > 100 && Math.min(...Y) > 0 && Math.max(...Y) < 60 ? clip(l, p => (p[0] + AT[0] - JOINT[0]) * ALONG[0] + (p[1] + AT[1] - JOINT[1]) * ALONG[1]) : l; }));
/** The barriers with the one at the bridge open: MS_BARRIERS. */
export const barriers = meshes => meshes.map((m, n) => { if (n || m.pos.length / 3 <= ARM.last) return m; const o = { ...m, blocks: undefined }, u = [Math.cos(ARM.axis), Math.sin(ARM.axis), 0], c = Math.cos(ARM.turn), s = Math.sin(ARM.turn), zero = [0, 0, 0];
  for (const [k, a, b] of [['pos', ARM.from, ARM.to], ['normal', zero, zero], ['tangent', zero, zero]]) { if (!m[k]) continue; const d = o[k] = m[k].slice(); for (let i = ARM.first; i <= ARM.last; i++) { const v = [0, 1, 2].map(q => d[3 * i + q] - a[q]), dot = v[0] * u[0] + v[1] * u[1], x = [u[1] * v[2], -u[0] * v[2], u[0] * v[1] - u[1] * v[0]]; for (let q = 0; q < 3; q++) d[3 * i + q] = v[q] * c + x[q] * s + u[q] * dot * (1 - c) + b[q]; } } return o; });
/** All three, from the models as the game has them: model(name) -> { meshes }. */
export async function oldGround(model) { const [a, b, c] = await Promise.all(['MS_GROUND_BG', 'MS_GROUNDB', 'MS_BARRIERS'].map(model)); return { MS_GROUND_BG: farShore(a.meshes), MS_GROUNDB: quay(b.meshes), MS_BARRIERS: barriers(c.meshes) }; }
