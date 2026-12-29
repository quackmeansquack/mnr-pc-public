// What the track editor and the replay viewer share: the launcher's colours, the sky, and a track put together for looking at.
import { matrix } from './gl.js';
import * as M from './doc.js';
const { max, abs } = Math, clamp = M.clamp;

/** The launcher's themes: name, whether it is a light one, colours. */
export const LAUNCHER = [['Pit lane', 0, '#1f1f21 #19191b #2a2a2d #3a3a3e #f3f1ec #a9a6a0 #f59a00 #2b1800 #ffc94a'], ['Checkered red', 0, '#1b1a1e #151418 #26252a #38363d #f5f4f7 #a3a0aa #e0352b #ffffff #ff5a4f'], ['Boost', 0, '#181c18 #131613 #232823 #343b34 #eef3ec #9ca79a #7cc243 #142406 #96d95d'], ['Kart park night', 0, '#141c30 #101727 #1d2840 #2c3a57 #eef2fa #9aa6bf #ffb300 #2a1c00 #ffc845'], ['Studio light', 1, '#f5f0e7 #ece5d8 #ffffff #ddd3c2 #2b2118 #7a6c5c #e87500 #ffffff #c96500']];

const SKY = { 1: [[.16, .36, .66], [.62, .74, .82], [.17, .27, .06], [.2, .17, .14], [.03, .2, .3]], 2: [[.2, .42, .68], [.86, .74, .56], [.55, .33, .16], [.34, .15, .08], [.05, .25, .3]], 3: [[.12, .36, .7], [.7, .82, .88], [.6, .5, .32], [.3, .24, .17], [.02, .27, .34]], 4: [[.18, .4, .58], [.7, .8, .68], [.1, .2, .05], [.16, .13, .1], [.04, .22, .2]], 5: [[.2, .4, .66], [.85, .78, .72], [.2, .26, .08], [.2, .18, .15], [.05, .2, .25]], 6: [[.2, .42, .72], [.8, .87, .93], [.75, .8, .86], [.35, .4, .47], [.05, .2, .3]], 7: [[.14, .26, .5], [.62, .66, .74], [.2, .2, .2], [.2, .2, .2], [.04, .14, .2]] };
/** The sea's own colour in a race, by theme. */
const DEEP = { 1: [.04, .077, .184], 2: [.093, .361, .358], 3: [.003, .179, .265], 4: [.376, .246, .084], 5: [.43, .462, .22], 6: [.3, .55, .68] };
/** Sky, sun, fog and water of a track. L: what the theme's own pictures gave. */
export function sky(D, L, cam) {
  const w = D.world, h = clamp(Math.PI / 2 - w.sunHeight, .03, 1.5), t = w.sunTurn, low = clamp(1 - h / .55, 0, 1), day = SKY[D.theme] || SKY[1], mix = (a, b, k) => a.map((v, i) => v + (b[i] - v) * k), hor = mix(day[1], [.85, .5, .28], low * .75), top = mix(day[0], [.10, .13, .30], low * .8);
  return { sun: [Math.cos(t) * Math.cos(h), Math.sin(h), -Math.sin(t) * Math.cos(h)], sunC: mix([1, .92, .78], [1, .55, .28], low), sky: { top, hor, clouds: clamp(w.a, 0, 1) }, fog: hor, fd: 4200 + (cam.up || 0) * 6, base: L.base || day[2], cliff: L.cliff || null, rock: day[3], ground: L.detail || null, shine: L.shine || null, water: w.water > -49.5 ? w.water : undefined, waterR: D.size / 2 + 40, sea: day[4], deep: DEEP[Math.floor(D.theme)] || DEEP[1], ice: Math.floor(D.theme) === 6 ? .3 : 0 };
}

/** A track as it stands in a race: road, ground, painted and grown over. Props are left to the caller. */
export class World {
  constructor(game, gl, scene, D) { Object.assign(this, { game, gl, scene, D }); this.g = M.compute(D); this.pcs = M.pieces(D, this.g, game.pieces, () => { }); this.land = new M.Land(D, game.brushes); }
  build() {
    const { D, g, game, land, gl, scene, pcs } = this; land.strokes(D.strokes.filter(s => game.brushes.get(s.brush))); land.road(D, g, pcs, game.pieces); if (land.level(this.pads())) land.road(D, g, pcs, game.pieces);
    const cut = land.holes(D, g, pcs, game.pieces); if (cut) gl.cuts(land.cuts, cut); gl.land(land.g.H, land.g.w, land.half, land.g.cell); scene.relay(land); scene.bends(D, g, pcs); scene.paint(D); scene.theme(D.theme, D.size); this.cover(); this.painted();
  }
  cover() { this.scene.cover(this.D, this.g, this.floor); }
  /** Boost pads, puddles, the start line: painted on the road, so no model of theirs is in a race. */
  painted() { const gate = M.placeGate(this.D, this.g); this.scene.painted(gate ? [...this.D.props, gate] : this.D.props); }
  pads() { const l = [], m = new Float32Array(12); for (const p of this.D.props) { const k = this.game.kind(p.type); if (!k || !k.pieces.some(q => q.pin && q.pad)) continue; for (const q of k.pieces) { const b = q.pin && q.pad && this.game.brushes.get(M.hashU(q.pin)); if (!b) continue; matrix(m, 0, p, p.y, k.group ? q : null); l.push({ b, x: m[3], y: -m[11], z: m[7], size: q.pad * Math.hypot(m[0], m[4], m[8]), turn: Math.atan2(-m[8], m[0]) }); } } return l; }
  /** What stands under a place: the ground, or the road above it. */
  floor = (x, z) => { let y = this.land.at(x, z); const g = this.g; if (g.M > 2) { const r = M.nearRoad(g, x, z); if (r && r.dist < r.s.w / 2 + .5 && abs(r.off) <= r.s.w / 2 + .5) { const s = this.D.pts[r.s.seg]?.s, q = M.roadY(r.s, r.off); if (s && s.tunnel && this.land.open(x, z, y)) y = q; else if (s && s.bridge && !s.tunnel ? true : q > y - 3) y = max(y, q); } } return y; };
}
