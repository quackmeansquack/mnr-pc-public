// Search lists of solid pieces: how the game's physics finds the triangle a wheel or a ray touches. A wrong one stops the game.

/** The list for a piece of nt triangles in the box lo..hi. Up to 32 each has a command of its own; more are named by number, in a balanced tree. */
export function searchTree(nt, lo, hi, name = 'A solid piece') {
  let code = []; if (nt <= 32) { for (let i = 0; i < nt - 1; i++) code.push(0x10, 0xff, 0, 1, 0x30 + i); code.push(0x30 + nt - 1); }
  else { const sub = (a, b) => { if (b - a === 1) return a < 32 ? [0x30 + a] : [0x50, a]; const m = a + b >> 1, l = sub(a, m); if (l.length > 255 || b > 256) throw new Error(name + ' has too many triangles: ' + nt); return [0x10, 0xff, 0, l.length, ...l, ...sub(m, b)]; }; code = sub(0, nt); }
  while (code.length % 16) code.push(0xcd); const t = new Uint8Array(32 + code.length), v = new DataView(t.buffer); lo.forEach((x, k) => v.setFloat32(4 * k, x - .05, true)); v.setFloat32(12, 65536 * 254 / (Math.max(...hi.map((x, k) => x - lo[k])) + .1), true); v.setUint32(16, code.length, true); t.set(code, 32); return t;
}
/** Walks a list the way the game does. Returns what is wrong with it, or ''. */
export function checkTree(tree, nt) {
  const c = tree.subarray(32, 32 + new DataView(tree.buffer, tree.byteOffset).getUint32(16, true)), found = new Set(), st = [0]; let n = 0;
  while (st.length) for (let p = st.pop(); ;) {
    if (p >= c.length) return 'the list runs out'; if (++n > 1e6) return 'the list has no end'; const o = c[p];
    if (o >= 0x10 && o <= 0x1c) { st.push(p + 4 + c[p + 3]); p += 4; } else if (o >= 0x30 && o <= 0x4f) { found.add(o - 0x30); break; } else if (o === 0x50) { found.add(c[p + 1]); break; } else return 'an unknown command';
  }
  for (const k of found) if (k >= nt) return 'a triangle that is not there'; return found.size === nt ? '' : 'triangles that nothing finds';
}
/** A solid in parts of at most 72 triangles (the game refuses larger ones), cut across its longer side. */
export function chop(r, most = 72) {
  const n = r.index.length / 3; if (n <= most) return [r]; const mid = i => [0, 1].map(c => (r.pos[3 * r.index[3 * i] + c] + r.pos[3 * r.index[3 * i + 1] + c] + r.pos[3 * r.index[3 * i + 2] + c]) / 3), M = Array.from({ length: n }, (_, i) => mid(i)), w = [0, 1].map(c => Math.max(...M.map(m => m[c])) - Math.min(...M.map(m => m[c]))), c = w[0] > w[1] ? 0 : 1;
  const order = [...M.keys()].sort((a, b) => M[a][c] - M[b][c]), h = n >> 1; return [order.slice(0, h), order.slice(h)].flatMap(l => { const at = new Map(), pos = [], index = []; for (const t of l) for (let k = 0; k < 3; k++) { const i = r.index[3 * t + k]; if (!at.has(i)) { at.set(i, pos.length / 3); pos.push(r.pos[3 * i], r.pos[3 * i + 1], r.pos[3 * i + 2]); } index.push(at.get(i)); } return chop({ ...r, pos, index }, most); });
}
