// What every ModSpot must have, exactly once: the game looks each of these up by name. Without one its station does not work;
// of two, only the first works and the other is scenery that does nothing (both seen in the game, 2027-01-01).
import { hashU } from '../pack.js';
const two = n => String(n).padStart(2, '0');
/** [what the player calls it, the parts that belong to it] */
export const NEEDS = [
  ['Create station', ['PROP_AI_ModStationTrigger_01']],
  ['Shop', ['AI_ShopStationTrigger_01', 'PROP_AI_ShopStationTrigger_01']],
  ['Share station', ['AI_ShareStationTrigger_01']],
  ['Career gate', ['PROP_RC_Gate_Career', 'PROP_AI_CareerTrigger_01']],
  ['Single player gate', ['PROP_RC_Gate_SingleP', 'PROP_AI_QuickRaceTrigger_01']],
  ['Online gate', ['PROP_RC_Gate_Online', 'PROP_AI_GameLobbyTrigger_01']],
  ['Split screen gate', ['PROP_RC_Gate_Split', 'AI_SplitScreenTrigger_01']],
  ...[1, 2, 3, 5, 6, 7, 8].map(n => ['Character statue ' + n, ['AI_CharTrigger_' + two(n)]]),
  ...[1, 2, 3, 5, 6].map(n => ['Kart statue ' + n, ['AI_KartTrigger_' + two(n), ...(n === 6 ? ['AI_PushKart_06'] : [])]]),
  ['Screens', ['PROP_AI_ModSpotScreen_01', 'PROP_AI_ModSpotScreen_02']],
  ['Crowd areas', [1, 2, 3].map(n => 'PROP_AI_CircleOfInfluence_' + two(n))],
  ['Start area', ['AI_SpawnVolumeTrigger_01']]];
const OF = new Map(NEEDS.flatMap(([label, parts]) => parts.map(p => [hashU(p + '_CHUNK') >>> 0, label])));
/** the thing a prop type belongs to, or undefined: what has one can be moved, but not deleted or copied */
export const needed = type => OF.get(type >>> 0);
/** what is wrong with a list of prop types: { missing: [names], twice: [names] } */
export function check(types) { const n = new Map(); for (const t of types) n.set(t >>> 0, (n.get(t >>> 0) || 0) + 1); const missing = new Set(), twice = new Set(); for (const [id, label] of OF) { const c = n.get(id) || 0; if (!c) missing.add(label); else if (c > 1) twice.add(label); } return { missing: [...missing], twice: [...twice] }; }
/** the same in words, or '' */
export function problem(types) { const { missing, twice } = check(types), l = []; if (missing.length) l.push('This ModSpot needs: ' + missing.join(', ') + '.'); if (twice.length) l.push('Only one of each can be there: ' + twice.join(', ') + '.'); return l.join(' '); }
