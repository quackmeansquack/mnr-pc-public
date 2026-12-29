// Karts that are blown up in a replay. The recording has where each kart was and what hit it, but not the pieces that flew off, nor that it blinks when it is put back
// on the road: both are worked out again here, from the hits and from the jumps in its way. The game's own racers hold one pose while they are hit in a recording;
// their drivers get the moves the game's rules have for it.
import { STATE, NSTATE as AT } from './replay.js';
import { Burst, BLOWN, AGAIN, BLINK, LIFE, blinks } from './burst.js';
import { Acting } from './acting.js';
import { rnd } from './fx.js';
const { hypot, min, max, floor } = Math, X = 1 / 4096, FPS = 30;

export class Wrecks {
  /** at: (frame, racer) => its numbers, spot: (racer, time) => where it is, air: whether it flies in each frame, go: when the race started, speed: (racer, time), low: (x, y, z) => ground there, in the game's axes. */
  constructor(Q, { at, spot, air, go, speed, low }) {
    Object.assign(this, { Q, air, speed }); const T = Q.sum.t, n = Q.sum.n, far = (i, j, s) => { const a = at(i, s), b = at(j, s); return a?.[0] && b?.[0] ? hypot(a[AT] - b[AT], a[AT + 1] - b[AT + 1], a[AT + 2] - b[AT + 2]) * X : 0; };
    this.all = Q.racers.map((r, s) => {
      const hits = [], back = []; if (!r) return { hits, back };
      for (let i = 1; i < n; i++) {
        const v = at(i, s), h = v?.[0] ? v[STATE.hit] : 0, d = far(i - 1, i, s); if (d > 1.5 && d / (T[i] - T[i - 1]) > 75 && T[i] > go) { const j = min(n - 1, i + 6); if (far(i, j, s) / (T[j] - T[i] || 1) < 25 && !(T[i] - back.at(-1) < .3)) back.push(T[i]); } // (a portal lets go of it much faster)
        if (!BLOWN.includes(h) || at(i - 1, s)?.[STATE.hit] === h) continue; let e = i; while (e < n - 1 && at(e, s)?.[STATE.hit] === h) e++; const p = spot(s, T[i]); if (!p) continue; const a = max(0, i - 7), b = max(0, i - 1), g = far(a, b, s) < 8 ? 1 / (T[b] - T[a] || 1) : 0, A = at(a, s), B = at(b, s), go1 = A?.[0] && B?.[0] ? [0, 1, 2].map(k => (B[AT + k] - A[AT + k]) * X * g) : [0, 0, 0];
        hits.push({ at: T[i], end: T[e], whole: T[e] + AGAIN, kind: h === 4 ? 'CrushStunned' : 'ExplodeStunned', b: new Burst(T[i], [p.x, -p.z, p.y], go1, [p.u[0], -p.u[2], p.u[1]], s * 31 + i, low || (() => p.y)), still: null, acts: null, P: [] });
      }
      for (const [i, h] of hits.entries()) { const w = back.find(t => t > h.end + AGAIN - .3 && t < h.end + AGAIN + .5); if (w) h.whole = w; if (hits[i + 1]) h.whole = min(h.whole, hits[i + 1].at); } return { hits, back };
    });
  }
  /** Tells everybody's karts what is left of them at t. rules: the game's for the drivers' moves (acting.js), or null. */
  async show(t, cars, rules) {
    for (const [s, w] of this.all.entries()) {
      const c = cars[s]; if (!c) continue; let h = null; for (const x of w.hits) if (x.at <= t) h = x; const on = h && t < h.whole; c.burst = h && t - h.at < LIFE ? h.b : null; c.since = h ? t - h.at : 0; c.bare = !!on; c.gone = w.back.some(b => blinks(t - b)); c.mime = null;
      if (!on || !rules) continue; if (h.still === null) h.still = await this.stands(s, h).catch(() => false); if (h.still) c.mime = this.moves(s, h, t, rules);
    }
  }
  /** Whether a driver holds one pose while it is hit. */
  async stands(s, h) {
    const one = async t => { const { a } = await this.Q.around(t), x = a.block.racers[s], q = x?.r.pose.driver; return q?.n ? x.v.slice(a.f * x.n + q.at, a.f * x.n + q.at + 7 * q.n) : null; }, [a, b, c] = [await one(h.at + .2), await one(h.at + .45), await one(h.at + .7)]; if (!a || !b || !c || a.length !== b.length || a.length !== c.length) return false;
    let d = 0; for (let i = 0; i < a.length; i++) d = max(d, Math.abs(a[i] - b[i]), Math.abs(b[i] - c[i])); return d < 40;
  }
  /** The driver's bones by the game's rules, made one after the other from a moment before the hit. */
  moves(s, h, t, rules) {
    const r = this.Q.racers[s], LEAD = .5, T = this.Q.sum.t, i = max(0, floor((t - h.at + LEAD) * FPS)); if (!r.pose?.kart?.bones || !r.pose.driver?.bones) return null; if (!h.acts) { let k = s * 977 + floor(h.at * 10); h.acts = new Acting(rules, r.pose, r.type !== 1, () => rnd(++k)); h.up = false; }
    while (h.P.length <= i) {
      const u = h.at - LEAD + h.P.length / FPS, f = this.Q.index(u), up = u > h.at && !!this.air[s][f], ask = new Set(['SteerNeutral']); let left = 0; if (up) { let j = f; while (j < T.length - 1 && this.air[s][j]) j++; left = T[j] - u; } else ask.add('NotAirborne'); if (h.up && !up) { ask.add('Landing'); ask.add('HardLanding'); } h.up = up; if (u >= h.at && u < h.end) ask.add(h.kind);
      const speed = this.speed(s, u); if (speed < .5) ask.add('KartIdle'); h.acts.step(1 / FPS, { ask, speed, air: left, place: 1, gained: 0, since: 99, dir: 0, hit: !h.hit && u >= h.at ? h.kind : null, bump: null, act: null }); if (u >= h.at) h.hit = true; h.P.push(h.acts.driver.p.slice());
    }
    return h.P[i];
  }
}
