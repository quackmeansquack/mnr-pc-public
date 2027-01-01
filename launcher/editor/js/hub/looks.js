// The surfaces a ModSpot can have: pictures the game has for its roads, walls and ground. Their names in a design say all about them (see build.js).
import { hashU } from '../pack.js';
import { THEME_NAMES } from '../game.js';
import { LOOKS, BARE, look } from './build.js';

const own = (list, size, light) => list.map(([name, tex, theme, s = size, l = light]) => [name, `${tex.toString(16)}.${theme}.${s}` + (l === 138 ? '' : '.' + l)]);
const LAID = [
  ['Roads', [['Asphalt', LOOKS.asphalt], ['Plain road', LOOKS.concrete], ...own([['Race HQ road', 0xf1b0736f, 99, 10], ['Farm road', 0xfb514171, 1], ['Temple road', 0x694b8e6b, 3], ['Seaside road', 0xdfa640b4, 3], ['Snowy road', 0x5fcff8bc, 6], ['City road', 0x49bf0de8, 7]], 8, 128)]],
  ['Paving', [['Cobblestone', LOOKS.paving], ...own([['Fountain tiles', 0xa56bfcb6, 99, 4], ['Concrete', 0x8d7c292e, 99, 6], ['Checkered', 0x671fc2ff, 99, 6], ['Grey brick', 0xbf953714, 1, 4], ['Broken brick', 0xd25c0517, 1, 6], ['Sandstone brick', 0xbc619033, 2, 6], ['Old stone', 0x8836ec6a, 5, 6], ['Temple brick', 0xe1a5cd8d, 5, 6], ['Wall tiles', 0xfeb9585b, 7, 4], ['Large brick 1', 0xd9ede148, 7, 6], ['Large brick 2', 0xdb8414c1, 7, 6], ['Large brick 3', 0xda5cb846, 7, 6], ['Small brick 1', 0xedf67561, 7, 5], ['Small brick 2', 0xef9f80e8, 7, 5], ['Small brick 3', 0xee472c6f, 7, 5]], 6, 138)]],
  ['Wood and metal', [['Planks', LOOKS.planks], ...own([['Dock wood', 0xfc30fd95, 99], ['Race HQ dock', 0xcdefebc5, 99, 8], ['Dock planks', 0xe43a8287, 99], ['Farm wood', 0x5f5f1cbf, 1], ['Seaside wood', 0xfb7d4883, 3], ['Old wood', 0x35197220, 5], ['Metal grate', 0x0c786cb1, 99], ['Grey metal', 0x3f6b1def, 99]], 4, 138)]],
  ['Plain colours', [['White', LOOKS.white], ['Red', LOOKS.red], ['Dark', LOOKS.dark], ...own([['Red cloth', 0x9deea0ed, 99], ['Blue cloth', 0xb022399a, 99], ['Purple cloth', 0x2c9835bb, 99]], 4, 138)]],
  ['Rock and sand', own([['Rocky ground', 0x17637b6c, 99, 8], ['Flower bed', 0x68069be7, 99, 4], ['Desert sand', 0xed1dfaeb, 2], ['Desert floor', 0x7595cb46, 2], ['Desert rock', 0x8bfebd14, 2], ['Lava rock', 0x4e583aed, 4], ['Snow', 0x63fef2e8, 6]], 12, 138)]];

/** [group, [[name, look]]] in the order of the panel. The last groups are the pictures of the track editor's ground brushes. */
export function surfaces(game) {
  const out = LAID.slice(); for (const t of game.themes) {
    const l = game.brushList.filter(b => b.cat === 'E3ColourBrush' && b.theme === t && !/_T[1-5]_Default/i.test(b.part.a.DiffuseTexture || '_T1_Default')).map(b => [b.name, `${hashU(b.part.a.DiffuseTexture).toString(16)}.${t}.16.150`]); if (l.length) out.push([`Ground: ${THEME_NAMES[t]}`, l]);
  } return out;
}
const same = (a, b) => { const x = look(a), y = look(b); return !!x && !!y && x.tex === y.tex && x.theme === y.theme; };
/** what the panel calls a surface */
export function nameOf(list, k) { if (k === BARE) return 'Bare ground'; for (const [, l] of list) for (const [n, q] of l) if (same(q, k)) return n; return 'Surface'; }
export { same };
/** a look with another tile size or light */
export const relook = (k, size, light) => { const q = look(k); if (!q) return k; const s = Math.round((size ?? q.size) * 10) / 10, l = Math.round(light ?? q.light); return `${q.tex.toString(16)}.${q.theme}.${s}${l === 138 ? '' : '.' + l}`; };
