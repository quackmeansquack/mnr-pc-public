// Low-level formats of the game's track files: name hashes, checksums and the packed container.
// Everything in the files is big-endian.

const T32 = new Uint32Array(256);
for (let i = 0; i < 256; i++) { let c = i << 24; for (let k = 0; k < 8; k++) c = c & 0x80000000 ? (c << 1) ^ 0x04C11DB7 : c << 1; T32[i] = c >>> 0; }

/** CRC-32, most significant bit first, start value all ones, not inverted: the game's id for a name. */
export function crc32(bytes) { let c = 0xFFFFFFFF; for (let i = 0; i < bytes.length; i++) c = (c << 8) ^ T32[(c >>> 24) ^ bytes[i]]; return c >>> 0; }
const ascii = s => { const b = new Uint8Array(s.length); for (let i = 0; i < s.length; i++) b[i] = s.charCodeAt(i) & 255; return b; };
/** Id of a name as it is written. */
export const hash = s => crc32(ascii(s));
/** Id of a name where capitals do not matter (parts, objects). */
export const hashU = s => crc32(ascii(s.toUpperCase()));

// CRC-64 (Jones, reflected, start value all ones), kept in two halves
const HI = new Uint32Array(256), LO = new Uint32Array(256);
for (let i = 0; i < 256; i++) {
  let h = 0, l = i;
  for (let k = 0; k < 8; k++) { const b = l & 1; l = (l >>> 1) | (h << 31); h >>>= 1; if (b) { h ^= 0x95AC9329; l ^= 0xAC4BC9B5; } }
  HI[i] = h >>> 0; LO[i] = l >>> 0;
}
/** Returns [high, low]. */
export function crc64(bytes) {
  let h = 0xFFFFFFFF, l = 0xFFFFFFFF;
  for (let i = 0; i < bytes.length; i++) { const t = (l ^ bytes[i]) & 255; l = ((l >>> 8) | (h << 24)) ^ LO[t]; h = (h >>> 8) ^ HI[t]; }
  return [h >>> 0, l >>> 0];
}

export const view = b => new DataView(b.buffer, b.byteOffset, b.byteLength);

/** Unpacks a "QCMP" file. Files that are not packed are returned as they are. */
export function unpack(b) {
  const v = view(b); if (b.length < 0x40 || v.getUint32(0) !== 0x51434D50) return b;
  const head = v.getUint32(8), n = v.getUint32(0x1C), o = new Uint8Array(n), RL = new Int32Array(32), RF = new Int32Array(32);
  let i = head, p = 0, h = 0;
  while (i < b.length && p < n) {
    const c = b[i++];
    if (c < 32) { const e = Math.min(c + 1, n - p); for (let k = 0; k < e; k++) o[p + k] = b[i + k]; p += c + 1; i += c + 1; continue; }
    let l = c >> 5, f;
    if (l === 1) { l = RL[c & 31]; f = RF[c & 31]; }
    else { f = (c & 31) << 8 | b[i++]; if (l === 7) l = b[i++]; l++; RL[h] = l; RF[h] = f; h = (h + 1) & 31; }
    if (f < 1 || f > p) throw new Error('The packed data is damaged.');
    for (const e = Math.min(p + l, n); p < e; p++) o[p] = o[p - f];
  }
  if (p !== n) throw new Error('The packed data is cut off.');
  return o;
}

function lzf(d) {
  const n = d.length, o = new Uint8Array(n + (n >> 4) + 64), H = new Int32Array(65536).fill(-1); let q = 0, i = 0, lit = 0;
  const key = p => { const x = d[p] << 16 | d[p + 1] << 8 | d[p + 2]; return (Math.imul(x, 0x9E3779B1) >>> 16); };
  const flush = e => { while (lit < e) { const k = Math.min(32, e - lit); o[q++] = k - 1; o.set(d.subarray(lit, lit + k), q); q += k; lit += k; } };
  while (i < n) {
    let L = 0, p = -1;
    if (i + 2 < n) { const k = key(i); p = H[k]; H[k] = i; if (p >= 0 && i - p < 8192) while (L < 252 && i + L < n && d[p + L] === d[i + L]) L++; }
    if (L >= 3) {
      flush(i); const f = i - p, l = L - 1;
      if (l < 7) { o[q++] = l << 5 | f >> 8; o[q++] = f & 255; } else { o[q++] = 0xE0 | f >> 8; o[q++] = f & 255; o[q++] = l; }
      for (let k = i + 1; k < i + L && k + 2 < n; k++) H[key(k)] = k;
      i += L; lit = i;
    } else i++;
  }
  flush(n); return o.slice(0, q);
}
/** How far the output runs ahead of the input when the game unpacks in place. */
function room(z, n) {
  let i = 0, o = 0, m = 0, h = 0; const H = new Int32Array(32);
  while (i < z.length && o < n) {
    const s = i, c = z[i++]; let L;
    if (c < 32) { L = c + 1; i += L; } else { let l = c >> 5; if (l === 1) L = H[c & 31]; else { i++; if (l === 7) l = z[i++]; L = l + 1; H[h] = L; h = (h + 1) & 31; } }
    o += L; m = Math.max(m, (o - n) - (s - z.length));
  }
  return m;
}
/** Packs data the way the game expects. `like` is the header (0x40 bytes) of a track file to take the fixed parts from. */
export function pack(d, like) {
  const z = lzf(d), f = new Uint8Array(0x40 + z.length); f.set(like.subarray(0, 0x40)); f.set(z, 0x40);
  const v = view(f), [h, l] = crc64(d);
  v.setUint32(0x0C, room(z, d.length) + 8); v.setUint32(0x10, 0); v.setUint32(0x14, f.length); v.setUint32(0x18, 0); v.setUint32(0x1C, d.length); v.setUint32(0x20, h); v.setUint32(0x24, l);
  return f;
}

/** Walks a flat list of records: 16 bytes of header (id, size, size, 0), then the data. */
export function* records(b) {
  const v = view(b); let o = 0;
  while (o + 16 <= b.length) { const id = v.getUint32(o), n = v.getUint32(o + 4); if (n > b.length - o - 16) throw new Error('The file ends in the middle of a record.'); yield { id, at: o, data: b.subarray(o + 16, o + 16 + n) }; o += 16 + n; }
}
export function join(list) {
  let n = 0; for (const r of list) n += 16 + r.data.length;
  const b = new Uint8Array(n), v = view(b); let o = 0;
  for (const r of list) { v.setUint32(o, r.id); v.setUint32(o + 4, r.data.length); v.setUint32(o + 8, r.data.length); b.set(r.data, o + 16); o += 16 + r.data.length; }
  return b;
}
const F16 = new DataView(new ArrayBuffer(4));
export function half(h) { const s = h & 0x8000 ? -1 : 1, e = h >> 10 & 31, m = h & 1023; return e === 0 ? s * m * 2 ** -24 : e === 31 ? (m ? NaN : s * Infinity) : s * (1 + m / 1024) * 2 ** (e - 15); }
export function toHalf(x) {
  F16.setFloat32(0, x); const b = F16.getUint32(0), s = b >>> 16 & 0x8000; let e = (b >>> 23 & 255) - 112, m = b & 0x7FFFFF;
  if (e >= 31) return s | 0x7BFF; if (e <= 0) { if (e < -10) return s; m = (m | 0x800000) >> (1 - e); return s | (m + 0x1000 >> 13); }
  const r = m + 0x1000 >> 13; return (s | e << 10) + r;
}
