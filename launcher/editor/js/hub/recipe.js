// A made hub as a recipe: what of the player's own game files goes where, and what is new. No file of the game is in it.
// The launcher packs it, makes the files from it on every player's PC and checks each of them (see ModSpotHub.cs, which has the steps).
const TS = 'WORLD/TRACKSTUDIO/', T = TS + 'THEME99/';
/** the files the parts come from, and the step (in bytes) in which they are searched */
export const SOURCES = [['ROM/TRACK/0000014A_T99_MODSPOT.TRK', 2], [T + 'CHUNKS.BIN', 4], [T + 'PHYSICS.BIN', 2], [T + 'SCENECHUNKS.BIN', 4], [T + 'THEME99MODELPACKSTREAMING.BIN', 2], [T + 'THEME99MODELPACKSTREAMING.IDX', 4], [T + 'THEME99TEXTUREPACK.PERM.BIN', 16], [T + 'THEME99TEXTUREPACK.PERM.IDX', 4], [TS + 'THEME07/THEME07MODELPACKSTREAMING.BIN', 4]];
/** the file with a theme's pictures */
const PICTURES = t => `${TS}THEME0${t}/THEME0${t}TEXTUREPACK.PERM.BIN`;
const hex = b => Array.from(new Uint8Array(b), v => v.toString(16).padStart(2, '0')).join(''), sha = async b => hex(await crypto.subtle.digest('SHA-256', b));
const le = (b, o) => b[o] | b[o + 1] << 8 | b[o + 2] << 16 | b[o + 3] << 24, BITS = 24, hash = (b, o) => (Math.imul(le(b, o), 0x9E3779B1) ^ Math.imul(le(b, o + 4), 0x85EBCA77) ^ Math.imul(le(b, o + 8), 0xC2B2AE3D)) >>> 32 - BITS;
function find(b, q) { const n = q.length; for (let i = b.indexOf(q[0]); i >= 0 && i + n <= b.length; i = b.indexOf(q[0], i + 1)) { let k = 1; while (k < n && b[i + k] === q[k]) k++; if (k === n) return i; } return -1; }

/** files: Map(name -> bytes), pictures: [{ at, len, raw, half, G, dxt }] (see packHub) of the texture pack, read(name): one of the player's files.
 *  Returns the recipe's bytes: the length of its header (4 bytes), the header, the steps. */
export async function recipe(files, pictures, read, info = {}) {
  const src = []; let size = 0; for (const [f, step] of SOURCES) { const b = await read(f); src.push({ f, step, b, at: size }); size += b.length + 64; }
  const all = new Uint8Array(size), tab = new Int32Array(1 << BITS).fill(-1); for (const s of src) all.set(s.b, s.at);
  const enter = s => { for (let o = 0; o + 12 <= s.b.length; o += s.step) tab[hash(all, s.at + o)] = s.at + o; }; src.forEach(enter); src.filter(s => s.b.length < 5e6).forEach(enter);   // (the small files win)
  const trk = src[0].b, six = new Map(), key = (b, i) => (b[i] | b[i + 1] << 8 | b[i + 2] << 16) + (b[i + 3] | b[i + 4] << 8 | b[i + 5] << 16) * 0x1000000, dull = (b, i) => { let n = 0; for (let k = 0; k < 6; k++) if (b[i + k]) n++; return n < 4; };
  for (let o = 0; o + 6 <= trk.length; o += 2) { const k = key(trk, o); if (!six.has(k)) six.set(k, o); }
  const extra = []; for (const t of [...new Set(pictures.map(p => p.theme || 0))].sort()) if (t > 0 && t < 8) extra.push({ f: PICTURES(t), b: await read(PICTURES(t)) }); const used = [...src, ...extra], body = [], made = [];
  for (const [f] of SOURCES.slice(0, 8)) {
    const o = files.get(f), n = o.length, isTrk = f.endsWith('.TRK'), pics = f.endsWith('TEXTUREPACK.PERM.BIN') ? [...pictures].sort((a, b) => a.at - b.at) : []; let code = new Uint8Array(1 << 16), c = 0, i = 0, last = -1, from = -1, p = 0;
    const room = k => { if (c + k > code.length) { const q = new Uint8Array(Math.max(code.length * 2, c + k)); q.set(code); code = q; } }, num = v => { while (v > 127) { code[c++] = v & 127 | 128; v = Math.floor(v / 128); } code[c++] = v; };
    const own = () => { if (from < 0) return; room(i - from + 8); code[c++] = 0; num(i - from); code.set(o.subarray(from, i), c); c += i - from; from = -1; };
    while (i < n) {
      const pic = pics[p]; if (pic && pic.at === i) { own(); let k = -1, at = -1; for (let q = 6; q < used.length; q = q < SOURCES.length ? SOURCES.length : q + 1) { at = find(used[q].b, pic.raw); if (at >= 0) { k = q; break; } } if (k < 0) throw new Error('A picture was not found in your game files.'); room(40); code[c++] = 2; code[c++] = k; num(at); num(pic.raw.length); code[c++] = (pic.half ? 1 : 0) | (pic.G ? 2 : 0) | (pic.dxt === 1 ? 0 : 4); new DataView(code.buffer).setFloat64(c, pic.G || 0, true); c += 8; i += pic.len; p++; last = -1; continue; }
      let best = 0, bp = -1; for (const q of [last, i + 12 <= n ? tab[hash(o, i)] : -1]) { if (q < 0) continue; let s = src.length - 1; while (q < src[s].at) s--; const end = src[s].at + src[s].b.length - q; let k = 0; while (i + k < n && k < end && o[i + k] === all[q + k]) k++; if (k > best) { best = k; bp = q; } }
      if (pic) best = Math.min(best, pic.at - i);
      if (best < 12 && isTrk && i + 6 <= n && !dull(o, i)) { const q = six.get(key(o, i)); if (q !== undefined) { let k = 0; while (i + k < n && q + k < trk.length && o[i + k] === trk[q + k]) k++; if (k > best) { best = k; bp = q; } } }
      if (best >= 12 || bp === last && best >= 6 || isTrk && best >= 6 && !dull(o, i)) { own(); let s = src.length - 1; while (bp < src[s].at) s--; room(20); code[c++] = 1; code[c++] = s; num(bp - src[s].at); num(best); i += best; last = bp + best; } else { if (from < 0) from = i; i++; if (last >= 0) last++; }
    }
    own(); body.push(code.subarray(0, c)); made.push({ file: f, size: n, sha256: await sha(o), code: c });
  }
  const head = new TextEncoder().encode(JSON.stringify({ version: 1, ...info, sources: await Promise.all(used.map(async s => ({ file: s.f, size: s.b.length, sha256: await sha(s.b) }))), files: made })), out = new Uint8Array(4 + head.length + body.reduce((a, b) => a + b.length, 0)); new DataView(out.buffer).setUint32(0, head.length, true); out.set(head, 4); let at = 4 + head.length; for (const b of body) { out.set(b, at); at += b.length; } return out;
}
