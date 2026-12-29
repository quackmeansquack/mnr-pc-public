// How fast karts are: top speeds and grip of the game's speed classes, measured in recorded races, and from them how long a lap takes.
import { mod } from './doc.js';
const { min, max, abs, sqrt } = Math;

/** top: metres a second on a straight; grip: how hard they corner, in m/s². */
export const CLASSES = [{ name: 'Rookie', top: 29.5, grip: 32 }, { name: 'Pro', top: 33, grip: 31 }, { name: 'Elite', top: 37, grip: 30 }, { name: 'Extreme', top: 57.3, grip: 46 }];
/** How close to that somebody drives. */
export const SKILLS = [{ name: 'Careful', top: .95, grip: .75 }, { name: 'Normal', top: 1, grip: 1 }, { name: 'Expert', top: 1.02, grip: 1.2 }];
/** A boost: seconds, and how much faster (Extreme karts are as fast as the game lets them be already). */
export const BOOST = { time: 2, more: 8, cap: 57.4 }, BRAKE = 18, LINE = .8; // (LINE: a kart cuts the bends, so its own way is less bent than the road)

export const speeds = (cls, skill = 1) => { const c = CLASSES[cls] || CLASSES[2], s = SKILLS[skill] || SKILLS[1], top = min(BOOST.cap, c.top * s.top); return { top, burst: min(BOOST.cap, top + BOOST.more), grip: c.grip * s.grip }; };
/** How quickly a kart gets faster at a speed. */
export const push = (v, top) => max(0, min(20, 1.2 * (top - v) + 1));
/** The most the road ahead allows at each of its samples, slowing down in time for the bends. */
export function limits(g, p) {
  const n = g.M, l = new Float32Array(n), round = g.d.closed; for (let i = 0; i < n; i++) l[i] = min(p.burst, sqrt(p.grip / (abs(g.S[i].ks) * LINE + 1e-5)));
  for (let k = 0; k < (round ? 2 : 1); k++) for (let i = n - 1; i >= 0; i--) { if (i === n - 1 && !round) continue; l[i] = min(l[i], sqrt(l[mod(i + 1, n)] ** 2 + 2 * BRAKE * g.S[i].d)); } return l;
}
/** Seconds for a lap without boosts, or from one end to the other. */
export function lap(g, cls, skill) {
  if (!g || g.M < 5) return 0; const p = speeds(cls, skill), l = limits(g, p), n = g.M, round = g.d.closed; let v = 0, t = 0;
  for (let k = 0; k < (round ? 2 : 1); k++) { t = 0; for (let i = 0; i < (round ? n : n - 1); i++) { const d = g.S[i].d, w = min(l[mod(i + 1, n)], p.top, sqrt(v * v + 2 * push(v, p.top) * d)); t += 2 * d / max(1, v + w); v = w; } } return t;
}
export const clock = s => `${Math.floor(s / 60)}:${(s % 60).toFixed(2).padStart(5, '0')}`;
