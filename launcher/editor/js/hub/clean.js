// A design as it may come from anybody: only what the editor itself writes gets through, as plain numbers and known words. Everything else is left out.
import { look, BARE } from './build.js';
const n = (v, lo, hi, other) => typeof v === 'number' && isFinite(v) ? Math.max(lo, Math.min(hi, v)) : other, FAR = 2000, list = (v, most) => Array.isArray(v) ? v.slice(0, most) : [];
const text = (v, most) => typeof v === 'string' ? v.replace(/[\u0000-\u0008\u000b-\u001f\u007f]/g, '').slice(0, most) : '', surface = (v, bare) => typeof v === 'string' && (bare && v === BARE || look(v)) ? v : undefined;
const points = (v, more) => list(v, 5000).filter(p => Array.isArray(p) && n(p[0], -FAR, FAR) !== undefined && n(p[1], -FAR, FAR) !== undefined).map(p => [n(p[0], -FAR, FAR), n(p[1], -FAR, FAR), ...(more ? [n(p[2], .3, 12, 1.6)] : [])]);
/** what an outline or a line is made of; null if nothing is left of it */
function outline(s) { if (Array.isArray(s.rings)) { const rings = list(s.rings, 200).map(r => points(r)).filter(r => r.length > 2); return rings.length ? { rings } : null; } const line = points(s.line); return line.length ? { r: n(s.r, 0, 200, 5), line, ...(s.closed ? { closed: 1 } : {}) } : null; }
const put = o => { for (const k in o) if (o[k] === undefined) delete o[k]; return o; }, spot = s => ({ x: n(s.x, -FAR, FAR, 0), y: n(s.y, -FAR, FAR, 0), rot: n(s.rot, -3600, 3600, 0) }), rim = s => s.rim === false ? { rim: false } : {};
const KINDS = {
  land: s => { const o = outline(s); return o && { t: 'land', on: s.on ? 1 : 0, ...o }; }, hill: s => { const o = outline(s); return o && { t: 'hill', h: n(s.h, .1, 40, 5), slope: n(s.slope, .05, 2, .5), ...o }; },
  paint: s => { const o = outline(s), k = surface(s.look, true); return o && k && put({ t: 'paint', look: k, kerb: ['red', 'white'].includes(s.kerb) ? s.kerb : undefined, ...o }); }, line: s => { const line = points(s.line), k = surface(s.look); return k && line.length > 1 && put({ t: 'line', look: k, w: n(s.w, .05, 20, .4), dash: n(s.dash, 0, 50) || undefined, closed: s.closed ? 1 : undefined, line }); },
  block: s => put({ t: 'block', ...spot(s), w: n(s.w, 1, 500, 20), d: n(s.d, 1, 500, 20), h: n(s.h, .1, 40, 5), top: surface(s.top), side: surface(s.side), ...rim(s) }), ramp: s => put({ t: 'ramp', ...spot(s), w: n(s.w, 1, 200, 14), l: n(s.l, 1, 500, 20), a: n(s.a, 0, 40, 0), b: n(s.b, 0, 40, 4), top: surface(s.top), side: surface(s.side), ...rim(s) }),
  pipe: s => put({ t: 'pipe', ...spot(s), w: n(s.w, 1, 300, 14), h: n(s.h, .5, 20, 4), side: surface(s.side) }), tour: s => { const line = points(s.line, true); return line.length > 1 && { t: 'tour', line }; }
};
function prop(e) {
  const old = typeof e === 'number' ? e : Array.isArray(e) ? e[0] : undefined, o = Array.isArray(e) ? e[1] : e; if (old !== undefined && !(Number.isInteger(old) && old >= 0 && old < 1e5)) return null; if (typeof e === 'number') return e; if (!o || typeof o !== 'object') return old ?? null; const q = {};
  if (old === undefined) { const name = typeof o.n === 'number' ? o.n >>> 0 : text(o.n, 80); if (typeof name === 'string' && !/^\w+$/.test(name)) return null; q.n = name; }
  if (Array.isArray(o.at)) { const at = [0, 1, 2].map(i => n(o.at[i], -FAR, FAR)); if (!at.includes(undefined)) q.at = at; } if (old === undefined && !q.at) return null; if (n(o.r, -3600, 3600) !== undefined) q.r = n(o.r, -3600, 3600); if (Array.isArray(o.tilt)) q.tilt = [n(o.tilt[0], -360, 360, 0), n(o.tilt[1], -360, 360, 0)]; if (n(o.s, .05, 50) !== undefined) q.s = n(o.s, .05, 50); for (const k of ['f', 'q']) if (Number.isInteger(o[k])) q[k] = o[k]; else if (k === 'q' && typeof o[k] === 'boolean') q[k] = o[k];
  if (o.v && typeof o.v === 'object') { const v = {}; for (const [k, x] of Object.entries(o.v).slice(0, 40)) if (/^\d{1,10}$/.test(k) && ['string', 'number', 'boolean'].includes(typeof x)) v[k] = typeof x === 'string' ? text(x, 200).replace(/[<>"&]/g, '') : x; if (Object.keys(v).length) q.v = v; }
  if (Array.isArray(o.l)) q.l = list(o.l, 50).filter(l => Array.isArray(l) && l.length === 3 && l.every(x => Number.isInteger(x)));
  return old === undefined ? q : [old, q];
}
/** The design without anything the editor would not have written. Throws if it isn't one. */
export function clean(d) {
  if (!d || typeof d !== 'object' || !Array.isArray(d.items) || !Array.isArray(d.props)) throw new Error('This is not a ModSpot.');
  return { v: n(d.v, 1, 1e6, 1), name: text(d.name, 30).trim() || 'ModSpot', author: text(d.author, 30).trim(), about: text(d.about, 250), items: list(d.items, 3000).map(s => s && Object.hasOwn(KINDS, s.t) && KINDS[s.t](s)).filter(Boolean), props: list(d.props, 20000).map(prop) };
}
