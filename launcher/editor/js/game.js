// Everything the editor takes from the player's own game: lists, names, models and textures. Nothing of it is part of the editor.
import { Moves } from './moves.js';
import { hashU, view } from './pack.js';
import { readParts, readSlots, readBehaviours, readTexts } from './catalog.js';
import { modelPack, readModel, splitPack, texturePack, unpackDxt } from './models.js';
import { Pieces } from './road.js';
import { GATE } from './track.js';
import { Brushes, channel } from './ground.js';
import { readDecals, decalOf } from './decals.js';

const DIR = 'WORLD/TRACKSTUDIO/', STYLES = ['STUNT', 'CARNIVAL', 'CONSTRUCTION', 'PREHISTORIC', 'MOONCOLONY', 'CHRISTMAS', 'WATERWORLD', 'JUNKYARD', 'GLADIATOR', 'HAUNTED', 'PROGRESSIVE'], SETS = ['WESTERN', 'PIRATE', 'ALIEN', 'MEDIEVAL'];
export const THEME_NAMES = { 1: 'Alpine', 2: 'Desert', 3: 'Seaside', 4: 'Jungle', 5: 'Asian', 6: 'Arctic', 7: 'Metropolis' };
export const get = async p => { const r = await fetch(p); if (!r.ok) throw new Error('Could not read ' + p.replace('/game/', '')); return new Uint8Array(await r.arrayBuffer()); };
export const ask = async (p, o) => { const r = await fetch(p, o), j = await r.json().catch(() => null); if (!r.ok) throw new Error(j?.error || 'The launcher did not answer.'); return j; };

const pretty = n => n.replace(/^(PROP|Parts|[A-Za-z]+_PROP|Terrain_Brush)_?/, '').replace(/_?(PROP|ARC|AI|SMK|Chunk|CHUNK)_/g, ' ').replace(/_Chunk$|_CHUNK$/, '').replace(/([a-z])([A-Z0-9])/g, '$1 $2').replace(/_/g, ' ').trim();
export class Game {
  packs = new Map(); bins = new Map(); models = new Map(); pictures = new Map();
  async load(say = () => {}) {
    this.info = await ask('/api/info'); this.moves = new Moves(this.info.movers); say('Reading the list of parts');
    const have = this.have = new Map(this.info.packs.map(p => [p.toUpperCase(), p]));
    const [file, xml] = await Promise.all([get('/game/GLOBAL-KART/PARTS.BIN'), fetch('/game/LOCALIZATION/ENGLISH.XML').then(r => r.ok ? r.text() : '')]);
    this.parts = readParts(file); this.slots = readSlots(file); this.texts = readTexts(xml); this.byId = new Map(); this.byName = new Map();
    for (const p of this.parts) { this.byId.set(p.id, p); this.byName.set(p.name, p); }
    this.byChunk = new Map(this.parts.map(p => [hashU(p.name + '_CHUNK'), p])); this.byChunk.set(GATE.id, { name: GATE.name, a: { Model: GATE.name } });
    this.pieces = new Pieces(this.parts); this.themes = [1, 2, 3, 4, 5, 6, 7].filter(t => have.has('THEME0' + t));
    say('Reading the ground brushes'); const [perm, temp] = await Promise.all([...['PERM', 'TEMP'].map(k => get(`/game/GLOBAL-KART/TEXTUREPACK.${k}.BIN`).catch(() => new Uint8Array())), this.pack('GLOBAL'), this.bin('GLOBAL'), have.has('THEME05') && this.pack('THEME05')]);
    const g = this.packs.get('GLOBAL').now, b = this.bins.get('GLOBAL').now, wall = this.packs.get('THEME05')?.now; // (the ground under the Great Wall is the one shape that isn't shared)
    const noise = splitPack(perm, temp), mask = b.index.get(hashU('TERRAINBLEND')); // (the noise pictures of the brushes are with the karts' textures)
    this.brushes = new Brushes(this.parts, n => readModel(g, hashU(n)) || wall && readModel(wall, hashU(n)), (n, k) => { const u = hashU(n), t = b.index.get(u), o = t ? null : noise.get(u); return t || o ? channel(t || o, t ? b.data : temp, k) : null; }, mask && channel(mask, b.data));
    this.decals = await get('/game/GLOBAL/EFFECTS.BIN').then(readDecals).catch(() => new Map()); say('Sorting the props'); await this.lists(); return this;
  }
  text(k, d) { return this.texts.get(k.toLowerCase()) ?? d; }
  label(p) { return this.text(p.name + (/_chunk$/i.test(p.name) ? '' : '_CHUNK')) || this.text(p.name) || pretty(p.name); }
  async lists() {
    const cat = new Map(), of = s => (this.slots.get(s) || []).map(i => this.byId.get(i)).filter(Boolean); this.behaviours = new Map();
    for (const p of of('CategoryDef')) cat.set(p.name, p);
    await Promise.all([...this.have.values()].map(async p => { try { const r = await fetch(`/game/${DIR}${p}/CHUNKS.BIN`); if (r.ok) readBehaviours(new Uint8Array(await r.arrayBuffer()), this.behaviours); } catch { } }));
    const bad = /Developer|Hidden|LimitProps|_Old$|_NIS$/, seen = new Set();
    this.props = []; for (const s of ['Prop', 'WorldChunk']) for (const p of of(s)) {
      const c = p.a.Category || 'TECategory_GroupProps', d = cat.get(c); if (bad.test(c) || /^NIS_|^Parts_Pitrow/i.test(p.name) || p.a.Developer || p.a.DeveloperTag || d?.a.Developer || p.a.Hidden || seen.has(p.name)) continue; seen.add(p.name);
      const k = { part: p, id: s === 'Prop' ? hashU(p.name + '_CHUNK') : hashU(p.name), name: this.label(p), theme: Math.floor(p.a.Theme ?? 0), cat: c, catName: /^Explorer_/.test(p.name) ? 'Road Trip landmarks' : this.text(c) || pretty(c.replace('TECategory_', '').replace('DLCProps', 'Props')), kind: d?.a.DefType || 'Scene', group: s === 'WorldChunk' };
      k.pack = this.packOf(k.theme); if (!k.pack) continue; k.look = this.packName(k.theme); k.pieces = k.group ? groupPieces(p, this.byName) : [{ name: p.name, model: p.a.Model, pin: p.a.Brush, pad: p.a.BrushHeightScale }]; if (!k.pieces.length || !k.pieces[0].model) continue;
      k.behaviour = this.behaviours.get((p.a.Model || p.name).toLowerCase()) || this.behaviours.get(p.name.toLowerCase()); k.settings = this.settings(k.behaviour); this.props.push(k);
    }
    this.kinds = new Map(this.props.map(k => [k.id, k]));
    this.brushList = of('TerrainBrush').filter(p => !bad.test(p.a.Category || 'Hidden') && this.byChunk.has(hashU(p.name + '_CHUNK'))).map(p => ({ part: p, id: hashU(p.name + '_CHUNK'), name: this.label(p).replace(/ Brush$/, ''), cat: p.a.Category.replace('TECategory_', ''), theme: Math.floor(p.a.Theme ?? 0) }));
    this.styles = of('TrackStyle').filter(p => p.a.Theme && this.have.has('THEME0' + Math.floor(p.a.Theme))).map(p => ({ part: p, name: this.label(p).replace(/ Style.*$/, ''), theme: Math.floor(p.a.Theme), style: p.a.Style, area: p.a.Area, cat: p.a.Category || '', icon: p.a.Icon, type: p.a.SupportedTypes || '' }));
    this.covers = of('GroundCoverChannel');
  }
  /** What a moving prop can be set to, with the game's own limits. */
  settings(b) {
    if (!b) return []; const l = this.slots.get(b + 'Params') || [];
    return l.map(i => this.byId.get(i)).filter(p => p && p.a.Scope !== 'Hidden').map(p => { const a = p.a, own = p.name.replace(/^.*?_/, ''), n = [1, 2, 3, 4, 5, 6, 7, 8, 9].findIndex(j => !a['Name' + j]); return { key: p.name.split('_').pop() === p.name ? p.name : p.a.Name || p.name, part: p, name: this.text('DYNAMIC_PROP_' + own) || pretty(p.name).replace(/^.*?(?=On |Set )/, ''), type: String(a.KInD || a.Widget || ''), widget: String(a.Widget || ''), def: a.Default ?? '0', min: +a.Minimum || 0, max: +a.Maximum || 0, step: +a.Increment || 0, names: Array.from({ length: n }, (_, j) => this.text('DYNAMIC_PROP_ENUM_' + a['Name' + (j + 1)]) || a['Name' + (j + 1)]), link: a.Connection }; });
  }
  /** What one of a prop's settings is, as a number: by the end of its name ('PauseTime'). */
  value(p, k, name) { const s = k.settings.find(s => s.key.endsWith('_' + name)); if (!s) return 0; const v = p.values?.[hashU(s.part.name)] ?? p.values?.[hashU(s.key)] ?? s.def; return v === true || /^true$/i.test(v) ? 1 : +v || 0; }
  packOf(t) { const n = t === 0 ? 'GLOBAL' : t < 8 ? 'THEME0' + t : t === 99 ? 'THEME99' : t >= 20 && t <= 30 ? 'TRACKPACK' + String(t - 19).padStart(2, '0') : t >= 32 && t <= 35 ? 'TRACKSTYLEPACK0' + (t - 31) : ''; return !n ? '' : this.have.has(n) ? n : [...this.have.keys()].find(k => k.startsWith(n + '_')) || ''; }
  packName(t) { return t === 0 ? 'All themes' : THEME_NAMES[t] || (t >= 20 && t <= 30 ? cap(STYLES[t - 20]) : t >= 32 && t <= 35 ? cap(SETS[t - 32]) : 'Other'); }
  path(p, f) { const n = this.have.get(p) || p; return `/game/${DIR}${n}/${p}${f}`; }
  /** A model pack, kept once read. */
  pack(p) { let q = this.packs.get(p); if (!q) { q = { p: get(this.path(p, 'MODELPACKSTREAMING.BIN')).then(d => q.now = modelPack(d)).catch(() => q.now = { models: new Map(), buffers: new Map(), materials: new Map() }) }; this.packs.set(p, q); } return q.p; }
  /** A texture pack. Only a few are kept in memory at once. */
  bin(p) {
    let q = this.bins.get(p); if (q) { this.bins.delete(p); this.bins.set(p, q); return q.p; }
    q = { p: Promise.all([get(this.path(p, 'TEXTUREPACK.PERM.IDX')), get(this.path(p, 'TEXTUREPACK.PERM.BIN'))]).then(([i, d]) => q.now = { index: texturePack(i, d), data: d }).catch(() => q.now = { index: new Map(), data: new Uint8Array() }) };
    this.bins.set(p, q); for (const k of this.bins.keys()) { if (this.bins.size <= 5) break; if (k !== 'GLOBAL' && k !== p) this.bins.delete(k); } return q.p;
  }
  model(name, pack) { const id = typeof name === 'number' ? name : hashU(name), k = pack + id; let q = this.models.get(k); if (!q) { q = (async () => { for (const p of new Set([pack, 'GLOBAL', 'THEME99'])) { if (!this.have.has(p)) continue; const q = await this.pack(p); let m = readModel(q, id); if (!m) continue; if (typeof name !== 'number' && !m.meshes.some(solid)) { const clear = m.meshes.some(x => x.textures.length && x.textures.every(t => CLEAR.has(t.id))), own = clear && (await this.moves.whole(name))?.bones.some(b => /_GEO$/i.test(b.name)); if (!own) for (const e of ['_GEO', '01_GEO', '_01_GEO']) { const g = readModel(q, hashU(name + e)); if (g) { m = { ...g, min: m.min, max: m.max, ...clear ? { min: g.min.map((v, i) => Math.min(v, m.min[i])), max: g.max.map((v, i) => Math.max(v, m.max[i])), touch: { min: m.min, max: m.max } } : {} }; break; } } } return { ...m, pack: p }; } return null; })(); this.models.set(k, q); } return q; }
  /** What the game paints on the ground for a model, if it does (decals.js). */
  decal(model) { return typeof model === 'string' ? decalOf(this.decals, model) : undefined; }
  /** Everything you see of a road piece. Most are made of several models, dirt roads are only painted on. */
  async roadModel(part, pack) {
    const a = part.a, out = { meshes: [], pack, min: [-14, 0, -1], max: [14, 20, 2] }; let first = true;
    for (const n of ['Model', 'Model1', 'Model2', 'Model3', 'Model4', 'Model5', 'Model6', 'Model7', 'Model8'].map(k => a[k]).filter(Boolean)) { const m = await this.model(n, pack); if (!m) continue; const l = m.meshes.filter(x => solid(x) && !/transparent|invisible/i.test(x.material)); if (!l.length) continue; out.meshes.push(...l); out.pack = m.pack; for (let i = 0; i < 3; i++) { out.min[i] = first ? m.min[i] : Math.min(out.min[i], m.min[i]); out.max[i] = first ? m.max[i] : Math.max(out.max[i], m.max[i]); } first = false; }
    const b = a.Brush && this.byName.get(a.Brush)?.a; if (b?.DiffuseTexture && /DirtRoad/i.test(b.DiffuseTexture)) out.meshes.push({ ...strip(), textures: [{ slot: 0xdce06689, id: b.DiffuseTexture + '|' + b.MaskTexture }], material: 'paint' });
    return out;
  }
  async texture(id, pack) { for (const p of new Set([pack, 'GLOBAL', 'THEME99'])) { if (!this.have.has(p)) continue; const b = await this.bin(p), t = b.index.get(id); if (t) return { ...t, data: b.data.subarray(t.at, t.at + t.size) }; } return this.common(id); }
  /** A picture that is in no track's pack: plain black for chrome, reflections and such. */
  async common(id) { const d = await get('/api/res/picture/' + id).catch(() => null); if (!d) return null; const v = view(d), n = d.subarray(16, 64); return { w: v.getInt32(0, true), h: v.getInt32(4, true), mips: v.getInt32(8, true), dxt: v.getInt32(12, true), name: String.fromCharCode(...n.subarray(0, Math.max(0, n.indexOf(0)))), kind: d[57], cut: [0, .42, -1, -3][d[58]] || 0, data: d.subarray(64) }; }
  /** Any prop a track may hold, also ones the menus leave out. */
  kind(id) {
    let k = this.kinds.get(id); if (k !== undefined) return k; const p = this.byChunk.get(id) || this.parts.find(q => hashU(q.name) === id && q.a.NumProps); k = null;
    if (p) { const theme = Math.floor(p.a.Theme ?? 0), pieces = p.a.NumProps ? groupPieces(p, this.byName) : [{ name: p.name, model: p.a.Model, pin: p.a.Brush, pad: p.a.BrushHeightScale }]; if (pieces.length) { k = { part: p, id, name: this.label(p), theme, cat: p.a.Category || '', catName: 'Other', kind: 'Scene', group: !!p.a.NumProps, pack: this.packOf(theme) || 'GLOBAL', look: this.packName(theme), pieces, hidden: true, behaviour: this.behaviours.get((p.a.Model || p.name).toLowerCase()) }; k.settings = this.settings(k.behaviour); } }
    this.kinds.set(id, k); return k;
  }
  def(k) { return { like: k.like, name: k.part.name, id: k.id, pieces: this.noPins /* (in the ModSpot no prop shapes the ground) */ ? k.pieces.map(q => ({ ...q, pin: null })) : k.pieces, values: k.settings.map(s => [s.key, s.def]) }; }
}
/** Trees and some others keep only a simple block for collisions under their own name, and what you see under a second one. */
const CLEAR = new Set(['GEN_TRANSPARENT_1_D', 'GEN_TRANSPARENT_RED_D'].map(hashU)), solid = x => x.textures.length > 1 || x.textures.length > 0 && !/collision/i.test(x.material) && !CLEAR.has(x.textures[0].id); // (and jumps, vents and trampolines the place where they catch a kart) (collision shapes have no pictures, or one)
/** A flat stretch of road, 20 m long, for the painted ones. */
function strip() { const X = 10, Y = 10, n = (X + 1) * (Y + 1), pos = new Float32Array(3 * n), normal = new Float32Array(3 * n), uv = new Float32Array(2 * n), index = []; for (let j = 0, k = 0; j <= Y; j++) for (let i = 0; i <= X; i++, k++) { pos.set([(i / X - .5) * 25, j / Y * 20, .02], 3 * k); normal[3 * k + 2] = 1; uv.set([i / X, j / Y], 2 * k); if (i < X && j < Y) index.push(k, k + 1, k + X + 1, k + 1, k + X + 2, k + X + 1); } return { pos, normal, uv, color: new Uint8Array(4 * n).fill(200), index: new Uint32Array(index) }; }
const cap = s => s[0] + s.slice(1).toLowerCase().replace('colony', ' Colony').replace('world', ' World').replace('yard', 'yard');
/** The props a ready-made group is built from: name, place, size and turn, four in a row in the file. */
function groupPieces(p, byName) {
  const out = [], v = Object.values(p.a); let at = v.indexOf(p.a.NumProps) + 1;
  for (let i = 0; i < p.a.NumProps && at + 3 < v.length; i++, at += 4) { const [n, pos, size, turn] = v.slice(at, at + 4), q = byName.get(n); if (q?.a.Model && Array.isArray(pos)) out.push({ name: n, model: q.a.Model, pin: q.a.Brush, pad: q.a.BrushHeightScale, pos, size, turn, theme: Math.floor(q.a.Theme ?? 0) }); }
  return out;
}
/** The colour picture of a mesh. */
export const colourOf = m => (m.textures.find(t => t.slot === 0xdce06689) || {}).id || 0;
export { unpackDxt, hashU, view };
