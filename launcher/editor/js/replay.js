// Reads a replay (re/recomp/replay.h says how one is written): what raced, on what track, and every frame of it.
export const STATE = { here: 0, place: 1, progress: 2, time: 3, last: 4, best: 5, done: 6, flags: 7, steer: 8, gas: 9, lean: 10, spinX: 11, spinY: 12, spinZ: 13, buttons: 14, held: 15, hit: 16, boost: 17 }, NSTATE = 20, NODES = 11, PROP = 13, POSES = ['kart', 'lf', 'rf', 'lb', 'rb', 'driver'];
const inflate = async d => new Uint8Array(await new Response(new Blob([d]).stream().pipeThrough(new DecompressionStream('deflate'))).arrayBuffer());
const text = new TextDecoder(), KEEP = 10;

/** What was fired: { id, kind (KINDS in weapons.js), t, p, q }, each with its times, places and turns. */
async function fired(parts) {
  const now = new Map(), out = []; for (const d of parts) { const b = await inflate(d), v = new DataView(b.buffer); let o = 0; while (o + 8 <= b.length) {
    const t = v.getUint32(o, true) / 1e4; let n = v.getUint32(o + 4, true); o += 8; for (; n-- > 0 && o + 28 <= b.length; o += 28) { const id = v.getUint32(o, true), kind = b[o + 4], k = id * 32 + kind; let s = now.get(k); if (!s || t - s.t[s.t.length - 1] > .5) { now.set(k, s = { id, kind, t: [], p: [], q: [] }); out.push(s); } s.t.push(t); for (let i = 0; i < 3; i++) s.p.push(v.getInt32(o + 8 + 4 * i, true)); for (let i = 0; i < 4; i++) s.q.push(v.getInt16(o + 20 + 2 * i, true)); }
  } } return out;
}

/** How the numbers of a racer lie in a frame: where each pose starts, how many there are in all. */
function layout(r) {
  let at = NSTATE + NODES * 8; r.pose = {};
  for (const p of r.parts || []) { const n = p.parents ? p.parents.length : 0; r.pose[p.part] = { at, n, ...p }; at += 7 * n; }
  r.n = at; return r;
}

export class Replay {
  /** The file's parts; frames are unpacked when they are looked at. `progress` hears how far the first look through it is (0 to 1). */
  static async open(buffer, progress, few, look) { // (few: without the look at every frame; look: gets each part on the way)
    const b = new Uint8Array(buffer), v = new DataView(buffer), q = new Replay(); if (text.decode(b.subarray(0, 4)) !== 'MNRP' || b[4] !== 1) throw new Error('This is not a replay this launcher can show.');
    Object.assign(q, { racers: [], versions: [], blocks: [], pictures: new Map(), props: [], track: null, cmd: null, info: null, cache: new Map(), shots: [] }); const items = [];
    for (let o = 8; o + 8 <= b.length;) {
      const tag = text.decode(b.subarray(o, o + 4)), n = v.getUint32(o + 4, true), d = b.subarray(o + 8, o + 8 + n); o += 8 + n; if (d.length < n) break;
      if (tag === 'RACR') { const r = layout(JSON.parse(text.decode(d))); q.racers[r.slot] = r; }
      else if (tag === 'PROP') { const p = await inflate(d), w = new DataView(p.buffer); for (let i = 0; i + 56 <= p.length; i += 56) q.props.push({ id: w.getUint32(i, true), first: Int32Array.from({ length: PROP }, (_, k) => w.getInt32(i + 4 + 4 * k, true)) }); }
      else if (tag === 'ITEM') items.push(d); else if (tag === 'FRMS') q.blocks.push({ d, racers: q.racers.slice() });
      else if (tag === 'TRCK') q.track = d.slice(); else if (tag === 'TCMD') q.cmd = d.slice(); else if (tag === 'INFO') q.info = JSON.parse(text.decode(d));
      else if (tag === 'TEXT') { let e = 0; while (e < 32 && d[e]) e++; q.pictures.set(text.decode(d.subarray(0, e)), d.subarray(32)); }
    }
    if (!q.info && globalThis.process) q.info = { racers: [] };   // (tests look at unfinished files)
    if (!q.blocks.length || !q.info) throw new Error('This replay is not complete.');
    if (few) return q; q.shots = await fired(items).catch(e => (console.warn('Weapons', e), []));
    // one look at everything: when each part starts, who was where, and what moves
    const S = q.sum = { t: [], at: [], n: 0 }, moves = new Set(); let done = 0;
    for (const [i, k] of q.blocks.entries()) {
      const f = await q.block(i); k.t0 = f.t[0]; k.t1 = f.t[f.t.length - 1]; k.first = S.n; S.n += f.t.length;
      for (let j = 0; j < f.t.length; j++) { S.t.push(f.t[j]); S.at.push(f.racers.map(r => r.v.slice(j * r.n, j * r.n + NSTATE + 8))); }
      for (const m of f.moving) moves.add(m); look?.(f); if (progress && ++done % 8 === 0) { progress(done / q.blocks.length); await new Promise(r => setTimeout(r)); }
    }
    q.moves = moves; q.start = S.t[0]; q.end = S.t.at(-1); return q;
  }

  /** The frames of one part: { t, racers: [{ n, v }], moving, props } with everything as whole numbers, one frame after the other. */
  async block(i) {
    const have = this.cache.get(i); if (have) { this.cache.delete(i); this.cache.set(i, have); return have; }
    const w = (async () => {
      const { d, racers } = this.blocks[i], b = await inflate(d); let o = 0, zeros = 0;
      const num = () => { let v = 0, s = 0, c; do { c = b[o++]; v += (c & 127) * 2 ** s; s += 7; } while (c & 128); return v; };
      const next = () => { if (zeros) { zeros--; return 0; } if (!b[o]) { o++; zeros = num(); return 0; } const z = num(); return z % 2 ? -(z + 1) / 2 : z / 2; };
      /** One number through all of the frames, each as how far it is from going on as the two before it. */
      const column = (a, at, step, v = 0) => { let d = 0; for (let f = 0; f < F; f++) { const e = f ? d + next() | 0 : next() | 0; v = v + e | 0; if (f) d = e; a[at + f * step] = v; } };
      const F = num(), nr = num(), n = Array.from({ length: nr }, num); if (nr > racers.length || n.some((k, s) => k !== racers[s].n)) throw new Error('This replay is damaged.');
      const t = new Int32Array(F), rows = n.map(k => new Int32Array(F * k)); column(t, 0, 1); rows.forEach((v, s) => { for (let k = 0; k < n[s]; k++) column(v, k, n[s]); });
      const M = num(), moving = Array.from({ length: M }, num), props = new Int32Array(F * M * PROP); for (let m = 0; m < M; m++) for (let k = 0; k < PROP; k++) column(props, m * PROP + k, M * PROP, this.props[moving[m]].first[k]);
      return { t: Array.from(t, x => x / 1e4), racers: rows.map((v, s) => ({ r: racers[s], n: n[s], v })), moving, props };
    })();
    this.cache.set(i, w); if (this.cache.size > KEEP) this.cache.delete(this.cache.keys().next().value); return w;
  }

  /** The frame shown at a time: its number among all. */
  index(t) { const a = this.sum.t; let l = 0, h = a.length - 1; while (l < h) { const m = l + h + 1 >> 1; a[m] <= t ? l = m : h = m - 1; } return l; }
  /** The two frames around a time and how far between them it is: { a, b, k }, each { block, f }. */
  async around(t) {
    const S = this.sum, i = this.index(t), j = Math.min(i + 1, S.n - 1), k = j > i ? Math.min(1, Math.max(0, (t - S.t[i]) / (S.t[j] - S.t[i] || 1))) : 0, find = n => { let l = 0, h = this.blocks.length - 1; while (l < h) { const m = l + h + 1 >> 1; this.blocks[m].first <= n ? l = m : h = m - 1; } return l; };
    const x = find(i), y = find(j), [a, b] = await Promise.all([this.block(x), this.block(y)]); if (y === x && x + 1 < this.blocks.length) this.block(x + 1);   // (the next one, ahead of time)
    return { a: { block: a, f: i - this.blocks[x].first }, b: { block: b, f: j - this.blocks[y].first }, k, i };
  }
}
