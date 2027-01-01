// The ModSpot's own props. Most are not in the game's list of parts, so their names come from their models and, for stations, from needs.js.
import { hashU, view } from '../pack.js';
import { NEEDS, needed } from './needs.js';
import * as K from '../track.js';
import * as M from '../doc.js';
const NAMES = { PROP_TREECOCONUT_MS: 'Coconut palm', PROP_PLANT_PALMPLANTED: 'Planted palm', PROP_MS_TREEBASE: 'Tree planter', PROP_MS_FLAG: 'ModSpot flag', PROP_MS_RAMPMINI: 'Small ramp', PROP_MS_RAMP: 'Spin table', PROP_MS_ENTRANCEGATE: 'Entrance gate', PROP_FG_BALLOON: 'Balloon', PROP_CC_BALLOON: 'Balloon, creation station', PROP_RC_BALLOON: 'Balloon, racing', PROP_BOAT_MAST_T3: 'Boat mast', PROP_BOAT_SAIL_T3: 'Boat sail', PROP_STATUEBASE02: 'Statue base', PROP_COI_STATUESTAND: 'Statue stand', PROP_SEARCHLIGHTBEAM_01: 'Searchlight beam', ARC_BUILDINGHIGHRISE01: 'High-rise 1', ARC_BUILDINGHIGHRISE02: 'High-rise 2', ARC_BUILDINGHIGHRISE03: 'High-rise 3', MS_GROUND: 'The old ModSpot' };
export const GROUND = hashU('MS_Ground_CHUNK');
const nameAt = d => { let s = ''; for (let i = 0x1c; i < 0x40 && d[i]; i++) s += String.fromCharCode(d[i]); return s; };
/** Makes the props of the game's own ModSpot known to the page. t: its track */
export async function adopt(game, t) {
  game.noPins = true; if (game.hubNames) return; const names = game.hubNames = new Map(), pack = await game.pack('THEME99'), parts = new Map(NEEDS.flatMap(([, l]) => l.map(n => [hashU(n + '_CHUNK'), n]))), D = M.fromTrack(t, game.pieces);
  for (const p of D.props) {
    if (game.kind(p.type)) continue; const m = p.r.parts.find(r => r.id === K.ID.model), model = m ? view(m.data).getUint32(132) : 0, d = pack.models.get(model), shown = d && nameAt(d.data || d), name = shown || parts.get(p.type) || p.type.toString(16), need = needed(p.type);
    const k = { part: { name, a: {} }, id: p.type, name: NAMES[name] || need || name.replace(/^(PROP|AI|MS|ARC)_/, '').replace(/_/g, ' ').toLowerCase(), theme: 99, cat: 'TECategory_ModSpot', catName: 'ModSpot', kind: 'Scene', group: false, pack: 'THEME99', look: 'ModSpot', pieces: [{ name, model: shown || name }], settings: [], like: p, bare: !shown };
    game.kinds.set(p.type, k); names.set(name, k); if (!need && p.type !== GROUND) game.props.push(k);
  }
}
/** a kind by the name a design has for it */
export const kindOf = (game, n) => typeof n === 'number' ? game.kind(n) : game.hubNames.get(n) || game.kind(hashU(n + '_CHUNK')) || game.kind(hashU(n));
