// What stands in the ModSpot besides its props, drawn in the 3D view: the old buildings and ground from the player's own game, and the island that was built.
import { records, view } from '../pack.js';
import { get } from '../game.js';
import { finder } from '../decals.js';
import { back } from './back.js';
import { oldGround } from './old.js';
const GROUND_AT = [-3.1801968, -2.6926711, -.0189], COLOUR = 0xdce06689, W = 1024, { max, min, floor, ceil } = Math; // (the scene's places count from its ground model)
const nameAt = d => { let s = ''; for (let i = 0x1c; i < 0x60 && d[i]; i++) s += String.fromCharCode(d[i]); return s; };
/** A place in the game's axes (rows of the matrix m, then where it stands) as the 3D view takes it. */
const matrix = m => { const [x, y, z] = [0, 1, 2].map(i => m[12 + i] + GROUND_AT[i]); return new Float32Array([m[0], m[4], m[8], x, m[2], m[6], m[10], z, -m[1], -m[5], -m[9], -y]); };

export class Scenery {
  constructor(A) { this.A = A; this.list = []; this.own = null; this.made = []; this.H = null; }
  async load() {
    const g = this.A.game, pack = await g.pack('THEME99'), names = new Map([...pack.models].map(([k, d]) => [k, nameAt(d.data || d)])), b = await get('/game/WORLD/TRACKSTUDIO/THEME99/SCENECHUNKS.BIN');
    for (const r of records(b)) { const s = nameAt(r.data); if (!/^MS_Ground\./.test(s)) continue; const v = view(r.data), n = r.data.length; if (n < 0xa4) continue; const name = names.get(v.getUint32(0xa0)) || names.get(v.getUint32(0x9c)); if (!name || n >= 244 || /_CL$/.test(name) || /^MS_GROUND$/i.test(name)) continue; this.list.push({ name, m: Array.from({ length: 16 }, (_, i) => v.getFloat32(n - 64 + 4 * i)) }); }
    this.changed = await oldGround(n => g.model(n, 'THEME99')); this.back = back(); await this.heights();
  }
  /** What can be stood on of the old ModSpot, a point every metre: seen from above. */
  async heights() {
    const H = new Float32Array(W * W).fill(-99), g = this.A.game, add = (pos, index, X, Y, Z, m, top = 9) => { const at = m ? (i => { const a = pos[3 * i], b = pos[3 * i + 1], c = pos[3 * i + 2]; return [0, 1, 2].map(k => m[k] * a + m[4 + k] * b + m[8 + k] * c + m[12 + k] + GROUND_AT[k]); }) : i => [pos[3 * i] + X, pos[3 * i + 1] + Y, pos[3 * i + 2] + Z];
      for (let i = 0; i + 2 < index.length; i += 3) { const a = at(index[i]), b = at(index[i + 1]), c = at(index[i + 2]), D = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]); if (Math.abs(D) < 1e-6 || max(a[2], b[2], c[2]) > top) continue; const nz = Math.abs(D) / (Math.hypot((b[1] - a[1]) * (c[2] - a[2]) - (b[2] - a[2]) * (c[1] - a[1]), (b[2] - a[2]) * (c[0] - a[0]) - (b[0] - a[0]) * (c[2] - a[2]), D) || 1); if (nz < .6) continue;
        const x0 = max(0, ceil(min(a[0], b[0], c[0]) + 511.5)), x1 = min(W - 1, floor(max(a[0], b[0], c[0]) + 512.5)), y0 = max(0, ceil(min(a[1], b[1], c[1]) + 511.5)), y1 = min(W - 1, floor(max(a[1], b[1], c[1]) + 512.5)); for (let y = y0; y <= y1; y++) for (let x = x0; x <= x1; x++) { const u = x - 512 - a[0], v = y - 512 - a[1], s = (u * (c[1] - a[1]) - v * (c[0] - a[0])) / D, t = (v * (b[0] - a[0]) - u * (b[1] - a[1])) / D; if (s < -.001 || t < -.001 || s + t > 1.001) continue; const z = a[2] + s * (b[2] - a[2]) + t * (c[2] - a[2]), o = y * W + x; if (z > H[o]) H[o] = z; } } };
    this.old = this.back.pieces.map(p => finder(p.pos, p.normal, p.index)); const m0 = await g.model('MS_GROUND', 'THEME99'); for (const m of m0?.meshes || []) if (!/shadow/i.test(m.material)) { add(m.pos, m.index, ...GROUND_AT); if (m.normal) this.old.push(finder(m.pos.map((v, i) => v + GROUND_AT[i % 3]), m.normal, m.index)); } for (const { name, m } of this.list) if (this.changed[name]) { if (name !== 'MS_BARRIERS') for (const x of this.changed[name]) add(x.pos, x.index, 0, 0, 0, m); } else for (const x of (await g.model(name, 'THEME99'))?.meshes || []) if (!/shadow/i.test(x.material)) add(x.pos, x.index, 0, 0, 0, m, 5.2); for (const s of this.back.solids) if (s.drive) add(s.pos, s.index, 0, 0, 0); this.H = H;
  }
  /** What boost pads and puddles are painted onto: the island's surfaces and the old ground. */
  under(r) { this.A.scene.laidOn = [...[...r.pieces, ...r.border].filter(p => p.index.length).map(p => finder(p.pos, p.normal, p.index)), ...this.old || []]; }
  /** the height of the old ModSpot's ground at a place of the map, or null */
  at(x, y) { const i = Math.round(x + 512), j = Math.round(y + 512); if (i < 0 || j < 0 || i >= W || j >= W) return null; const z = this.H[j * W + i]; return z > -90 ? z : null; }
  async mesh(x, pack) { const { scene, gl } = this.A, c = x.textures.find(t => t.slot === COLOUR), t = c && await scene.texture(c.id, pack); return scene.dress(gl.mesh(x, t && t.t, t ? t.cut : 0), x, pack); }
  /** the meshes of pieces build.js made */
  async pieces(l) {
    const { scene, gl, game } = this.A, out = []; for (const p of l) { if (!p.index.length) continue; const th = p.theme ?? 99, t = await scene.texture(p.tex[0][1], game.packOf(th)), k = th === 99 ? 1 : .68; /* (the files have those of other themes darker too, see pack.js) */ const c = new Uint8Array(p.color); for (let i = 0; i < c.length; i++) if (i % 4 < 3) c[i] = min(255, c[i] * 1.55 * k); out.push(gl.mesh({ ...p, color: c }, t && t.t, 0)); } return out;
  }
  /** Puts it all on the screen. r: what build.js made. */
  draw(r) {
    const { scene, gl } = this.A; this.list.forEach(({ name, m }, i) => { if (this.changed[name]) return; const q = scene.model(name, 'THEME99'); if (q) gl.put('h_' + i, q.meshes, matrix(m)); });
    if (!this.own) { this.own = {}; (async () => { for (const { name, m } of this.list) if (this.changed[name]) { const l = []; for (const x of this.changed[name]) if (x.index.length && !/shadow/i.test(x.material)) l.push(await this.mesh(x, 'THEME99')); this.own[name] = [l, matrix(m)]; } this.own.back = await this.pieces(this.back.pieces); this.ready = true; this.A.touch('props'); })().catch(e => console.error('scenery', e)); }
    if (this.ready) { for (const [k, v] of Object.entries(this.own)) k === 'back' ? gl.still('h_back', v, {}) : gl.put('h_' + k, ...v); }
    if (r !== this.r) { this.r = r; const mine = {}; this.turn = mine; this.pieces([...r.pieces, ...r.border]).then(l => { if (this.turn !== mine) { l.forEach(m => gl.drop(m)); return; } const old = this.made; this.made = l; gl.still('hub_', l, {}); old.forEach(m => gl.drop(m)); this.A.V.paint(); }); }
  }
  clear() { this.A.gl.clear(/^(h_|hub_)/); this.made.forEach(m => this.A.gl.drop(m)); this.made = []; this.r = null; this.turn = null; }
}
