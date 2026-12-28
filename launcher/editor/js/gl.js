// Draws the track with the game's own models. WebGL 2, no libraries. Game axes are turned here: x, z up, y becomes x, y up, -z.
import { unpackDxt } from './models.js';
const { hypot, tan, max, min } = Math;
export const mul = (a, b) => { const o = new Float32Array(16); for (let c = 0; c < 4; c++) for (let r = 0; r < 4; r++) o[c * 4 + r] = a[r] * b[c * 4] + a[r + 4] * b[c * 4 + 1] + a[r + 8] * b[c * 4 + 2] + a[r + 12] * b[c * 4 + 3]; return o; };
export const norm = a => { const l = hypot(...a) || 1; return a.map(v => v / l); }, cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]], dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
export function look(e, t) { const f = norm([t[0] - e[0], t[1] - e[1], t[2] - e[2]]), r = norm(cross(f, [0, 1, 0])), u = cross(r, f); return { f, r, u, m: new Float32Array([r[0], u[0], -f[0], 0, r[1], u[1], -f[1], 0, r[2], u[2], -f[2], 0, -dot(r, e), -dot(u, e), dot(f, e), 1]) }; }
const persp = (fy, as, n, f, ox = 0) => { const t = 1 / tan(fy / 2); return new Float32Array([t / as, 0, 0, 0, 0, t, 0, 0, ox, 0, (f + n) / (n - f), -1, 0, 0, 2 * f * n / (n - f), 0]); };
const ortho = (r, n, f) => new Float32Array([1 / r, 0, 0, 0, 0, 1 / r, 0, 0, 0, 0, -2 / (f - n), 0, 0, 0, -(f + n) / (f - n), 1]);
const SH = 2048, HEAD = '#version 300 es\nprecision highp float;precision highp int;precision highp sampler2DShadow;precision highp sampler2D;';
const NOISE = `float h1(vec2 p){p=fract(p*vec2(.1031,.1030));p+=dot(p,p.yx+33.33);return fract((p.x+p.y)*p.x);}
float ns(vec2 p){vec2 i=floor(p),f=fract(p);f=f*f*(3.-2.*f);return mix(mix(h1(i),h1(i+vec2(1,0)),f.x),mix(h1(i+vec2(0,1)),h1(i+vec2(1,1)),f.x),f.y);}`;
const LIGHT = `uniform vec3 L,eye,fog,sunC;uniform float fd,near_;uniform sampler2DShadow sh;
float shade(vec4 Q){vec3 q=Q.xyz*.5+.5;if(q.x<=0.||q.x>=1.||q.y<=0.||q.y>=1.||q.z>=1.)return 1.;float s=0.;for(int i=0;i<9;i++)s+=texture(sh,vec3(q.xy+vec2(float(i%3-1),float(i/3-1))/2048.,q.z-.0014+.00133*near_));return s/9.;}
vec3 lit(vec3 c,vec3 n,float s){return c*(mix(vec3(.30,.28,.28),vec3(.44,.49,.58),n.y*.5+.5)+sunC*max(dot(n,L),0.)*s);}
vec3 haze(vec3 c,vec3 P){return fd>0.?mix(c,fog,.9*smoothstep(.10,1.,distance(P,eye)/fd)):c;}`;

export function makeGL(cv) {
  const gl = cv.getContext('webgl2', { alpha: true, antialias: true, premultipliedAlpha: true, preserveDrawingBuffer: true }); if (!gl) return null;
  const s3 = gl.getExtension('WEBGL_compressed_texture_s3tc'), an = gl.getExtension('EXT_texture_filter_anisotropic');
  const prog = (v, f) => { const p = gl.createProgram(); for (const [t, s] of [[gl.VERTEX_SHADER, v], [gl.FRAGMENT_SHADER, f]]) { const h = gl.createShader(t); gl.shaderSource(h, HEAD + s); gl.compileShader(h); if (!gl.getShaderParameter(h, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(h)); gl.attachShader(p, h); } ['p', 'n', 't', 'c', 'i0', 'i1', 'i2', 'bi', 'bw', 'g'].forEach((k, i) => gl.bindAttribLocation(p, i, k)); gl.linkProgram(p); if (!gl.getProgramParameter(p, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(p)); const u = {}; return { p, u: k => u[k] ??= gl.getUniformLocation(p, k) }; };
  // models: each instance is a 3 x 4 matrix, already in the editor's axes
  const MV = `in vec3 p,n;in vec2 t;in vec4 c;in vec4 i0,i1,i2;uniform mat4 m,sm;uniform vec2 ta;out vec3 N,P;out vec2 T;out vec4 K,Q;void main(){vec4 v=vec4(p,1.);P=vec3(dot(i0,v),dot(i1,v),dot(i2,v));N=vec3(dot(i0.xyz,n),dot(i1.xyz,n),dot(i2.xyz,n));T=t+ta;K=c;Q=sm*vec4(P+normalize(N+vec3(0,1e-5,0))*.25,1.);gl_Position=m*vec4(P,1.);}`;
  const A = prog(MV, `in vec3 N,P;in vec2 T;in vec4 K,Q;${LIGHT}uniform sampler2D tx,tg;uniform float cut,al,flat_,pick,dim,hasG;uniform vec3 tint;out vec4 o;void main(){vec4 q=texture(tx,T);if(cut>0.&&q.a<cut)discard;vec3 c=q.rgb*q.rgb*mix(vec3(1.),K.rgb*K.rgb*1.6,.75);vec3 n=normalize(N);if(!gl_FrontFacing)n=-n;c=flat_>.5?q.rgb*q.rgb*1.15:lit(c*1.35,n,shade(Q));c=mix(vec3(dot(c,vec3(.3,.6,.1))),c,.55+.45*dim)*dim;if(hasG>.5){vec2 g=texture(tg,T).rg;c=mix(c,q.rgb*q.rgb*2.*g.y,g.x);}c=mix(c,tint,pick);c=sqrt(flat_>1.5?c:haze(c,P));float a=al*(cut<-1.5?q.a:cut<0.?q.a*.5:1.);o=vec4(c*a,a);}`);
  const B = prog(MV.replace('gl_Position=m*vec4(P,1.)', 'gl_Position=m*vec4(P,1.)'), `in vec2 T;uniform sampler2D tx;uniform float cut;void main(){if(cut>0.&&texture(tx,T).a<cut)discard;}`);
  // the ground reads its heights from a picture, so shaping it costs next to nothing
  const HV = `uniform sampler2D hm;uniform float half_,cell;uniform int w_;float hh(ivec2 q){return texelFetch(hm,clamp(q,ivec2(0),ivec2(w_-1)),0).r;}`;
  const GV = `${HV}uniform mat4 m,sm;out vec3 N,P;out vec4 Q;void main(){ivec2 q=ivec2(gl_VertexID%w_,gl_VertexID/w_);float h=hh(q);P=vec3(float(q.x)*cell-half_,h,half_-float(q.y)*cell);N=normalize(vec3(hh(q-ivec2(1,0))-hh(q+ivec2(1,0)),2.*cell,hh(q+ivec2(0,1))-hh(q-ivec2(0,1))));Q=sm*vec4(P+N*.35,1.);gl_Position=m*vec4(P,1.);}`;
  const HOLE = `uniform sampler2D hl;uniform float holes;void hole(vec3 P){if(holes>0.){vec2 q=texelFetch(hl,ivec2(floor(vec2(P.x,-P.z)+holes)),0).rg;if(P.y>q.x&&P.y<q.y)discard;}}`; // (tunnels)
  const G = prog(GV, `in vec3 N,P;in vec4 Q;${LIGHT}${NOISE}${HOLE}uniform sampler2D pt,cm,gd,cl;uniform vec3 pr,base,rock;uniform vec4 pc;uniform float gr,half_,lim,gdOn,cliff;out vec4 o;void main(){hole(P);float D=distance(P,eye);vec3 n=normalize(N);vec2 uv=vec2(P.x+half_,half_-P.z)/(2.*half_);vec4 k=texture(cm,uv);vec3 b=base;float dt=1.;if(gdOn>.5){float d=dot(texture(gd,P.xz/9.).rgb,vec3(.3333)),e=dot(texture(gd,P.zx/37.).rgb,vec3(.3333));dt=(.35+1.3*d)*(.55+.9*e);}
  vec3 c=mix(b,k.rgb*k.rgb,k.a)*dt;c*=.80+.24*ns(P.xz*.045)+.20*ns(P.xz*.31)*smoothstep(700.,60.,D)+.16*ns(P.xz*2.3)*smoothstep(130.,10.,D);float st=smoothstep(.30,.52,1.-n.y);vec3 r=rock;if(cliff>.5){vec2 a=abs(n.xz);vec3 q=texture(cl,(a.x>a.y?P.zy:P.xy)/14.).rgb;r=q*q*1.4;}c=mix(c,r,st);
  if(pr.z>0.){vec2 e=P.xz-pc.xy,q=vec2(e.x*pr.x+e.y*pr.y,-e.x*pr.y+e.y*pr.x)/pc.zw+.5;if(all(greaterThan(q,vec2(0.)))&&all(lessThan(q,vec2(1.)))){vec4 z=texture(pt,q);c=mix(c,z.rgb*z.rgb,z.a*pr.z);}}
  c=lit(c,n,shade(Q));vec2 w=fwidth(P.xz),g=abs(fract(P.xz/50.+.5)-.5)*50./max(w,vec2(1e-4));c=mix(c,vec3(1.),gr*.26*(1.-min(min(g.x,g.y),1.))*smoothstep(1300.,200.,D));
  if(gr>0.){float m=max(abs(P.x),abs(P.z))-lim;c=mix(c,vec3(1.,.55,.06),(1.-smoothstep(1.,2.5,abs(m)/max(fwidth(m),.25)))*.9);}o=vec4(sqrt(haze(c,P)),1.);}`);
  const GS = prog(GV, `in vec3 P;${HOLE}void main(){hole(P);}`);
  const W = prog(`uniform mat4 m;uniform vec2 at;uniform float y,r;out vec3 P;void main(){vec2 q=vec2(gl_VertexID%2,gl_VertexID/2)*2.-1.;P=vec3(at.x+q.x*r,y,at.y+q.y*r);gl_Position=m*vec4(P,1.);}`, `in vec3 P;${LIGHT}${NOISE}uniform vec3 col;out vec4 o;void main(){float D=distance(P,eye);vec3 V=normalize(eye-P);vec2 a=vec2(ns(P.xz*.09)-.5,ns(P.zx*.11+7.)-.5)*.16+vec2(ns(P.xz*.7)-.5,ns(P.zx*.8)-.5)*.10*smoothstep(500.,30.,D);vec3 m=normalize(vec3(a.x,1.,a.y));float fr=pow(1.-max(dot(m,V),0.),4.);vec3 c=mix(col,fog,.12+.7*fr)+pow(max(dot(reflect(-L,m),V),0.),90.)*.5;o=vec4(sqrt(haze(c,P)),1.)*.86;}`);
  const S = prog(`uniform vec3 f,r,u;out vec3 d;void main(){vec2 p=vec2(gl_VertexID==1?3.:-1.,gl_VertexID==2?3.:-1.);d=f+r*p.x+u*p.y;gl_Position=vec4(p,1.,1.);}`, `in vec3 d;uniform vec3 top,hor,L;uniform float clouds;out vec4 o;${NOISE}void main(){vec3 v=normalize(d);vec3 c=mix(hor,top,pow(clamp(v.y*1.25,0.,1.),.55));if(v.y>.015){vec2 q=v.xz/(v.y+.09)*1.25;float n=ns(q)*.5+ns(q*2.1+3.)*.27+ns(q*4.3+9.)*.15+ns(q*8.7)*.08;c=mix(c,vec3(1.,.99,.97),smoothstep(.72-clouds*.45,.95-clouds*.38,n)*.85*smoothstep(.015,.16,v.y));}float s=max(dot(v,L),0.);c+=vec3(1.,.9,.7)*(pow(s,900.)*1.2+pow(s,18.)*.12);o=vec4(sqrt(c),1.);}`);
  // karts and drivers (replays): one at a time, solid or bent by bones (their matrices are the rows of a picture), with bumps, shine and a reflection of the sky
  const DV = `in vec3 p,n,g;in vec2 t;in vec4 c,bi,bw;uniform mat4 m,sm;uniform vec4 w0,w1,w2;uniform highp sampler2D bt;uniform int row;out vec3 N,P,G;out vec2 T;out vec4 K,Q;
void main(){vec4 a=w0,b=w1,d=w2,v=vec4(p,1.);if(row>=0){a=b=d=vec4(0.);for(int i=0;i<4;i++){float w=bw[i];if(w<=0.)continue;int k=int(bi[i]+.5)*3;a+=w*texelFetch(bt,ivec2(k,row),0);b+=w*texelFetch(bt,ivec2(k+1,row),0);d+=w*texelFetch(bt,ivec2(k+2,row),0);}}
P=vec3(dot(a,v),dot(b,v),dot(d,v));N=vec3(dot(a.xyz,n),dot(b.xyz,n),dot(d.xyz,n));G=vec3(dot(a.xyz,g),dot(b.xyz,g),dot(d.xyz,g));T=t;K=c;Q=sm*vec4(P+normalize(N+vec3(0,1e-5,0))*.05,1.);gl_Position=m*vec4(P,1.);}`;
  const D = prog(DV, `in vec3 N,P,G;in vec2 T;in vec4 K,Q;${LIGHT}uniform sampler2D tx,nm,sp,mk;uniform float cut,hasN,hasS,hasM,glow;uniform vec3 c1,c2,c3;uniform vec3 top,hor,low;out vec4 o;
void main(){vec4 q=texture(tx,T);if(cut>0.&&q.a<cut)discard;if(hasM>=0.){vec4 u=hasM>.5?texture(mk,T):vec4(0.,0.,0.,1.);q.rgb=mix(q.rgb,q.rgb*(u.a*c1+u.r*c2+u.g*c3),clamp(u.r+u.g+u.b+u.a,0.,1.));}vec3 n=normalize(N);if(!gl_FrontFacing)n=-n;if(hasN>.5){vec3 b=texture(nm,T).rgb*2.-1.,g=G-n*dot(n,G);if(dot(g,g)>1e-6){g=normalize(g);n=normalize(g*b.x+cross(n,g)*b.y+n*max(b.z,.25));}}
vec3 s=hasS>.5?texture(sp,T).rgb:vec3(0.,.25,0.),V=normalize(eye-P),c=q.rgb*q.rgb;float z=shade(Q),f=pow(1.-clamp(dot(n,V),0.,1.),4.);vec3 R=reflect(-V,n),H=normalize(L+V),e=mix(low,mix(hor,top,clamp(R.y*1.3,0.,1.)),smoothstep(-.12,.12,R.y));
vec3 k=lit(c*1.3,n,z)*(1.-.35*s.r);k+=sunC*z*pow(max(dot(n,H),0.),mix(12.,140.,s.g))*(.04+1.1*s.g*s.g+.5*s.r);k+=e*(s.r*mix(vec3(.35),c,.5)+f*(.05+.3*s.g));k=mix(k,c*1.5,glow);k=sqrt(haze(k,P));float a=cut<-1.5?max(q.a,f*.6):1.;o=vec4(k*a,a);}`);
  const DS = prog(DV, `in vec2 T;uniform sampler2D tx;uniform float cut;void main(){if(cut>0.&&texture(tx,T).a<cut)discard;}`);
  // sparks, flames and smoke: soft discs that face the eye; marks: flat strips on the road
  const F = prog(`in vec4 i0,i1;uniform mat4 m;uniform vec3 r,u;out vec2 q;out vec4 k;void main(){q=vec2(gl_VertexID%2,gl_VertexID/2)*2.-1.;k=i1;gl_Position=m*vec4(i0.xyz+(r*q.x+u*q.y)*i0.w,1.);}`, `in vec2 q;in vec4 k;uniform float add;out vec4 o;void main(){float d=1.-dot(q,q);if(d<=0.)discard;float a=k.a*d*d;o=vec4(k.rgb*(a+add*a*d*d),a*(1.-add));}`);
  const MK = prog(`in vec4 i0;uniform mat4 m;out float a;out vec3 P;void main(){a=i0.w;P=i0.xyz;gl_Position=m*vec4(i0.xyz,1.);}`, `in float a;in vec3 P;${LIGHT}out vec4 o;void main(){float k=a*.34*(1.-smoothstep(60.,260.,distance(P,eye)));o=vec4(vec3(.012)*k,k);}`);
  const tex = (min_, mag, wrap) => { const t = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t); for (const [k, v] of [[gl.TEXTURE_MIN_FILTER, min_], [gl.TEXTURE_MAG_FILTER, mag], [gl.TEXTURE_WRAP_S, wrap], [gl.TEXTURE_WRAP_T, wrap]]) gl.texParameteri(gl.TEXTURE_2D, k, v); return t; };
  const one = c => { const t = tex(gl.NEAREST, gl.NEAREST, gl.REPEAT); gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(c)); return t; }, white = one([215, 213, 208, 255]), clear = one([0, 0, 0, 0]);
  const depth = tex(gl.LINEAR, gl.LINEAR, gl.CLAMP_TO_EDGE); gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_COMPARE_MODE, gl.COMPARE_REF_TO_TEXTURE); gl.texImage2D(gl.TEXTURE_2D, 0, gl.DEPTH_COMPONENT24, SH, SH, 0, gl.DEPTH_COMPONENT, gl.UNSIGNED_INT, null);
  const fb = gl.createFramebuffer(); gl.bindFramebuffer(gl.FRAMEBUFFER, fb); gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.TEXTURE_2D, depth, 0); gl.drawBuffers([gl.NONE]); gl.bindFramebuffer(gl.FRAMEBUFFER, null);
  const hm = tex(gl.NEAREST, gl.NEAREST, gl.CLAMP_TO_EDGE), cm = tex(gl.LINEAR, gl.LINEAR, gl.CLAMP_TO_EDGE); gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(4)); const pt = tex(gl.LINEAR_MIPMAP_LINEAR, gl.LINEAR, gl.CLAMP_TO_EDGE); gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(4)); gl.generateMipmap(gl.TEXTURE_2D);
  const empty = gl.createVertexArray(), ident = gl.createBuffer(); gl.bindBuffer(gl.ARRAY_BUFFER, ident); gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0]), gl.STATIC_DRAW);
  const bones = tex(gl.NEAREST, gl.NEAREST, gl.CLAMP_TO_EDGE), pb = gl.createBuffer(), pa = gl.createVertexArray(), kb = gl.createBuffer(), ka = gl.createVertexArray();
  gl.bindVertexArray(pa); gl.bindBuffer(gl.ARRAY_BUFFER, pb); for (let i = 0; i < 2; i++) { gl.enableVertexAttribArray(4 + i); gl.vertexAttribPointer(4 + i, 4, gl.FLOAT, false, 32, 16 * i); gl.vertexAttribDivisor(4 + i, 1); }
  gl.bindVertexArray(ka); gl.bindBuffer(gl.ARRAY_BUFFER, kb); gl.enableVertexAttribArray(4); gl.vertexAttribPointer(4, 4, gl.FLOAT, false, 16, 0); gl.bindVertexArray(null);
  let cutMap = null, land = null, idx = null, picOf = null; const sets = new Map(); // name -> { meshes, inst, n }
  const inst = b => { gl.bindBuffer(gl.ARRAY_BUFFER, b); for (let i = 0; i < 3; i++) { gl.enableVertexAttribArray(4 + i); gl.vertexAttribPointer(4 + i, 4, gl.FLOAT, false, 48, 16 * i); gl.vertexAttribDivisor(4 + i, 1); } };
  const slide = (u, a) => { let x = 0, y = 0; if (a) { x = self.now * a[0]; y = self.now * a[1]; if (a[4]) { x = Math.floor(x * a[2] + 1e-6) / a[2]; y = Math.floor(y * a[3] + 1e-6) / a[3]; } } gl.uniform2f(u, x - Math.floor(x), y - Math.floor(y)); };
  const self = {
    gl, sets, calls: 0,
    /** The time, for pictures that move by themselves. */
    now: 0,
    /** Karts and drivers: { mesh (figure), at: 12 numbers or null, row: of the bones or -1, tex, nrm, spc, cut, glow, hide }. */
    actors: [],
    /** The bones' matrices, `w` numbers of four across, one skeleton a row. */
    bones(d, w, h) { gl.bindTexture(gl.TEXTURE_2D, bones); gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA32F, w, h, 0, gl.RGBA, gl.FLOAT, d); },
    /** Sparks and flames (they add light), smoke, and marks on the road (triangles). */
    fire: null, smoke: null, marks: null,
    /** A part of a kart or a driver on the card, with bones if it has them. */
    figure(q) {
      const a = gl.createVertexArray(); gl.bindVertexArray(a); const buf = (d, i, k, t, nn) => { const b = gl.createBuffer(); gl.bindBuffer(gl.ARRAY_BUFFER, b); gl.bufferData(gl.ARRAY_BUFFER, d, gl.STATIC_DRAW); gl.enableVertexAttribArray(i); gl.vertexAttribPointer(i, k, t, nn, 0, 0); };
      buf(q.pos, 0, 3, gl.FLOAT, false); buf(q.normal, 1, 3, gl.FLOAT, false); buf(q.uv, 2, 2, gl.FLOAT, false); buf(q.color, 3, 4, gl.UNSIGNED_BYTE, true); if (q.tangent) buf(q.tangent, 9, 3, gl.FLOAT, false); if (q.bone) { buf(q.bone, 7, 4, gl.UNSIGNED_BYTE, false); buf(q.weight, 8, 4, gl.UNSIGNED_BYTE, true); }
      const ib = gl.createBuffer(); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, ib); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, q.index, gl.STATIC_DRAW); gl.bindVertexArray(null); return { a, n: q.index.length };
    },
    /** Game texture -> texture on the card, with its smaller sizes. */
    texture(t) {
      const x = tex(gl.LINEAR, gl.LINEAR, gl.REPEAT); let w = t.w, h = t.h, at = 0, mips = 0; const block = t.dxt === 5 ? 16 : 8;
      if (t.dxt) for (let i = 0; i < max(1, t.mips) && w && h; i++) { const n = max(1, w + 3 >> 2) * max(1, h + 3 >> 2) * block; if (at + n > t.data.length) break; const d = t.data.subarray(at, at + n); if (s3) gl.compressedTexImage2D(gl.TEXTURE_2D, i, t.dxt === 5 ? s3.COMPRESSED_RGBA_S3TC_DXT5_EXT : s3.COMPRESSED_RGBA_S3TC_DXT1_EXT, w, h, 0, d); else gl.texImage2D(gl.TEXTURE_2D, i, gl.RGBA, w, h, 0, gl.RGBA, gl.UNSIGNED_BYTE, unpackDxt(d, w, h, t.dxt)); at += n; mips++; if (w === 1 && h === 1) break; w = max(1, w >> 1); h = max(1, h >> 1); }
      else { const n = w * h, d = new Uint8Array(n * 4); for (let i = 0; i < n; i++) { d[4 * i] = t.data[4 * i + 1]; d[4 * i + 1] = t.data[4 * i + 2]; d[4 * i + 2] = t.data[4 * i + 3]; d[4 * i + 3] = t.data[4 * i]; } gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, w, h, 0, gl.RGBA, gl.UNSIGNED_BYTE, d); mips = 1; }
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAX_LEVEL, max(0, mips - 1)); gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, mips > 1 ? gl.LINEAR_MIPMAP_LINEAR : gl.LINEAR); if (an) gl.texParameterf(gl.TEXTURE_2D, an.TEXTURE_MAX_ANISOTROPY_EXT, 8); return x;
    },
    /** Any canvas -> texture on the card. */
    picture(c) { const x = tex(gl.LINEAR_MIPMAP_LINEAR, gl.LINEAR, gl.CLAMP_TO_EDGE); gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, c); gl.generateMipmap(gl.TEXTURE_2D); if (an) gl.texParameterf(gl.TEXTURE_2D, an.TEXTURE_MAX_ANISOTROPY_EXT, 8); return x; },
    /** One mesh on the card. Points in the game's axes. */
    mesh(q, texture, cut = 0) {
      const a = gl.createVertexArray(); gl.bindVertexArray(a); const n = q.pos.length / 3, buf = (d, i, k, t, nn) => { const b = gl.createBuffer(); gl.bindBuffer(gl.ARRAY_BUFFER, b); gl.bufferData(gl.ARRAY_BUFFER, d, gl.STATIC_DRAW); gl.enableVertexAttribArray(i); gl.vertexAttribPointer(i, k, t, nn, 0, 0); return b; };
      const bufs = [buf(q.pos, 0, 3, gl.FLOAT, false), buf(q.normal || new Float32Array(n * 3), 1, 3, gl.FLOAT, false), buf(q.uv || new Float32Array(n * 2), 2, 2, gl.FLOAT, false), buf(q.color || new Uint8Array(n * 4).fill(255), 3, 4, gl.UNSIGNED_BYTE, true)], ib = gl.createBuffer(); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, ib); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, q.index, gl.STATIC_DRAW); inst(ident); gl.bindVertexArray(null);
      return { a, n: q.index.length, tex: texture || null, cut, bufs: [...bufs, ib] };
    },
    drop(m) { for (const b of m.bufs) gl.deleteBuffer(b); gl.deleteVertexArray(m.a); },
    /** Places `n` copies of some meshes. Matrices are 12 numbers each. */
    put(name, meshes, mats, o = {}) {
      let s = sets.get(name); if (!mats || !mats.length) { if (s) s.n = 0; return; } if (!s) { s = { b: gl.createBuffer() }; sets.set(name, s); }
      gl.bindBuffer(gl.ARRAY_BUFFER, s.b); gl.bufferData(gl.ARRAY_BUFFER, mats, gl.DYNAMIC_DRAW); Object.assign(s, { meshes, n: mats.length / 12, flat: 0, ghost: false, cull: false, pick: false, shadow: true, dim: 1, ...o });
    },
    still(name, meshes, o) { this.put(name, meshes, STILL.map((v, i) => i === 7 ? o?.lift || v : i % 4 < 3 ? v * (o?.scale || 1) : v), o); },
    clear(re) { for (const [k, s] of sets) if (re.test(k)) { gl.deleteBuffer(s.b); sets.delete(k); } },
    land(H, w, half, cell) {
      gl.bindTexture(gl.TEXTURE_2D, hm); if (!land || land.w !== w) { gl.texImage2D(gl.TEXTURE_2D, 0, gl.R32F, w, w, 0, gl.RED, gl.FLOAT, H); const n = w - 1, d = new Uint32Array(n * n * 6); let o = 0; for (let j = 0; j < n; j++) for (let i = 0; i < n; i++) { const a = j * w + i; d[o++] = a; d[o++] = a + 1; d[o++] = a + w; d[o++] = a + 1; d[o++] = a + w + 1; d[o++] = a + w; } idx ||= { a: gl.createVertexArray(), b: gl.createBuffer() }; gl.bindVertexArray(idx.a); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, idx.b); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, d, gl.STATIC_DRAW); gl.bindVertexArray(null); idx.n = d.length; } else gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, w, w, gl.RED, gl.FLOAT, H);
      land = { w, half, cell };
    },
    /** The heights between which tunnels cut the ground open; b: the part of the map that changed. */
    cuts(c, b) {
      if (!cutMap || cutMap.w !== c.w) { if (cutMap) gl.deleteTexture(cutMap.t); cutMap = { t: tex(gl.NEAREST, gl.NEAREST, gl.CLAMP_TO_EDGE), w: c.w }; gl.texStorage2D(gl.TEXTURE_2D, 1, gl.RG16F, c.w, c.w); }
      cutMap.half = c.box ? c.half : 0; gl.bindTexture(gl.TEXTURE_2D, cutMap.t); gl.pixelStorei(gl.UNPACK_ROW_LENGTH, c.w); gl.pixelStorei(gl.UNPACK_SKIP_PIXELS, b[0]); gl.pixelStorei(gl.UNPACK_SKIP_ROWS, b[1]); gl.texSubImage2D(gl.TEXTURE_2D, 0, b[0], b[1], b[2] - b[0] + 1, b[3] - b[1] + 1, gl.RG, gl.FLOAT, c.R); for (const k of [gl.UNPACK_ROW_LENGTH, gl.UNPACK_SKIP_PIXELS, gl.UNPACK_SKIP_ROWS]) gl.pixelStorei(k, 0);
    },
    noCuts() { if (cutMap) { gl.deleteTexture(cutMap.t); cutMap = null; } },
    paint(d, w, h) { gl.bindTexture(gl.TEXTURE_2D, cm); gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, w, h, 0, gl.RGBA, gl.UNSIGNED_BYTE, d); },
    draw(cam, o) {
      const w = cv.width, h = cv.height, v = look(cam.e, cam.t), P = mul(persp(cam.fov, w / h, cam.near, cam.far, cam.ox || 0), v.m), L = norm(o.sun), R = cam.sr, q = cam.st || cam.t, sv = look(q.map((a, i) => a + L[i] * 1500), q), sm = mul(ortho(R, 100, 3200), sv.m); self.calls = 0;
      const group = (A_, f, shadow, see) => { for (const [, s] of sets) { if (!s.n || !f(s) || shadow && !s.shadow) continue; if (!shadow) { gl.uniform1f(A_.u('flat_'), s.flat); gl.uniform1f(A_.u('al'), s.ghost ? s.al || .6 : 1); gl.uniform1f(A_.u('pick'), s.pick ? .38 : 0); gl.uniform1f(A_.u('dim'), s.dim); } if (s.cull) gl.enable(gl.CULL_FACE); else gl.disable(gl.CULL_FACE); for (const m of s.meshes) { if (shadow ? m.cut < 0 : !s.ghost && m.cut < 0 !== !!see) continue; gl.uniform1f(A_.u('cut'), m.cut); slide(A_.u('ta'), m.anim); if (!shadow) { gl.uniform1f(A_.u('hasG'), m.glow ? 1 : 0); gl.uniform1i(A_.u('tg'), 12); if (m.glow) { gl.activeTexture(gl.TEXTURE12); gl.bindTexture(gl.TEXTURE_2D, m.glow); } } gl.activeTexture(gl.TEXTURE1); gl.bindTexture(gl.TEXTURE_2D, m.tex || white); gl.bindVertexArray(m.a); inst(s.b); gl.drawElementsInstanced(gl.TRIANGLES, m.n, gl.UNSIGNED_INT, 0, s.n); self.calls++; } } gl.disable(gl.CULL_FACE); };
      const ground = p => { if (!land || o.noLand) return; gl.uniform1i(p.u('hm'), 2); gl.activeTexture(gl.TEXTURE2); gl.bindTexture(gl.TEXTURE_2D, hm); gl.uniform1f(p.u('half_'), land.half); gl.uniform1f(p.u('cell'), land.cell); gl.uniform1i(p.u('w_'), land.w); gl.uniform1i(p.u('hl'), 7); gl.activeTexture(gl.TEXTURE7); gl.bindTexture(gl.TEXTURE_2D, cutMap ? cutMap.t : white); gl.uniform1f(p.u('holes'), cutMap ? cutMap.half : 0); gl.bindVertexArray(idx.a); gl.drawElements(gl.TRIANGLES, idx.n, gl.UNSIGNED_INT, 0); };
      const cast = (p, shadow, soft) => {
        const l = self.actors; if (!l.length) return; gl.uniform1i(p.u('tx'), 1); gl.uniform1i(p.u('bt'), 8); gl.activeTexture(gl.TEXTURE8); gl.bindTexture(gl.TEXTURE_2D, bones); if (!shadow) { gl.uniform1i(p.u('nm'), 9); gl.uniform1i(p.u('sp'), 10); gl.uniform1i(p.u('mk'), 11); gl.uniform3fv(p.u('top'), o.sky ? o.sky.top : [.3, .4, .6]); gl.uniform3fv(p.u('hor'), o.sky ? o.sky.hor : [.6, .7, .8]); gl.uniform3fv(p.u('low'), o.low || [.10, .11, .10]); }
        for (const x of l) {
          if (x.hide || x.cut < 0 !== !!soft) continue; gl.uniform1i(p.u('row'), x.row); if (x.row < 0) { gl.uniform4fv(p.u('w0'), x.at.subarray(0, 4)); gl.uniform4fv(p.u('w1'), x.at.subarray(4, 8)); gl.uniform4fv(p.u('w2'), x.at.subarray(8, 12)); } gl.uniform1f(p.u('cut'), x.cut);
          gl.activeTexture(gl.TEXTURE1); gl.bindTexture(gl.TEXTURE_2D, x.tex || white); if (!shadow) { gl.uniform1f(p.u('hasN'), x.nrm ? 1 : 0); gl.uniform1f(p.u('hasS'), x.spc ? 1 : 0); gl.uniform1f(p.u('glow'), x.glow || 0); gl.uniform1f(p.u('hasM'), !x.tint ? -1 : x.mask ? 1 : 0); if (x.tint) { for (let i = 0; i < 3; i++) gl.uniform3f(p.u('c' + (i + 1)), x.tint[3 * i] / 255, x.tint[3 * i + 1] / 255, x.tint[3 * i + 2] / 255); gl.activeTexture(gl.TEXTURE11); gl.bindTexture(gl.TEXTURE_2D, x.mask || white); } gl.activeTexture(gl.TEXTURE9); gl.bindTexture(gl.TEXTURE_2D, x.nrm || white); gl.activeTexture(gl.TEXTURE10); gl.bindTexture(gl.TEXTURE_2D, x.spc || white); }
          gl.bindVertexArray(x.mesh.a); gl.drawElements(gl.TRIANGLES, x.mesh.n, gl.UNSIGNED_INT, 0); self.calls++;
        }
      };
      gl.enable(gl.DEPTH_TEST); gl.disable(gl.BLEND); gl.disable(gl.CULL_FACE); gl.depthMask(true); gl.depthFunc(gl.LESS); gl.bindFramebuffer(gl.FRAMEBUFFER, fb); gl.viewport(0, 0, SH, SH); gl.clear(gl.DEPTH_BUFFER_BIT); gl.enable(gl.POLYGON_OFFSET_FILL); gl.polygonOffset(1.5, 2);
      gl.useProgram(GS.p); gl.uniformMatrix4fv(GS.u('m'), false, sm); ground(GS); gl.useProgram(B.p); gl.uniformMatrix4fv(B.u('m'), false, sm); gl.uniform1i(B.u('tx'), 1); group(B, s => !s.flat && !s.ghost, true); if (self.actors.length) { gl.useProgram(DS.p); gl.uniformMatrix4fv(DS.u('m'), false, sm); gl.uniformMatrix4fv(DS.u('sm'), false, sm); cast(DS, true); } gl.disable(gl.POLYGON_OFFSET_FILL);
      gl.bindFramebuffer(gl.FRAMEBUFFER, null); gl.viewport(0, 0, w, h); gl.clearColor(0, 0, 0, 0); gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
      const light = p => { gl.useProgram(p.p); gl.activeTexture(gl.TEXTURE0); gl.bindTexture(gl.TEXTURE_2D, depth); gl.uniform1i(p.u('sh'), 0); gl.uniformMatrix4fv(p.u('m'), false, P); gl.uniformMatrix4fv(p.u('sm'), false, sm); gl.uniform3fv(p.u('L'), L); gl.uniform3fv(p.u('sunC'), o.sunC || [1, .9, .74]); gl.uniform3fv(p.u('eye'), cam.e); gl.uniform3fv(p.u('fog'), o.fog || [0, 0, 0]); gl.uniform1f(p.u('fd'), o.fog ? o.fd || 1500 : 0); gl.uniform1f(p.u('near_'), o.small ? 1 : 0); };
      if (o.pic && picOf !== o.pic.c) { picOf = o.pic.c; gl.bindTexture(gl.TEXTURE_2D, pt); gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, picOf); gl.generateMipmap(gl.TEXTURE_2D); }
      light(G); [['pt', 3, pt], ['cm', 4, cm], ['gd', 5, o.ground || white], ['cl', 6, o.cliff || white]].forEach(([k, i, t]) => { gl.uniform1i(G.u(k), i); gl.activeTexture(gl.TEXTURE0 + i); gl.bindTexture(gl.TEXTURE_2D, t); });
      gl.uniform1f(G.u('gdOn'), o.ground ? 1 : 0); gl.uniform1f(G.u('cliff'), o.cliff ? 1 : 0); gl.uniform3fv(G.u('base'), o.base || [.2, .3, .12]); gl.uniform3fv(G.u('rock'), o.rock || [.2, .16, .13]); gl.uniform1f(G.u('gr'), o.grid || 0); gl.uniform1f(G.u('lim'), o.lim || 1e9); gl.uniform4fv(G.u('pc'), o.pic ? o.pic.at : [0, 0, 1, 1]); gl.uniform3fv(G.u('pr'), o.pic ? o.pic.rot : [1, 0, 0]); gl.enable(gl.POLYGON_OFFSET_FILL); gl.polygonOffset(o.small ? 2.5 : 1.5, o.small ? 24 : 3); ground(G); gl.disable(gl.POLYGON_OFFSET_FILL);
      light(A); gl.uniform1i(A.u('tx'), 1); gl.uniform3fv(A.u('tint'), o.tint || [1, .5, 0]); group(A, s => !s.ghost && !s.flat);
      group(A, s => s.flat);
      if (self.actors.length) { light(D); cast(D); }
      if (o.sky) { const ty = tan(cam.fov / 2), tx = ty * w / h, z = cam.ox || 0; gl.depthMask(false); gl.depthFunc(gl.LEQUAL); gl.useProgram(S.p); gl.uniform3fv(S.u('f'), v.f.map((a, i) => a + v.r[i] * tx * z)); gl.uniform3fv(S.u('r'), v.r.map(a => a * tx)); gl.uniform3fv(S.u('u'), v.u.map(a => a * ty)); gl.uniform3fv(S.u('top'), o.sky.top); gl.uniform3fv(S.u('hor'), o.sky.hor); gl.uniform1f(S.u('clouds'), o.sky.clouds ?? .5); gl.uniform3fv(S.u('L'), L); gl.bindVertexArray(empty); gl.drawArrays(gl.TRIANGLES, 0, 3); gl.depthMask(true); gl.depthFunc(gl.LESS); }
      gl.enable(gl.BLEND); gl.blendFunc(gl.ONE, gl.ONE_MINUS_SRC_ALPHA);
      if (o.water !== undefined) { light(W); gl.uniform3fv(W.u('col'), o.sea || [.03, .22, .34]); gl.uniform1f(W.u('y'), o.water); gl.uniform1f(W.u('r'), o.waterR || 5000); gl.uniform2f(W.u('at'), 0, 0); gl.bindVertexArray(empty); gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4); }
      light(A); gl.uniform1i(A.u('tx'), 1); gl.uniform3fv(A.u('tint'), o.tint || [1, .5, 0]); gl.depthMask(false); group(A, s => !s.ghost, false, true);
      if (self.marks?.length) { light(MK); gl.enable(gl.POLYGON_OFFSET_FILL); gl.polygonOffset(-2, -4); gl.bindVertexArray(ka); gl.bindBuffer(gl.ARRAY_BUFFER, kb); gl.bufferData(gl.ARRAY_BUFFER, self.marks, gl.DYNAMIC_DRAW); gl.drawArrays(gl.TRIANGLES, 0, self.marks.length / 4); gl.disable(gl.POLYGON_OFFSET_FILL); }
      if (self.actors.length) { light(D); cast(D, false, true); }
      for (const [l, add] of [[self.smoke, 0], [self.fire, 1]]) if (l?.length) { gl.useProgram(F.p); gl.uniformMatrix4fv(F.u('m'), false, P); gl.uniform3fv(F.u('r'), v.r); gl.uniform3fv(F.u('u'), v.u); gl.uniform1f(F.u('add'), add); gl.bindVertexArray(pa); gl.bindBuffer(gl.ARRAY_BUFFER, pb); gl.bufferData(gl.ARRAY_BUFFER, l, gl.DYNAMIC_DRAW); gl.drawArraysInstanced(gl.TRIANGLE_STRIP, 0, 4, l.length / 8); }
      gl.depthMask(true); light(A); gl.uniform1i(A.u('tx'), 1); group(A, s => s.ghost); gl.bindVertexArray(null); return { P, v, w, h };
    }
  };
  return self;
}
const STILL = new Float32Array([1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0]);
/** Matrix rows for one model of one prop. rot, tx and tz in radians, k: a piece of a group. */
export function matrix(out, o, p, y, k) {
  const a = p.rot * Math.PI / 180, b = p.tx * Math.PI / 180, c = p.tz * Math.PI / 180, ca = Math.cos(a), sa = Math.sin(a), cb = Math.cos(b), sb = Math.sin(b), cc = Math.cos(c), sc = Math.sin(c), s = p.s;
  // the game's axes: turn about z, tilt about x and y
  let m = [ca * cc - sa * sb * sc, -sa * cb, ca * sc + sa * sb * cc, sa * cc + ca * sb * sc, ca * cb, sa * sc - ca * sb * cc, -cb * sc, sb, cb * cc].map(v => v * s), t = [p.x, -p.z, y];
  if (k && (k.pos || k.turn || k.size && k.size !== 1)) { const q = k.pos || [0, 0, 0], g = (k.turn || 0) * Math.PI / 180, u = Math.cos(g) * (k.size || 1), v = Math.sin(g) * (k.size || 1), z = k.size || 1; t = [0, 1, 2].map(i => t[i] + m[3 * i] * q[0] + m[3 * i + 1] * q[1] + m[3 * i + 2] * q[2]); m = [0, 1, 2].flatMap(i => [m[3 * i] * u + m[3 * i + 1] * v, -m[3 * i] * v + m[3 * i + 1] * u, m[3 * i + 2] * z]); }
  out[o] = m[0]; out[o + 1] = m[1]; out[o + 2] = m[2]; out[o + 3] = t[0]; out[o + 4] = m[6]; out[o + 5] = m[7]; out[o + 6] = m[8]; out[o + 7] = t[2]; out[o + 8] = -m[3]; out[o + 9] = -m[4]; out[o + 10] = -m[5]; out[o + 11] = -t[1];
}
