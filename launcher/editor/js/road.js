// From the editor's road (points with width, tilt and surface) to the game's road: five lanes and a list of pieces.
import { hashU } from './pack.js';
import { tangents, STEP } from './track.js';

const LETTER = { 1: 'A', 2: 'B', 3: 'C', 4: 'X', 9: 'Y' };
/**
 * The game's road pieces, sorted so the right one can be looked up.
 * parts: from readParts(). A piece's Theme is <theme>.<style>, Transition is the style it leads to (roads) or comes from (bridges, tunnels).
 */
export class Pieces {
  constructor(parts) {
    this.byId = new Map(); this.index = new Map();
    for (const p of parts) {
      const a = p.a; if (!a.PartType || !a.Area || a.Theme === undefined) continue;
      const theme = Math.floor(a.Theme + 1e-3), style = Math.round((a.Theme - theme) * 10), kind = a.PartType.replace(/\s/g, ''), types = kind.split(',');
      const q = { id: p.id, name: p.name, theme, style, to: a.Transition ? Math.round(a.Transition) : 0, fence: a.Type || '', types, area: a.Area.trim(), length: a.length || 20, support: Object.keys(a).some(k => /^Model/.test(k) && /support/i.test(a[k])) }; this.byId.set(p.id, q);
      for (const t of types) { const k = [theme, t, style, q.to, q.fence].join('|'); (this.index.get(k) || this.index.set(k, []).get(k)).push(q); }
    }
  }
  /** A bridge piece without the supports under it, for where another road passes below. */
  plain(q) { return q.support ? this.find(q.theme, 'BRIDGE', q.style, q.to, q.fence).find(x => !x.support) || q : q; }
  find(theme, type, style, to = 0, fence = '') { return this.index.get([theme, type, style, to, fence].join('|')) || []; }
}

/**
 * segs: one per 20 m piece, { theme, style, bridge: 0 or the bridge/tunnel style, left, right: fence letter ('H' = none) }.
 * curve(i): turn of piece i, positive to the left. over(i): piece i passes over another road. Returns the game's list of pieces.
 */
export function layPieces(P, segs, curve, warn = () => {}, over = () => false) {
  const n = segs.length, out = [], put = (q, flags, i) => out.push({ flags: 0x40000 | flags, part: q.id, at: i * STEP, path: 0 });
  const pick = (l, i) => l.length ? l[i % l.length] : null;
  for (let i = 0; i < n; i++) {
    const s = segs[i], next = segs[(i + 1) % n], prev = segs[(i + n - 1) % n];
    if (s.bridge) {
      const tunnel = s.tunnel, k = tunnel ? 'TUNNEL' : 'BRIDGE', first = prev.bridge !== s.bridge || prev.theme !== s.theme, last = next.bridge !== s.bridge || next.theme !== s.theme;
      let l = first && !last ? P.find(s.theme, k + '_START', s.bridge, prev.style) : last && !first ? P.find(s.theme, k + '_END', s.bridge, next.style) : [];
      if (!l.length) l = P.find(s.theme, k, s.bridge); let q = pick(l, i); if (q && q.support && over(i)) q = P.plain(q);
      if (q) { put(q, tunnel ? 0 : 0x80, i); continue; } warn('No bridge or tunnel piece for theme ' + s.theme + ', style ' + s.bridge);
    }
    const to = !next.bridge && next.theme === s.theme && next.style !== s.style ? next.style : 0;
    let road = P.find(s.theme, 'ROAD', s.style, to)[0] || P.find(s.theme, 'ROAD', s.style)[0];
    if (!road) { warn('No road piece for theme ' + s.theme + ', style ' + s.style); continue; }
    const turn = curve(i);
    const side = (f, inner) => {
      if (f === 'G') { const w = where => P.find(s.theme, where, s.style, 0, 'G')[0], at = inner.k; return (prev[at] !== 'G' ? w('WALLRIDE_START') : next[at] !== 'G' ? w('WALLRIDE_END') : w('WALLRIDE')) || w('WALLRIDE'); }
      if (to) { const t = P.find(s.theme, 'ROAD_OUTER', s.style, to, f)[0] || P.find(s.theme, 'ROAD_OUTER', s.style, to, '')[0] || P.find(s.theme, 'ROAD_OUTER', s.style, to, 'H')[0]; if (t) return t; }
      return (inner.is && P.find(s.theme, 'ROAD_INNER', s.style, 0, f)[0]) || P.find(s.theme, 'ROAD_OUTER', s.style, 0, f)[0] || P.find(s.theme, 'ROAD_INNER', s.style, 0, f)[0] || P.find(s.theme, 'ROAD_OUTER', s.style, 0, 'H')[0];
    };
    const r = side(s.right || 'H', { k: 'right', is: turn < 0 }), l = side(s.left || 'H', { k: 'left', is: turn > 0 });
    if (r) put(r, 1, i); put(road, 0, i); if (l) put(l, 0, i);
  }
  return out;
}

/** nodes: [{ p: [x, y, z], width, bank (radians), shoulder }] around the closed road, without the repeated last one. */
export function layLanes(nodes) {
  const n = nodes.length, at = i => nodes[(i + n) % n].p, L = [[], [], [], [], []];
  for (let i = 0; i <= n; i++) {
    const q = nodes[i % n], a = at(i % n - 1), b = at(i % n + 1), dx = b[0] - a[0], dy = b[1] - a[1], m = Math.hypot(dx, dy) || 1, rx = dy / m, ry = -dx / m, c = Math.cos(q.bank || 0), s = Math.sin(q.bank || 0);
    const off = d => [q.p[0] + rx * c * d, q.p[1] + ry * c * d, q.p[2] + s * d], w = q.width / 2, h = w + (q.shoulder ?? w * 0.4);
    L[0].push([...q.p]); L[1].push(off(w)); L[2].push(off(-w)); L[3].push(off(h)); L[4].push(off(-h));
  }
  return { lanes: L, tangents: L.map(tangents) };
}
export { LETTER, hashU };
