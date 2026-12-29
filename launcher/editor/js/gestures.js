// Which faces the drivers of a recorded race made. A recording has the driver's bones but not its face; the bones say which of the game's
// animations was playing (acting.js), and the game's rules say which face belongs to it. In between, a driver has the face it drives with.
import { Actor } from './acting.js';
const { min, max, abs, acos } = Math, TURNS = ['Spine', 'Spine1', 'Neck', 'Head', 'L UpperArm', 'L Forearm', 'R UpperArm', 'R Forearm'].map(n => 'Bip01 ' + n), NB = TURNS.length, HOME = ['\\global\\player\\kart\\master', '\\global\\playerlite\\kart\\master'], IDLE = 'robotoy_kart_idle', STEER = ['robotoy_steeringblend', 'robotoy_driftlblend', 'robotoy_driftrblend'], RATE = .05;
const angle = (a, i, b, j) => 2 * acos(min(1, abs(a[i] * b[j] + a[i + 1] * b[j + 1] + a[i + 2] * b[j + 2] + a[i + 3] * b[j + 3])));

/** Keeps how the drivers held themselves, about twenty times a second, while a recording is looked through. */
export class Watch {
  constructor() { this.of = []; }
  /** The next part of the recording: { t, racers }. */
  add(f, state) {
    f.racers.forEach((c, s) => {
      const P = c.r?.pose.driver; if (!P?.n) return; const at = TURNS.map(n => P.bones.indexOf(n)); if (at.includes(-1)) return; const w = this.of[s] ||= { t: [], q: [], steer: [], drift: [], done: [], place: [], fire: [], dir: [], stick: 0, was: 0, lite: c.r.type !== 1, names: P.bones };
      for (let j = 0; j < f.t.length; j++) {
        const o = j * c.n, v = c.v; if (!v[o + state.here]) continue; const st = v[o + state.steer] / 100; w.stick += (st - w.stick) * min(1, max(0, f.t[j] - w.was) / .07); w.was = f.t[j]; if (w.t.length && f.t[j] - w.t.at(-1) < RATE - .004) continue; w.dir.push(w.stick * (v[o + state.flags] & 1 ? .95 : .55)); // (the steering wheel follows the stick, and that flickers)
        w.t.push(f.t[j]); w.steer.push(v[o + state.steer] / 100); w.drift.push(v[o + state.flags] & 1); w.done.push(v[o + state.done] ? 1 : 0); w.place.push(v[o + state.place]); const g = v[o + state.flags]; w.fire.push(g & 2 || (g >> 4 & 7) % 4 ? 1 : 0);
        for (const b of at) { const i = o + P.at + 7 * b + 3, l = Math.hypot(v[i], v[i + 1], v[i + 2], v[i + 3]) || 1; w.q.push(v[i] / l, v[i + 1] / l, v[i + 2] / l, v[i + 3] / l); }
      }
    });
  }
}
/** When in a race an action comes up. What is left out can't be seen in one. */
const when = p => /\\(sleeping|menus|resetcondition|intro|orienttokart)(\\|$)/i.test(p) ? null : /\\(321|startinggrid)(\\|$)/i.test(p) ? 'start' : /\\racefinish(\\|$)/i.test(p) ? 'end' : /\\passing\\passing\\/i.test(p) ? 'passing' : /\\passing\\passed\\/i.test(p) ? 'passed' : /\\social\\/i.test(p) ? 'social' : 'race';
/** The animations a driver can be told by: { dur, round, add, at(t): how its bones are turned, pts: [{ t, q, w: how much each bone counts, all }], faces: when -> of each action that plays it }, and how it holds itself as it steers. */
function moves(A, lite, names) {
  const seen = new Set(), todo = [HOME[lite ? 1 : 0]], by = new Map(), at = TURNS.map(n => names.indexOf(n)), still = new Actor(A, 'driver', lite, names);
  const drive = (dir, tree = STEER[0]) => { still.w = { dir }; still.look({ c: { how: 'CYCLIC' }, clips: A.blends.get(tree), clip: null, t: 0 }); return Float32Array.from(at.flatMap(b => [...still.s.slice(7 * b + 3, 7 * b + 7)])); }, N = drive(0);
  while (todo.length) {
    const p = todo.pop(), n = A.nodes.get(p); if (!n || seen.has(p)) continue; seen.add(p); for (const k of n.kids) todo.push(k.path.toLowerCase()); for (const o of n.opps) todo.push(o.to); for (const s of n.spawns) todo.push(s.node); if (n.next) todo.push(n.next);
    const on = when(n.path), all = n.clips.filter(c => !c.tree && !c.set && A.bank.has(c.clip)), own = all.filter(c => !c.add), l = (own.length ? own : all.slice(0, 1)).sort((a, b) => a.from - b.from); if (!on || !l.length) continue;
    const key = l.map(c => [c.clip, c.add, c.from, c.start, c.to].join()).join(';') + n.hands.filter(h => h.at >= 0).map(h => [h.at, h.hand, h.on]).join(';'); let m = by.get(key); if (!m) by.set(key, m = { l, add: l[0].add, hands: n.hands, faces: {} }); (m.faces[on] ||= []).push(n.faces);
  }
  const out = []; for (const m of by.values()) {
    const l = m.l.map(c => { const k = A.bank.get(c.clip); return { c, k, from: max(0, c.from), len: c.to >= 0 ? c.to - c.from : k.dur - c.start, map: at.map(b => k.bones.indexOf(b)) }; }), lead = l.filter(x => x.c.lead), dur = max(...(lead.length ? lead : l).map(x => x.from + x.len)), pts = []; if (!(dur >= .2)) continue;
    const of = t => { let x = l[0]; for (const y of l) if (y.from <= t) x = y; return x; }, pose = t => { const x = of(t), { k, map } = x, f = min(k.frames - 1, Math.round((x.c.start + max(0, min(x.len, t - x.from))) / k.dur * (k.frames - 1))) * k.bones.length, q = new Float32Array(4 * NB); for (let b = 0; b < NB; b++) if (map[b] >= 0) for (let e = 0; e < 4; e++) q[4 * b + e] = k.data[7 * (f + map[b]) + 3 + e]; else q.set(m.add ? [0, 0, 0, 1] : N.subarray(4 * b, 4 * b + 4), 4 * b); return q; };
    for (let t = min(max(.1, l[0].c.in), dur * .4), step = max(RATE * 2, min(.2, dur / 9)); t < min(dur - .04, 4); t += step) {
      const x = of(t); if (x !== l[0] && t < x.from + min(.15, max(.1, x.c.in))) continue; const q = pose(t), w = new Float32Array(NB); for (let b = 0; b < NB; b++) if (x.map[b] >= 0) w[b] = m.add ? b < 4 ? angle(q, 4 * b, [0, 0, 0, 1], 0) : 0 : angle(q, 4 * b, N, 4 * b);
      if (!m.add) for (const h of [0, 1]) { let on = true; for (const y of m.hands) if (y.hand === h && y.at >= 0 && y.at <= t - .15) on = y.on; if (on) w[4 + 2 * h] = w[5 + 2 * h] = 0; } // (a hand on the steering wheel goes where the wheel goes)
      pts.push({ t, q, w, all: w.reduce((a, b) => a + b, 0) });
    }
    if (pts.length > 1 && max(...pts.map(p => max(...p.w))) > .15) out.push({ clip: m.l.map(c => c.clip).join('+'), dur, round: l.at(-1).c.how === 'CYCLIC', add: m.add, pts, at: pose, faces: m.faces });
  }
  return { out, drive: STEER.map(b => Array.from({ length: 41 }, (_, i) => drive((i - 20) / 20, b))) };
}
/** The faces of every racer: [{ t, name, round }], one after the other. go: when the race starts. Takes a breath now and then, so that nothing stands still meanwhile. */
export async function readMiens(watch, A, go, breathe = () => new Promise(r => setTimeout(r))) {
  const known = [], lists = []; let since = performance.now(); for (let s = 0; s < watch.of.length; s++) {
    const w = watch.of[s]; if (!w?.t.length) { lists.push([]); continue; } const M = known[w.lite ? 1 : 0] ||= moves(A, w.lite, w.names), n = w.t.length, Q = Float32Array.from(w.q); let end = n; while (end && w.done[end - 1]) end--; const done = end < n ? w.t[end] : 1e9, first = t => { let a = 0, b = n - 1; while (a < b) { const m = a + b >> 1; w.t[m] < t - .001 ? a = m + 1 : b = m; } return a; };
    /** Where the animations of a kind fit: the best first, and what overlaps one of them was something that only looks like it. */
    const find = async (add, R, S, hits = []) => {
      for (const m of M.out) {
        if (m.add !== add) continue; if (performance.now() - since > 12) { await breathe(); since = performance.now(); } let best = null; const put = () => { if (best) hits.push(best); best = null; }, on = Object.keys(m.faces), boost = /_boost_(in|cycle)$/.test(m.clip);
        for (let i = 0; i < n; i++) {
          if (w.t[i] < go - .5 ? !m.faces.start : on.length === 1 && (on[0] === 'start' ? w.t[i] > go + 3 : on[0] === 'end' && w.t[i] < done - .3)) continue;
          if (boost && !w.fire.slice(max(0, i - 4), i + 5).some(Boolean)) continue;
          let e = 0, all = 0, j = i, till = 0; for (const p of m.pts) { while (j < n - 1 && w.t[j] < w.t[i] + p.t - RATE / 2) j++; if (abs(w.t[j] - w.t[i] - p.t) > .15) break; let x = 0; for (let b = 0; b < NB; b++) if (p.w[b] > .03) x += angle(R, S * j + 4 * b, p.q, 4 * b); if (e + x > .4 * (all + p.all) + .12) break; e += x; all += p.all; till = p.t; }
          if (till < min(m.dur * .4, .6) || all < .5) continue; const off = e / all; if (off > (till < min(m.dur * .55, .9) ? .15 : .3)) continue;
          const h = { m, t: w.t[i], till: w.t[i] + (till >= m.pts.at(-1).t - .01 ? m.dur : till), off, v: (1 - off / .4) * min(1.5, till + .2) }; if (best && h.t > best.t + min(.4, m.dur * .5)) put(); if (!best || h.v > best.v) best = h;
        }
        put();
      }
      return hits;
    }, best = hits => {
      hits.sort((a, b) => b.v - a.v); const took = []; for (const h of hits) if (!took.some(o => min(o.till, h.till) - max(o.t, h.t) > min(.12, (h.till - h.t) * .3))) took.push(h); return took.sort((a, b) => a.t - b.t);
    };
    const took = best(await find(false, Q, 4 * NB));
    for (const h of took) for (let i = first(h.till); i < n && (h.m.round || w.t[i] < h.t + h.m.dur); i++) { const u = h.m.round ? (w.t[i] - h.t) % h.m.dur : w.t[i] - h.t, p = h.m.pts.reduce((a, b) => abs(b.t - u) < abs(a.t - u) ? b : a), q = h.m.at(u); let e = 0; for (let b = 0; b < NB; b++) if (p.w[b] > .03) e += angle(Q, 4 * (NB * i + b), q, 4 * b); if (e > .35 * p.all + .05) break; h.till = w.t[i]; } // (on for as long as it goes on)
    // glances are added on top: how far the back and the head are from what the arms say the driver does otherwise, steer or lean into a drift
    const over = Array.from({ length: 4 }, () => new Float32Array(16 * n)), mute = !w.steer.some(Boolean), less = (o, i, D) => { for (let b = 0; b < 4; b++) { const e = 4 * b, x = -D[e], y = -D[e + 1], z = -D[e + 2], k = D[e + 3], q = 4 * NB * i + e, X = Q[q], Y = Q[q + 1], Z = Q[q + 2], W = Q[q + 3], u = 16 * i + e; o[u] = k * X + x * W + y * Z - z * Y; o[u + 1] = k * Y - x * Z + y * W + z * X; o[u + 2] = k * Z + x * Y - y * X + z * W; o[u + 3] = k * W - x * X - y * Y - z * Z; } };
    for (let i = 0, h = -1; i < n; i++) {
      while (h + 1 < took.length && took[h + 1].t <= w.t[i]) h++; const at = Math.round(max(-1, min(1, w.dir[i])) * 20) + 20; let D = M.drive[0][at];
      if (mute) { let low = 1e9; for (const d of M.drive[0]) { let e = 0; for (let b = 4; b < NB; b++) e += angle(Q, 4 * (NB * i + b), d, 4 * b); if (e < low) { low = e; D = d; } } } less(over[0], i, D); less(over[1], i, h >= 0 && w.t[i] < took[h].till + 1 ? took[h].m.at(w.t[i] - took[h].t) : D); for (const k of [1, 2]) less(over[1 + k], i, w.drift[i] ? M.drive[k][at] : D); // (an older game doesn't tell how other players steer)
    }
    const seen = []; for (const o of over) await find(true, o, 16, seen); const looks = best(seen), way = i => w.drift[i] ? 2 * (Math.sign(w.steer[i]) || 1) : w.steer[i] > .3 ? 1 : w.steer[i] < -.3 ? -1 : 0, turns = []; for (let i = 1; i < n; i++) if (way(i) !== way(i - 1)) turns.push([w.t[i], way(i)]);
    // one after the other: a gesture brings its face, a straight road the one for driving, a glance its own for as long as the wheel stays as it is
    const l = [], busy = [], put = (t, name, round, of) => l.push({ t, name, round, of }), free = t => !busy.some(([a, b]) => t >= a - .02 && t < b - .02); put(w.t[0], IDLE, true);
    for (let i = 0; i < took.length; i++) {
      const h = took[i]; while (h.m.round && took[i + 1]?.m === h.m && took[i + 1].t - h.till < .15) h.till = took[++i].till; const c = first(h.t); let gained = 0; { const e = min(n - 1, c + 5); for (let j = e; j >= 0 && h.t - w.t[j] < 1.5; j--) if (w.place[j] !== w.place[e]) { gained = w.place[j] - w.place[e]; break; } }
      const F = h.m.faces, order = h.t < go + 1.5 ? ['start', 'race'] : h.t > done - .2 ? ['end'] : gained > 0 ? ['passing', 'race'] : gained < 0 ? ['passed', 'race'] : ['race', 'social'], l1 = order.map(k => F[k]?.find(f => f.length)).find(Boolean) || Object.values(F).flat().find(f => f.length); if (!l1) continue;
      busy.push([h.t, h.till]); for (const f of l1) if (f.at >= 0 && h.t + f.at < h.till + .05) put(h.t + f.at, f.name, f.loop); if (!w.drift[first(h.till)]) put(h.till, IDLE, true, h.t);
    }
    for (const [t, d] of turns) if (!d && free(t)) put(t, IDLE, true);
    for (const h of looks) { const f = Object.values(h.m.faces).flat().find(f => f.some(q => q.at >= 0)); if (!f || !free(h.t)) continue; put(h.t, f.find(q => q.at >= 0).name, false); const x = turns.find(q => q[0] > h.t + .02), to = min(h.till, x ? x[0] : 1e9); if (free(to)) put(to, IDLE, true, h.t); }
    const made = l.filter(e => e.name !== IDLE), all = l.filter(e => e.of === undefined || !made.some(o => o.t > e.of + .02 && o.t < e.t + .1)).sort((a, b) => a.t - b.t); // (what ends as the next thing starts leaves the face to that)
    all.took = took.concat(looks).sort((a, b) => a.t - b.t); lists.push(all);
  }
  return lists;
}/** The face of a driver at a time, { L, R, M }: each keeps what it did last until something else comes. From the time alone, so jumping about gives the same. */
export function mienAt(list, faces, t) {
  const o = { L: 'STANDARD', R: 'STANDARD', M: 'REST' }; if (!list?.length) return o; let a = 0, b = list.length - 1; while (a < b) { const m = a + b + 1 >> 1; list[m].t <= t ? a = m : b = m - 1; }
  for (const k in o) for (let i = a, till = t; i >= 0; till = list[i].t, i--) {
    const e = list[i], f = faces.get(e.name); if (!f?.[k].length) continue; let u = till - e.t; const round = f.till + .5, over = e.round && u >= round; if (over) u %= round;
    let c = null; for (const [at, name] of f[k]) if (at <= u) c = name; if (c === null && over) c = f[k].at(-1)[1]; if (c !== null) { o[k] = c; break; }
  }
  return o;
}
