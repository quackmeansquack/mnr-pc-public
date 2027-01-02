// Draws with the game's own shaders and light, so the track and the karts look as they do in a race: the programs, their settings and
// the colour table are read from the player's files (rsx.js turns them into WebGL ones), nothing of them is in here.
import { programs, vertex, fragment, LIT, REFL } from './rsx.js';
import { hashU, hash, view } from './pack.js';

/** The shaders a material can name (by the number of their name). */
const NAMES = ['DECAL', 'DECALNORM', 'DECALPAD', 'DECALPUDDLE', 'DECALSTART', 'SKCARPARTPAINT', 'NORMALMAPPED', 'SKCARPAINT', 'VYNL', 'SKSIMPLE', 'SKTVEGETATION', 'SKTVEGETATIONNCULL', 'SKTSCENERY', 'SKTSCENERYEMISSIVE', 'SIMPLE', 'SKTMODSCENERY', 'SKTSTATICMODSCENERY', 'SKTFLOORMODSCENERY', 'SKTTUNNELSCENERY', 'SKTTHIN', 'SKTBILLBOARDCARD', 'SKPANO1', 'SKPANO2', 'SKPANO3', 'SKPANO4', 'SKASPHALT', 'SKASPHALTDESERT', 'SKASPHALTEXOTIC', 'SKASPHALTJUNGLE', 'SKASPHALTSEASIDE', 'SKBRIDGEASPHALT', 'SKTERRAINSKIRT1', 'SKTERRAINSKIRT2', 'SKTERRAINSKIRT3', 'SKTERRAINSKIRT4', 'SKTERRAINSKIRT5', 'SKTERRAINSKIRT6', 'SKTERRAINSKIRT7', 'SKCARRUBBER', 'SKCARPLASTIC', 'SKCARCHROME', 'SKCARALUMINUM', 'SKCARGLASS', 'SKGLASSBALL', 'SKWINDOW', 'SKPOOL', 'SKFOUNTAIN', 'SKIN', 'CLOUD', 'CLOUDDESERT', 'CLOUDJUNGLE', 'CLOUDSEASIDE', 'SIMPLESCROLLING', 'SIMPLESCROLLINGNOATM', 'NORMALSCROLLING', 'SUPERSIMPLE', 'GROUNDCOVERINSTANCE'];
const SINGLE = /^(GROUNDCOVER|SKPANO|CLOUD|SK(SIMPLE|TMODSCENERY|WINDOW|POOL|FOUNTAIN|IN|GLASSBALL)$|SIMPLE|DECAL|NORMALSCROLLING|SUPERSIMPLE)/;
const BY = new Map(NAMES.map(n => [hash(n), n]));
/** What a settings block holds, field by field: how many numbers. */
const FIELDS = { Fresnel: { Colour: [0, 4], Power: [4, 1] }, Specular: { Colour: [0, 4], Power: [4, 1] }, SpecularDouble: { Colour: [0, 4], Power: [4, 1], Colour2: [5, 4], Power2: [9, 1] }, TextureScale: { Scale12: [0, 4], Scale34: [4, 4] }, TextureAnim: { UVSpeedAndUVNumPages: [0, 4], Flipbook: [4, 1] }, WindowLook: { }, DiffuseFull: { Colour: [0, 4] } };
/** The light of a race, in the order the game keeps it (cbTimeOfDay). */
export const LIGHTS = ['SunDirection', 'SunColour', 'SkyColour1', 'SkyColour2', 'SkyColour3', 'SunColour2', 'MieScatter', 'RayleighScatter', 'CloudParams1', 'CloudParams2', 'SkyParams1', 'SkyParams2', 'WindParams1', 'SpotPosition', 'LODDistances'];
/** What the light does as the sun sinks (its angle from straight up), blended from one to the next: scatter by air and by dust, the sun's colour and two strengths, and what goes to the clouds and the sky. */
const HOURS = [
  [.8953539, [.0003007, .0004287, .001677], [1.3244e-6, 1.05644e-6, 1.694e-7], [1, 1, 1], 19.14, 14.74, 1.1, [0, 0, 0], 1],
  [1.178097, [.000341, .0004947, .001409], [7.49e-8, 1.25404e-7, 2.0544e-7], [1, .81, .49], 21.34, 16.28, .9, [0, .074, 1], 1.07],
  [1.303761, [.000254, .0004445, .001297], [4.104e-7, 6.6804e-7, 8.094e-7], [1, .7, .45], 21.34, 17.0258, .9, [.87, .128, 0], 1.1]];
/** The light the game makes of a track's settings (D.world): what cbTimeOfDay holds in a race on it. */
export function daylight(w) {
  const h = w.sunHeight, z = w.haze, k = HOURS.findIndex(q => h <= q[0]), n = k < 0 ? HOURS[2] : HOURS[k], b = HOURS[max(k - 1, 0)], t = k > 0 ? (h - b[0]) / (n[0] - b[0]) : 1, mix = (x, y) => Array.isArray(x) ? x.map((v, i) => v + (y[i] - v) * t) : x + (y - x) * t;
  const [, air, dust, sun, s1, s2, sky, low, top] = n.map((v, i) => mix(b[i], v)), g = -.7907, phase = c => (1 - g) ** 2 / (1 + g * g - 2 * g * c) ** 1.5 * .0795775, side = phase(0), near = phase(.7071), q = min(1, .9 * z), p = q ** 1.5, dim = .75 * (1 - z) + .25;
  const at = air.map((a, i) => { const r = a * 1.428, m = dust[i] * 1.428, e = r + m, far = (1 - Math.exp(-2100 * e)) * sun[i] * s1, a90 = (m * side + r * .0596831) / e, a45 = (m * near + r * .0596831 * 1.5) / e; return [.5 * a90 * ((1 - Math.exp(-700 * e)) * sun[i] * s1 + far), .5 * far * (a90 + a45)]; });
  const lum = i => .3 * at[0][i] + .6 * at[1][i] + .1 * at[2][i], far = i => at.map(v => v[i] * (1 - z) + lum(i) * z * 1.5), m = far(0).reduce((a, v) => a + v) / 3, fade = i => far(i).map(v => (v + (m - v) * .7) * .57), s = Math.sin(h);
  return new Float32Array([s * Math.cos(w.sunTurn), s * Math.sin(w.sunTurn), Math.cos(h), 1, ...sun, s1 * dim, ...fade(0), lum(0), ...fade(1), lum(1), at[0][1], at[1][1], at[2][1], top, ...sun, s2 * dim, ...dust, g, ...air, 0,
    .42 - .05 * q, .59, .22 - .02 * p, 1.2, 3.28 * z, .9 - .493 * p, 2.2 - .76 * p, 1.24 + .047 * p, .81 - .5 * p, sky, 4 - 3.65 * p, .14 * p, ...low, 0, (w.wind || 0) / 3, .27, -.09, w.water, 0, 0, 0, 1, 0, 100, 200, 2049]);
}
const { max, min } = Math, plain = n => 'u_' + n.replace(/\W+/g, '_'), KEEP = { SunColour2: 1 };

export class Real {
  constructor(gl, get) { this.gl = gl; this.get = get; this.files = new Map(); this.made = new Map(); this.frame = {}; this.no = 0; this.slow = gl.getExtension('KHR_parallel_shader_compile'); this.waiting = 0; }
  /** The settings blocks. Rejects if the player's copy has none. */
  start() {
    return this.ready ||= this.get('/game/GLOBAL/STATEBLOCKS.BIN').then(d => {
      this.blocks = new Map(); this.usual = new Map(); this.kinds = new Map(); // (two of different kinds can have the same number)
      const v = view(d); for (let o = 0; o + 0x60 <= d.length && v.getUint32(o + 4);) {
        const n = v.getUint32(o + 4), e = o + 16 + n, l = []; for (let q = o + 0x60; q + 4 <= e; q += 4) l.push(v.getFloat32(q)); let s = ''; for (let q = o + 0x2c; d[q] && q < o + 0x50; q++) s += String.fromCharCode(d[q]); const kind = v.getUint32(o + 0x50); this.blocks.set(v.getUint32(o + 0x1c) + ' ' + kind, l); if (s.length < 35) this.kinds.set(s.slice(s.lastIndexOf('_') + 1), kind); const m = /^StateBlock\.Default_(\w+)$/.exec(s); if (m && !this.usual.has(m[1])) this.usual.set(m[1], l); o = e;
      }
      return true;
    });
  }
  /** The programs of a shader: [[vertex, fragment], ...]. */
  file(name) {
    let f = this.files.get(name); if (!f) { const q = n => this.get(`/game/SHADERS/${n}`).then(programs), pairs = l => l.reduce((a, p, i) => (i % 2 ? a[a.length - 1].push(p) : a.push([p]), a), []); f = SINGLE.test(name) ? Promise.all([q(name + '.CGV'), q(name + '.CGF')]).then(([v, p]) => [[v[0], p[0]]]) : q(name + (/^(DYNAMICTERRAIN|SKTERRAINSKIRT)[67]$/.test(name) ? '.CGF' : '.TEMPLATE')).then(pairs); /* (6 and 7: the launcher takes them out of the update) */ this.files.set(name, f); } return f;
  }
  /** What a mesh is drawn with, or null: { prog, pics, own }. x: a mesh of models.js, picture(id): its picture on the card ({ t, kind }). kind: 'inst' or 'actor'. */
  async material(x, picture, kind) {
    const name = BY.get(x.shader); if (!name) return null; await this.start(); const list = await this.file(name), have = new Map(), own = new Map(x.blocks);
    for (const t of x.textures) { const p = await picture(t.id, t.slot); if (p?.t) have.set(t.slot, p); }
    if (/^GROUND/.test(name)) { const t = x.textures.find(q => q.slot === hash('texDiffuse')), p = t && await picture(t.id, t.slot); return p?.t ? { prog: this.made.get(name) || this.made.set(name, this.plants(list[0][1])).get(name), pics: [[0, p, '_texDiffuse', '2d']], mine: [], name } : null; }
    const verge = /^SKTERRAINSKIRT(\d)/.exec(name), laid = /^DECAL/.test(name); /* (painted on: some name pictures the game doesn't have) */ const usable = n => laid || n === 'texShadow' || n === 'texLightMap' || have.has(hash(n)) || n === 'texReflection' && kind === 'actor' || n === 'texBlendMask' || verge && VERGE[n]; let best = null, score = -1;
    list.forEach(([v, f], i) => { if (!f) return; const p = f.params.filter(q => q.res >= 2048 && q.res < 2064).map(q => q.name.slice(1)); if (!p.every(usable) || f.params.some(q => /NISLighting|ProjectTextInfo/.test(q.name))) return; const s = p.length + (p.includes('texShadow') ? 3 : 0); if (s > score) { score = s; best = i; } });
    if (best === null) return null; const pair = list[best], pics = [], kinds = [];
    for (const q of pair[1].params) if (q.res >= 2048 && q.res < 2064 && q.name !== '_texShadow' && !(verge && VERGE[q.name.slice(1)])) { const t = have.get(hash(q.name.slice(1))); pics.push([q.res - 2048, t || null, q.name, t ? t.kind || '2d' : q.kind]); kinds.push(t ? t.kind || '2d' : q.kind); }
    const prog = this.program(`${name}${best}${kind}${kinds}`, pair, kind, new Map(pics.map(p => [p[0], p[3]])), verge && programs(await this.get(`/game/SHADERS/TERRAINDIFFUSE_${verge[1]}.CGF`))[0]);
    return { prog, pics, mine: [...prog.names.filter(n => /^sb/.test(n)).map(n => [plain(n), this.setting(n, own)]), ...prog.names.filter(n => x.state?.[n.slice(14)] && /^cbDecalsState\./.test(n)).map(n => [plain(n), new Float32Array(x.state[n.slice(14)])])], name: name + best };
  }
  /** One number (or four) of a material's settings. */
  setting(n, own) {
    const [, b, f] = /^sb(\w+)\[0\]\.(\w+)/.exec(n) || []; if (!b) return new Float32Array(4); const l = this.blocks.get(own.get(hash('sb' + b)) + ' ' + this.kinds.get(b)) || this.usual.get(b) || (b === 'ColourTint' ? [1, 1, 1, 0] : [1, 1, 1, 1]), [a, c] = FIELDS[b]?.[f] || [0, 4], o = new Float32Array(4); for (let i = 0; i < c; i++) o[i] = l[a + i] ?? 0; return o;
  }
  /** A program on the card; `done()` says whether it can be used yet. */
  program(key, [vp, fp], kind, kinds, soil) { let p = this.made.get(key); if (!p) this.made.set(key, p = this.build(vp, fp, kind, kinds, soil)); return p; }
  build(vp, fp, kind, kinds, soil) { // (soil: the verge of a road takes its colour, slope and shadow from the ground around it)
    const names = new Set(), at = new Map(), inner = new Map(); for (const q of vp.params) { if (q.idx < 0) continue; if (/^internal/.test(q.name)) inner.set(q.idx, `vec4(${q.def.map(num).join()})`); else at.set(q.idx, q.name); }
    const con = i => { if (inner.has(i)) return inner.get(i); const n = at.get(i); if (!n) return 'vec4(0.0)'; const m = /cbLocalTransform(Inverse)?\[0\]\.(\w+)\[(\d)\]/.exec(n); if (m) return { LocalWorld: 'lw', LocalView: 'lv', LocalProjection: 'lp', WorldLocal: 'wl' }[m[2]] + m[3]; names.add(n); return plain(n); };
    const V = vertex(vp, con), F = this.pixels(fp, names, kinds, soil ? VERGE_ : {}), B = soil && this.pixels(soil, names, null, { _texDiffuse2: UP, _texDiffuse: () => 'vec4(.5)' }).code.replace(/\bt3\b/g, 't3.zwzw'), used = [...new Set((F.code.match(/\bt\d+\b/g) || []))].map(t => +t.slice(1)), from = n => n < 2 ? n + 1 : n === 2 ? 5 : n + 4, io = q => used.map(n => `${q} vec4 t${n};`).join('');
    if (kind === 'actor') F.code = F.code.replace(/\bu_cbTimeOfDay_SunDirection\b/g, '(u_cbTimeOfDay_SunDirection*vec4(-1.,-1.,-1.,1.))'); // (karts and drivers count it from the sun, the track towards it)
    const uni = [...names].map(n => `uniform vec4 ${plain(n)};`).join('\n');
    const place = kind === 'inst' ? 'in vec4 i0,i1,i2;' : 'in vec4 bi,bw;uniform vec4 w0,w1,w2;uniform highp sampler2D bt;uniform int row;';
    const rows = kind === 'inst' ? 'vec4 a=i0,b=i1,d=i2;' : 'vec4 a=w0,b=w1,d=w2;if(row>=0){a=b=d=vec4(0.);for(int i=0;i<4;i++){float w=bw[i];if(w<=0.)continue;int k=int(bi[i]+.5)*3;a+=w*texelFetch(bt,ivec2(k,row),0);b+=w*texelFetch(bt,ivec2(k+1,row),0);d+=w*texelFetch(bt,ivec2(k+2,row),0);}}';
    const vs = `in vec3 p,n,g;in vec2 t,t1;in vec4 c;${place}uniform mat4 m,sm,vw;uniform float far_,near_;${uni}\n${io('out')}out vec3 P${soil ? ',NW' : ''};out vec4 Q;flat out vec4 W0,W1,W2,W3;\n${LIT}
void main(){${rows}vec4 v=vec4(p,1.);P=vec3(dot(a,v),dot(b,v),dot(d,v));vec3 N=vec3(dot(a.xyz,n),dot(b.xyz,n),dot(d.xyz,n));${soil ? 'NW=N;' : ''}Q=sm*vec4(P+normalize(N+vec3(0,1e-5,0))*${kind === 'inst' ? '(near_>0.?.25:.08)' : '.05'},1.);
vec4 e0=vec4(a.x,b.x,d.x,0.),e1=vec4(a.y,b.y,d.y,0.),e2=vec4(a.z,b.z,d.z,0.),e3=vec4(a.w,b.w,d.w,1.);
vec4 lw0=vec4(a.x,-d.x,b.x,0.),lw1=vec4(a.y,-d.y,b.y,0.),lw2=vec4(a.z,-d.z,b.z,0.),lw3=vec4(a.w,-d.w,b.w,1.);W0=lw0;W1=lw1;W2=lw2;W3=lw3;
${/\blp\d/.test(V.code) ? 'vec4 lp0=m*e0,lp1=m*e1,lp2=m*e2,lp3=m*e3;' : ''}${/\blv\d/.test(V.code) ? 'vec4 lv0=vw*e0,lv1=vw*e1,lv2=vw*e2,lv3=vw*e3;' : ''}${/\bwl\d/.test(V.code) ? 'mat4 iw=inverse(mat4(lw0,lw1,lw2,lw3));vec4 wl0=iw[0],wl1=iw[1],wl2=iw[2],wl3=iw[3];' : ''}
vec4 v0=${/0\.000244140625/.test(V.code) ? 'vec4(p*4096.,1.)' : 'v'},v2=vec4(n,1.),v3=c,v8=vec4(t,0.,1.),v9=vec4(t1,0.,1.),v14=${/floor\(\(v14\)/.test(V.code) ? 'vec4(floor(g*127.+127.5),1.)' : 'vec4(g,1.)'};${[...V.inputs].filter(i => ![0, 2, 3, 8, 9, 14].includes(i)).map(i => `vec4 v${i}=vec4(0.,0.,0.,1.);`).join('')}${[...new Set([0, ...V.outs, ...used.map(from)])].map(i => `vec4 o${i}=vec4(0.,0.,0.,1.);`).join('')}
${V.code}
${used.map(n => `t${n}=o${from(n)};`).join('')}gl_Position=o0;if(far_>0.)gl_Position.z=gl_Position.w*.999999;}`;
    const fs = `${io('in')}in vec3 P;in vec4 Q;flat in vec4 W0,W1,W2,W3;\n${uni}\n${SHADE}uniform float cut,al,glow,pick;uniform vec3 tint;out vec4 o;\n${F.head}${LIT}${REFL}${soil ? `in vec3 NW;vec3 NN;uniform float half_;uniform sampler2D s12,s13;vec4 grain(){vec4 k=texture(s12,vec2(P.x+half_,half_+P.z)/(2.*half_));return vec4(k.rgb*k.a,0.);}\nvec4 bare(){${B}}\nvec4 earth(){vec4 k=texture(s13,vec2(P.x+half_,half_+P.z)/(2.*half_));return vec4(mix(clamp(bare().rgb,0.,1.),k.rgb,k.a),1.);}\n` : ''}vec4 game(){${F.code}}
void main(){${soil ? `NN=${STEEP('NW')};` : ''}SHD=shade(Q);vec4 h=game();${edge('1.')}h.rgb=clamp(h.rgb,0.,1.);if(glow>0.)h.rgb=mix(h.rgb,min(DIF.rgb*1.6,vec3(1.)),glow);if(pick>0.)h.rgb=mix(h.rgb,sqrt(tint),pick);float k=(cut<0.?h.a:1.)*al;o=cut<0.||al<.99?vec4(h.rgb*k,cut<-2.5?0.:k):vec4(h.rgb,h.a);}`;
    return this.link(vs, fs, names);
  }
  /** Grass and flowers: cards that turn to the camera, sway in the wind and are lit like the ground they stand on. */
  plants(fp) {
    const names = new Set(['cbTimeOfDay.WindParams1', 'cbTimebase[0].SimTime']), u = fp.params.find(q => q.name === '_texDiffuse').res - 2048, F = this.pixels(fp, names, null, { _texNormal: UP, _texLightMap: () => 'vec4(SHD)', _texDiffuse: c => `(DIF=texture(s0,(${c}).xy))` }), uni = [...names].map(n => `uniform vec4 ${plain(n)};`).join('\n');
    return this.link(`in vec3 p,n,g;in vec2 t,t1;in vec4 c,i0,i1,i2;uniform mat4 m,sm,vw;uniform float near_;${uni}\nout vec4 t3,t4,Q;
void main(){vec3 T=vec3(i0.w,i1.w,i2.w),R=vec3(vw[0][0],vw[1][0],vw[2][0]),U=vec3(vw[0][1],vw[1][1],vw[2][1]);float s=length(vec3(i0.x,i1.x,i2.x)),h=p.z*s,T_=${plain('cbTimebase[0].SimTime')}.x;vec3 P=T+R*p.x*s+U*h;
float a=17.*T_,k=c.x*(.75+min(2.75,${plain('cbTimeOfDay.WindParams1')}.x))*h*h;P+=vec3(.0127*sin(.27*(a+P.x))+.3*cos(77.7+.07*(a-P.z)),0.,-.2*sin(.07*(27.*T_-P.z)+47.2))*k;
float D=length((vw*vec4(T,1.)).xyz);t3=vec4(t,near_>0.?clamp(1.-(D-77.)/35.,0.,1.):1.,h);t4=vec4(0.);Q=sm*vec4(T+vec3(0.,.25,0.),1.);gl_Position=m*vec4(P,1.);}`,
      `in vec4 t3,t4,Q;${uni}\n${SHADE}uniform float cut,al,pick;uniform vec3 tint;out vec4 o;uniform highp sampler2D s0;${LIT}${REFL}const vec3 NN=vec3(0.,1.,0.);vec4 game(){${F.code}}\nvoid main(){SHD=shade(Q);vec4 h=game();${edge('t3.z')}h.rgb=clamp(h.rgb,0.,1.);if(pick>0.)h.rgb=mix(h.rgb,sqrt(tint),pick);o=vec4(h.rgb,h.a);}`, names);
  }
  /** The pixel half: { head: its pictures, code }. special: own ways to read some pictures. */
  pixels(fp, names, kinds, special = {}) {
    const at = new Map(), pic = new Map(); for (const q of fp.params) { for (const e of q.emb) { const m = /cbLocalTransform\[0\]\.LocalWorld\[(\d)\]/.exec(q.name); at.set(e, m ? 'W' + m[1] : (names.add(q.name), plain(q.name))); } if (q.res >= 2048 && q.res < 2064) pic.set(q.res - 2048, q); }
    const F = fragment(fp, { val: o => at.get(o) || null, sample: (u, c, lod, bias) => {
      const n = pic.get(u)?.name || '', k = kinds?.get(u) || pic.get(u)?.kind || '2d'; if (special[n]) return special[n](c); if (n === '_texShadow') return 'vec4(SHD)'; const r = `texture${lod ? 'Lod' : ''}(s${u},(${c}).${k === '2d' ? 'xy' : 'xyz'}${lod ? ',' + lod : bias ? ',' + bias : ''})`;
      return n === '_texLightMap' ? `(${r}*vec4(vec3(SHD),1.))` : n === '_texDiffuse' ? `(DIF=${r})` : r;
    } });
    return { code: F.code, units: Object.fromEntries([...pic].map(([u, q]) => [q.name.slice(1), u])), head: [...F.units].filter(u => { const n = pic.get(u)?.name; return n !== '_texShadow' && !special[n]; }).map(u => `uniform highp ${{ '2d': 'sampler2D', cube: 'samplerCube', '3d': 'sampler3D' }[kinds?.get(u) || pic.get(u)?.kind || '2d']} s${u};`).join('') };
  }
  link(vs, fs, names, units) {
    const gl = this.gl, p = gl.createProgram(), sh = [[gl.VERTEX_SHADER, vs], [gl.FRAGMENT_SHADER, fs]].map(([t, s]) => { const h = gl.createShader(t); gl.shaderSource(h, HEAD + s); gl.compileShader(h); gl.attachShader(p, h); return h; }); ['p', 'n', 't', 'c', 'i0', 'i1', 'i2', 'bi', 'bw', 'g', 't1'].forEach((k, i) => gl.bindAttribLocation(p, i, k)); gl.linkProgram(p); this.waiting++;
    const u = {}, me = { p, id: this.made.size, units, names: [...names], no: -1, ok: null, u: k => k in u ? u[k] : u[k] = gl.getUniformLocation(p, k), done: () => {
      if (me.ok !== null) return me.ok; if (this.slow && !gl.getProgramParameter(p, this.slow.COMPLETION_STATUS_KHR)) return false; this.waiting--; me.ok = !!gl.getProgramParameter(p, gl.LINK_STATUS); if (!me.ok) { me.why = sh.map(h => gl.getShaderInfoLog(h)).join('\n') + gl.getProgramInfoLog(p); console.warn('shader', me.why.slice(0, 600)); me.src = [vs, fs]; }
      else { const was = gl.getParameter(gl.CURRENT_PROGRAM); gl.useProgram(p); for (let i = 0; i < 16; i++) { const l = gl.getUniformLocation(p, 's' + i); if (l) gl.uniform1i(l, i); } const a = gl.getUniformLocation(p, 'sh'), b = gl.getUniformLocation(p, 'bt'); if (a) gl.uniform1i(a, 15); if (b) gl.uniform1i(b, 14); me.list = me.names.filter(n => !/^sb/.test(n)).map(n => [n.replace(/^cb\w+?(\[0\])?\./, ''), me.u(plain(n))]).filter(q => q[1]); gl.useProgram(was); /* (it can become ready in the middle of a picture) */ } return me.ok;
    } }; return me;
  }
  /** What stays the same for one picture: the light (15 x 4 numbers), the camera in the game's axes and the time. thin: less haze than in a race, for a look from far above. */
  light(tod, eye, now, thin = 1) {
    const f = this.frame; this.no++; LIGHTS.forEach((n, i) => f[n] = tod.subarray(4 * i, 4 * i + 4)); if (thin < 1) for (const n of ['MieScatter', 'RayleighScatter']) f[n] = f[n].map((v, i) => i < 3 ? v * thin : v); f.CameraPosition = [eye[0], -eye[2], eye[1], 1]; f.SimTime = [now, now, now, now]; f.Glowdata = f.ShadCover = f.FaceReverse = f.Diffuse1 = f.Diffuse2 = f.Diffuse3 = [1, 1, 1, 1];
  }
  /** Makes a program the one in use and gives it what it needs once a picture. set(p): the matrices. */
  use(p, set) { const gl = this.gl; gl.useProgram(p.p); if (p.no === this.no) return; p.no = this.no; set(p); for (const [n, l] of p.list) { const v = this.frame[n]; if (v) gl.uniform4fv(l, v); } }
  mine(m, white) { const gl = this.gl, p = m.prog; for (const [n, v] of m.mine) { const l = p.u(n); if (l) gl.uniform4fv(l, v); } for (const [u, t, n, k] of m.pics) { gl.activeTexture(gl.TEXTURE0 + u); gl.bindTexture(k === 'cube' ? gl.TEXTURE_CUBE_MAP : gl.TEXTURE_2D, t ? t.t : white(k, n)); } }

  // ---- the ground ----
  /** The ground of a theme: its colour from TERRAINDIFFUSE_n, its light and grain from DYNAMICTERRAINn. body: the editor's own lines over it, tail: declarations. */
  async ground(theme, vs, tail, body) {
    await this.start(); const n = theme >= 1 && theme <= 7 ? theme : theme === 99 ? 3 : 1 /* (the ModSpot lies on the seaside's sand) */, [list, [col]] = await Promise.all([this.file('DYNAMICTERRAIN' + n), this.get(`/game/SHADERS/TERRAINDIFFUSE_${n}.CGF`).then(programs)]), names = new Set(), up = UP;
    const pair = list.find(([, f]) => f && !f.params.some(q => /texNormalMap|texProjected|cursor/i.test(q.name))) || list[0], F = this.pixels(pair[1], names, null, { _texDiffuse: () => 'earth()', _texDiffuse2: up, _texAmbient: () => 'grain()', _texLightMap: () => 'vec4(SHD)', _texBump: c => `texture(gd,(${c}).xy)`, _texSpecular2: c => `texture(cl,(${c}).xy)`, _texEnvMap: c => `texture(ev,(${c}).xy)` }), B = this.pixels(col, names, null, { _texDiffuse2: up, _texDiffuse: () => 'vec4(.5)' });
    const at = new Map(), inner = new Map(); for (const q of pair[0].params) { if (q.idx < 0) continue; if (/^internal/.test(q.name)) inner.set(q.idx, `vec4(${q.def.map(num).join()})`); else at.set(q.idx, q.name); }
    const con = i => { if (inner.has(i)) return inner.get(i); const k = at.get(i), m = k && /cbLocalTransform\[0\]\.(\w+)\[(\d)\]/.exec(k); if (!k) return 'vec4(0.0)'; if (m) return { LocalWorld: 'lw', LocalView: 'lv', LocalProjection: 'lp' }[m[1]] + m[2]; names.add(k); return plain(k); }, V = vertex(pair[0], con), used = [...new Set(((F.code + B.code).match(/\bt\d+\b/g) || []))].map(t => +t.slice(1)), from = k => k < 2 ? k + 1 : k === 2 ? 5 : k + 4, io = q => used.map(k => `${q} vec4 t${k};`).join(''), uni = [...names].map(k => `uniform vec4 ${plain(k)};`).join('\n');
    return this.link(`${vs.head}${uni}\n${io('out')}${LIT}\nvoid main(){${vs.body}float S_=2.*half_;vec4 lw0=vec4(S_,0.,0.,0.),lw1=vec4(0.,S_,0.,0.),lw2=vec4(0.,0.,1.,0.),lw3=vec4(-half_,-half_,0.,1.),lp0=m*vec4(S_,0.,0.,0.),lp1=m*vec4(0.,0.,-S_,0.),lp2=m*vec4(0.,1.,0.,0.),lp3=m*vec4(-half_,0.,half_,1.),lv0=lw0,lv1=lw1,lv2=lw2,lv3=lw3;
vec4 v0=vec4(P.y,0.,0.,1.),v8=vec4((P.x+half_)/S_,(half_-P.z)/S_,0.,1.);${[...V.inputs].filter(i => i !== 0 && i !== 8).map(i => `vec4 v${i}=vec4(0.,0.,0.,1.);`).join('')}${[...new Set([0, ...V.outs, ...used.map(from)])].map(i => `vec4 o${i}=vec4(0.,0.,0.,1.);`).join('')}\n${V.code}\n${used.map(k => `t${k}=o${from(k)};`).join('')}gl_Position=o0;}`,
      `${io('in')}${uni}\n${SHADE}${tail}uniform vec4 sea;uniform float seaY;out vec4 o;vec3 NN;${LIT}${REFL}vec4 bare(){${B.code}}\nvec4 earth(){vec4 k=texture(cm,vec2(P.x+half_,half_+P.z)/(2.*half_));return vec4(mix(clamp(bare().rgb,0.,1.),k.rgb,k.a),1.);}\nvec4 grain(){vec4 k=texture(dm,vec2(P.x+half_,half_+P.z)/(2.*half_));return vec4(k.rgb*k.a,0.);}\nvec4 game(){${F.code}}\nvoid main(){${body.first}NN=${STEEP('N')};SHD=shade(Q);vec4 h=game();vec3 c=clamp(h.rgb,0.,1.);if(sea.w>0.&&P.y<seaY)c=mix(c,sea.rgb*mix(.55,1.,SHD),1.-exp((P.y-seaY)*sea.w));/* (frozen water: the ground shows through where it is shallow) */${body.last}o=vec4(c,h.a);}`, names);
  }
  // ---- the finished picture ----
  async post() {
    await this.start(); const one = n => this.get(`/game/SHADERS/${n}.CGF`).then(d => programs(d)[0]), [b, g, f] = await Promise.all(['POST_BLURANDCONTRAST', 'GAUSSBLUR3X3', 'POST_03'].map(one)), quad = 'out vec2 uv;void main(){vec2 q=vec2(gl_VertexID==1?3.:-1.,gl_VertexID==2?3.:-1.);uv=q*.5+.5;gl_Position=vec4(q,0.,1.);}';
    const make = (p, special) => { const names = new Set(), F = this.pixels(p, names, null, special); return this.link(quad, `in vec2 uv;vec4 DIF;out vec4 o;uniform vec2 nf;uniform highp sampler2D dz;\n${[...names].map(n => `uniform vec4 ${plain(n)};`).join('')}${F.head}${LIT}${REFL}
vec4 deep(vec2 c){float z=texture(dz,c).r*2.-1.,l=2.*nf.x*nf.y/(nf.y+nf.x-z*(nf.y-nf.x)),d=clamp(((2046.-409.2/max(l,.11))/2045.8+1.)*.5,0.,.9999999)*256.;float a=floor(d),b=floor(fract(d)*256.);return vec4(a/255.,b/255.,0.,1.);}
vec4 game(){vec4 t3=vec4(uv,0.,1.),t4=t3,t0=vec4(1.),t1=t0;${F.code}}void main(){o=vec4(clamp(game().rgb,0.,1.),1.);}`, names, F.units); };
    const dn = [...b.params].find(q => q.name === '_texDiffuse2' && q.res === 2048); this.passes = { glow: make(b, dn ? { _texDiffuse2: c => `deep((${c}).xy)` } : {}), blur: make(g), last: make(f) }; return this.passes;
  }
}
/** Leaves, fences: the edge of what is cut out of a picture, over about one pixel (the card blends it by how much of the pixel is covered). */
const edge = fade => `float fa=max(fwidth(DIF.a),1e-3);if(cut>0.){h.a=clamp((DIF.a*${fade}-cut)/fa+.5,0.,1.);if(h.a<=0.)discard;}`;
/** Pictures the game makes of the ground when a track loads, and what stands in for them here. */
/** The game's own picture of the ground's slopes makes them steeper than they are: it counts a height map of 200 m, 512 points wide, as if both were the same. */
const STEEP = n => `normalize(${n}*vec3(half_/200.,1.,half_/200.))`;
const UP = () => 'vec4(.5+vec3(-.5,.5,.5)*vec3(NN.x,-NN.z,NN.y),1.)', VERGE = { texNormal: UP, texDiffuse2: () => 'earth()', texLightMap: () => 'vec4(SHD)', texDetailMap: () => 'grain()' }, VERGE_ = Object.fromEntries(Object.entries(VERGE).map(([k, f]) => ['_' + k, f]));
const num = v => { const s = String(v); return /[.e]/.test(s) ? s : s + '.0'; };
const HEAD = '#version 300 es\nprecision highp float;precision highp int;precision highp sampler2DShadow;precision highp sampler2D;precision highp samplerCube;precision highp sampler3D;\n';
const SHADE = `uniform sampler2DShadow sh;uniform float near_;float SHD=1.;vec4 DIF=vec4(1.);
float shade(vec4 Q){vec3 q=Q.xyz*.5+.5;if(q.x<=0.||q.x>=1.||q.y<=0.||q.y>=1.||q.z>=1.)return 1.;float s=0.;for(int i=0;i<9;i++)s+=texture(sh,vec3(q.xy+vec2(float(i%3-1),float(i/3-1))/2048.,q.z-.0014+.00133*abs(near_)));return s/9.;}\n`;
export { hashU };
