// The game's own shaders, read from the player's shader files (DATA/SHADERS) and turned into WebGL 2 ones, so a replay
// is lit and coloured by the same programs as the race. The decoding follows re/recomp/rsx_shader.c and rsx_glsl.c.
const TEXT = new TextDecoder('latin1'), SW = 'xyzw';

/** The programs of a shader file, in order: { vp, size, params: [{ name, res, idx, emb, def }], words }. (emb: where a fragment program has the value written into it, in bytes) */
export function programs(d) {
  const v = new DataView(d.buffer, d.byteOffset, d.byteLength), u = o => v.getUint32(o), out = [], str = o => { let e = o; while (d[e]) e++; return TEXT.decode(d.subarray(o, e)); };
  for (let b = 0; b + 32 < d.length; b++) {
    if (d[b] || d[b + 1] || d[b + 2] !== 0x1b || (d[b + 3] !== 0x5b && d[b + 3] !== 0x5c) || u(b + 4) !== 6) continue;
    const vp = d[b + 3] === 0x5b, n = u(b + 12), at = u(b + 16), size = u(b + 24), code = u(b + 28), params = []; if (n > 2000 || b + code + size > d.length) continue;
    for (let i = 0; i < n; i++) {
      const p = b + at + 48 * i, [, res, , ri, nm, dv, ec, , , , ref] = Array.from({ length: 12 }, (_, k) => u(p + 4 * k)); if (!ref) continue;
      const name = str(b + nm); params.push({ name, kind: name === '_texColourCube' ? '3d' : '2d', res, idx: ri < 0x80000000 ? ri : -1, emb: ec ? Array.from({ length: u(b + ec) }, (_, k) => u(b + ec + 4 + 4 * k)) : [], def: dv ? [0, 1, 2, 3].map(k => v.getFloat32(b + dv + 4 * k)) : null });
    }
    const words = new Uint32Array(size / 4); for (let i = 0; i < words.length; i++) { const w = u(b + code + 4 * i); words[i] = vp ? w : (w >>> 16 | w << 16) >>> 0; } out.push({ vp, size, params, words }); b += code + size - 1;
  }
  return out;
}

const bits = (w, lo, n) => w >>> lo & (1 << n) - 1, num = v => { if (!isFinite(v)) return v > 0 ? '3.4e38' : v < 0 ? '-3.4e38' : '0.0'; const s = String(v); return /[.e]/.test(s) ? s : s + '.0'; };
const own = (s, re) => [...new Set(s.match(re) || [])].map(n => `vec4 ${n}=vec4(0.0);`).join('');
const CMP = ['false', '<', '==', '<=', '>', '!=', '>=', 'true'];

/** A vertex program as the body of a function: reads `v0..v15`, writes `o0..o16`, constants by `con(index)`. { code, inputs, consts, reach, outs } */
export function vertex(p, con) {
  const w = p.words, inputs = new Set(), consts = new Set(); let s = '', reach = false;
  const src = (x, abs, ii, ci, ind) => { const t = bits(x, 0, 2), z = [14, 12, 10, 8].map(k => SW[bits(x, k, 2)]).join(''); let r = 'vec4(0.0)'; if (t === 1) r = `r${bits(x, 2, 6) % 48}`; else if (t === 2) { inputs.add(ii); r = 'v' + ii; } else if (t === 3) { if (ind) { reach = true; r = `far(${ind}+${ci})`; } else { consts.add(ci); r = con(ci); } } return `${bits(x, 16, 1) ? '-' : ''}${abs ? 'abs' : ''}(${r}).${z}`; };
  for (let i = 0; i + 3 < w.length; i += 4) {
    const [a, b, c, d] = [w[i], w[i + 1], w[i + 2], w[i + 3]], ii = bits(b, 8, 4), ci = bits(b, 12, 10), vo = bits(b, 22, 5), so = b >>> 27, ind = bits(d, 1, 1) ? `a${bits(a, 24, 1)}.${SW[bits(a, 0, 2)]}` : '';
    const S = [src(bits(b, 0, 8) << 9 | bits(c, 23, 9), bits(a, 21, 1), ii, ci, ind), src(bits(c, 6, 17), bits(a, 22, 1), ii, ci, ind), src(bits(c, 0, 6) << 11 | d >>> 21, bits(a, 23, 1), ii, ci, ind)].map(q => () => q), [A, B, C] = S.map(f => f());
    const cond = bits(a, 10, 3), test = bits(a, 13, 1), cz = [8, 6, 4, 2].map(k => SW[bits(a, k, 2)]), cr = 'cc' + bits(a, 25, 1), upd = bits(a, 14, 1) | bits(a, 29, 1), res = bits(a, 30, 1), out = bits(d, 2, 5);
    const put = (dst, val, mask) => { for (let k = 0; k < 4; k++) if (mask >> 3 - k & 1) s += `${test ? `if(${cond === 0 ? 'false' : cond === 7 ? 'true' : `${cr}.${cz[k]}${CMP[cond]}0.0`})` : ''}${dst}.${SW[k]}=${val}.${SW[k]};`; };
    if (so >= 8 && so <= 12 || so >= 17) throw new Error('branch'); const vm = bits(d, 13, 4), sm = bits(d, 17, 4);
    if (vo) {
      const e = [0, A, `(${A})*(${B})`, `(${A})+(${C})`, `(${A})*(${B})+(${C})`, `vec4(dot((${A}).xyz,(${B}).xyz))`, `vec4(dot((${A}).xyz,(${B}).xyz)+(${B}).w)`, `vec4(dot(${A},${B}))`, `vec4(1.0,(${A}).y*(${B}).y,(${A}).z,(${B}).w)`, `min(${A},${B})`, `max(${A},${B})`, `vec4(lessThan(${A},${B}))`, `vec4(greaterThanEqual(${A},${B}))`, `floor(${A})`, `fract(${A})`, `floor(${A})`, `vec4(equal(${A},${B}))`, 'vec4(0.0)', `vec4(greaterThan(${A},${B}))`, `vec4(lessThanEqual(${A},${B}))`, `vec4(notEqual(${A},${B}))`, 'vec4(1.0)', `sign(${A})`][vo] || 'vec4(0.0)';
      s += `vt=${e};`; if (bits(a, 26, 1) && vo !== 13) s += 'vt=clamp(vt,0.0,1.0);';
    }
    if (so) {
      const x = `(${C}).x`, e = { 1: `vec4(${x})`, 2: `vec4(1.0/${x})`, 3: `vec4(${x}>0.0?clamp(1.0/${x},5.42101e-20,1.884467e19):clamp(1.0/${x},-1.884467e19,-5.42101e-20))`, 4: `vec4(inversesqrt(abs(${x})))`, 5: `vec4(exp2(floor(${x})),fract(${x}),exp2(${x}),1.0)`, 6: `vec4(floor(log2(abs(${x}))),abs(${x})/exp2(floor(log2(abs(${x})))),log2(abs(${x})),1.0)`, 7: `lit_(${C})`, 13: `vec4(log2(abs(${x})))`, 14: `vec4(exp2(${x}))`, 15: `vec4(sin(${x}))`, 16: `vec4(cos(${x}))` }[so] || 'vec4(0.0)'; s += `st=${e};`;
    }
    if (vo === 13) { for (let k = 0; k < 4; k++) if (vm >> 3 - k & 1) s += `a${bits(a, 24, 1)}.${SW[k]}=int(vt.${SW[k]});`; }
    else if (vo) { if (bits(a, 15, 6) !== 63) put(`r${bits(a, 15, 6) % 48}`, 'vt', vm); if (res && out !== 31) put(`o${out}`, 'vt', vm); if (upd) put(cr, 'vt', vm); }
    if (so) { if (bits(d, 7, 6) !== 63) put(`r${bits(d, 7, 6) % 48}`, 'st', sm); if (!res && out !== 31) put(`o${out}`, 'st', sm); }
    s += '\n'; if (d & 1) break;
  }
  return { code: `${own(s, /\br\d+\b/g)}ivec4 a0=ivec4(0),a1=ivec4(0);vec4 cc0=vec4(0.0),cc1=vec4(0.0),vt=vec4(0.0),st=vec4(0.0);\n${s}`, inputs, consts, reach, outs: new Set((s.match(/\bo\d+\b/g) || []).map(x => +x.slice(1))) };
}
export const LIT = 'vec4 lit_(vec4 l){return vec4(1.0,max(l.x,0.0),l.x>0.0?pow(max(l.y,0.0),clamp(l.w,-127.9961,127.9961)):0.0,1.0);}\n';

/** A fragment program as a function `vec4 game(...)`'s body: inputs `t0..t12` (the vertex program's o1, o2, o5, o7..o16) and `wpos`, pictures `tex(unit, kind, uv)`, values written into it by
    `val(byte offset)`: a GLSL expression or null for the one in the file. { code, units } */
export function fragment(p, { val, sample }) {
  const w = p.words, L = []; const f32 = new Float32Array(1), u32 = new Uint32Array(f32.buffer), units = new Set(); let s = '', loops = 0;
  for (let i = 0; i + 3 < w.length;) { const [d, a, b, c] = [w[i], w[i + 1], w[i + 2], w[i + 3]], op = bits(d, 24, 6) | (b >>> 31) << 6, x = { at: 4 * i, d, a, b, c, op, k: null }; i += 4; if (!(op & 64) && [a, b, c].some(q => (q & 3) === 2)) { const at = 4 * i, l = val && val(at); x.k = l || `vec4(${[0, 1, 2, 3].map(k => { u32[0] = w[i + k]; return num(f32[0]); }).join()})`; i += 4; } L.push(x); if (d & 1) break; }
  const IN = ['wpos', 't0', 't1', 't2', 't3', 't4', 't5', 't6', 't7', 't8', 't9', 't10', 't11', 't12', 'vec4(gl_FrontFacing?1.0:-1.0,0.0,0.0,0.0)', 'vec4(0.0)'], open = [];
  const end = 'H0'; const whole = L.some(x => !(x.op & 64) && !bits(x.d, 30, 1) && !bits(x.d, 7, 1) && bits(x.d, 1, 6) === 0), halves = L.some(x => !(x.op & 64) && !bits(x.d, 30, 1) && bits(x.d, 7, 1) && bits(x.d, 1, 6) === 0), last = halves || !whole ? end : 'R0';
  for (const x of L) {
    const { d, a, b, c, op } = x; while (open.length && open[open.length - 1].end <= x.at) { s += '}\n'; open.pop(); } const top = open[open.length - 1]; if (top && top.other === x.at && top.other < top.end) { s += '}else{\n'; top.other = -1; }
    const lt = bits(a, 18, 1), eq = bits(a, 19, 1), gt = bits(a, 20, 1), cc = k => { if (lt && eq && gt) return 'true'; const q = `cc${a >>> 31}.${SW[bits(a, 21 + 2 * k, 2)]}`, l = [lt && q + '<0.0', eq && q + '==0.0', gt && q + '>0.0'].filter(Boolean); return l.length ? `(${l.join('||')})` : 'false'; };
    if (op & 64) {
      const other = (b & 0x7fffffff) * 4, stop = (c & 0x7fffffff) * 4;
      if (op === 0x42) { s += `if(${cc(0)}){\n`; open.push({ other, end: stop }); } else if (op === 0x43 || op === 0x44) { s += `for(int l${loops}=0;l${loops}<${bits(b, 19, 8)};l${loops}++){\n`; loops++; open.push({ other: -1, end: stop }); } else if (op === 0x40) s += `if(${cc(0)})break;\n`; else if (op === 0x45) s += `if(${cc(0)})return ${last};\n`; else throw new Error('call'); continue;
    }
    const inp = bits(d, 13, 4), src = (q, n) => {
      const t = q & 3, half = bits(q, 8, 1); let e = t === 0 ? `${half ? 'H' : 'R'}${bits(q, 2, 6) % 48}` : t === 1 ? IN[inp] : t === 2 ? x.k : 'vec4(0.0)', pr = bits(b, 19 + 3 * n, 3); const colour = t === 1 && (inp === 1 || inp === 2); if (colour || t === 1 && inp >= 14 || t === 0 && half && pr === 1) pr = 0;
      e = `(${e}).${[9, 11, 13, 15].map(k => SW[bits(q, k, 2)]).join('')}`; if (colour || pr === 4) e = `clamp(${e},0.0,1.0)`; if (bits(q, n ? 18 : 29, 1)) e = `abs(${e})`; if (pr === 2) e = `clamp(${e},-2.0,2.0)`; else if (pr === 3) e = `clamp(${e},-1.0,1.0)`; return bits(q, 17, 1) ? '-' + e : e;
    };
    let A = src(a, 0), B = src(b, 1), C = src(c, 2), e, write = true; if (bits(d, 21, 1)) A = `(2.0*(${A})-1.0)`; const X = `(${A}).x`, u = bits(d, 17, 4);
    switch (op) {
      case 0: case 0x3d: case 0x3e: continue;
      case 1: e = A; break; case 2: e = `(${A})*(${B})`; break; case 3: e = `(${A})+(${B})`; break; case 4: e = `(${A})*(${B})+(${C})`; break; case 5: e = `vec4(dot((${A}).xyz,(${B}).xyz))`; break; case 6: e = `vec4(dot(${A},${B}))`; break; case 7: e = `vec4(1.0,(${A}).y*(${B}).y,(${A}).z,(${B}).w)`; break;
      case 8: e = `min(${A},${B})`; break; case 9: e = `max(${A},${B})`; break; case 0xa: e = `vec4(lessThan(${A},${B}))`; break; case 0xb: e = `vec4(greaterThanEqual(${A},${B}))`; break; case 0xc: e = `vec4(lessThanEqual(${A},${B}))`; break; case 0xd: e = `vec4(greaterThan(${A},${B}))`; break; case 0xe: e = `vec4(notEqual(${A},${B}))`; break; case 0xf: e = `vec4(equal(${A},${B}))`; break;
      case 0x10: e = `fract(${A})`; break; case 0x11: e = `floor(${A})`; break; case 0x12: s += `if(${[0, 1, 2, 3].map(cc).join('||')})discard;\n`; continue; case 0x15: e = `dFdx(${A})`; break; case 0x16: e = `(-dFdy(${A}))`; break; // (the game's rows go down)
      case 0x17: case 0x18: case 0x19: case 0x2f: case 0x31: units.add(u); e = sample(u, op === 0x18 ? `vec4((${A}).xyz/(${A}).w,1.0)` : A, op === 0x2f ? `(${B}).x` : null, op === 0x31 ? `(${A}).w` : null); break;
      case 0x1a: e = `vec4(1.0/${X})`; break; case 0x1b: e = `vec4(inversesqrt(abs(${X})))`; break; case 0x1c: e = `vec4(exp2(${X}))`; break; case 0x1d: e = `vec4(log2(max(${X},0.0)))`; break; case 0x1e: e = `lit_(${A})`; break; case 0x1f: e = `mix(${C},${B},${A})`; break; case 0x20: e = 'vec4(1.0)'; break; case 0x21: e = 'vec4(0.0)'; break; case 0x22: e = `vec4(cos(${X}))`; break; case 0x23: e = `vec4(sin(${X}))`; break; case 0x26: e = `vec4(pow(${X},(${B}).x))`; break;
      case 0x2e: e = `vec4(dot((${A}).xy,(${B}).xy)+(${C}).z)`; break; case 0x36: e = `refl_(${A},${B})`; break; case 0x38: e = `vec4(dot((${A}).xy,(${B}).xy))`; break; case 0x39: e = `vec4(normalize((${A}).xyz),(${A}).w)`; break; case 0x3a: e = `(${A})/(${B}).x`; break; case 0x3b: e = `(${A})/sqrt((${B}).x)`; break; default: e = A;
    }
    const scale = bits(b, 28, 3), prec = bits(d, 22, 2), none = bits(d, 30, 1), set = bits(d, 8, 1), mask = [9, 10, 11, 12].map((k, i) => bits(d, k, 1) ? SW[i] : '').join(''), dst = `${bits(d, 7, 1) ? 'H' : 'R'}${bits(d, 1, 6) % 48}`, to = `cc${bits(a, 30, 1)}`; if (!mask) continue;
    s += `t=${e};`; if (scale) s += `t*=${['1.0', '2.0', '4.0', '8.0', '1.0', '0.5', '0.25', '0.125'][scale]};`; if (d >>> 31) s += 't=clamp(t,0.0,1.0);'; else if (prec >= 2) s += 't=clamp(t,-2.0,2.0);';
    if (lt && eq && gt) s += `${set ? `${to}.${mask}=t.${mask};` : ''}${none ? '' : `${dst}.${mask}=t.${mask};`}`; else for (const k of mask) s += `if(${cc(SW.indexOf(k))}){${set ? `${to}.${k}=t.${k};` : ''}${none ? '' : `${dst}.${k}=t.${k};`}}`; s += '\n';
  }
  while (open.length) { s += '}\n'; open.pop(); }
  s += `return ${last};`; return { code: `${own(s, /\b[RH]\d+\b/g)}vec4 cc0=vec4(0.0),cc1=vec4(0.0),t;\n${s}`, units, last };
}
export const REFL = 'vec4 refl_(vec4 a,vec4 n){float d=dot(a.xyz,n.xyz),l=dot(n.xyz,n.xyz);return vec4(a.xyz-(l!=0.0?2.0*d/l:0.0)*n.xyz,a.w);}\n';
