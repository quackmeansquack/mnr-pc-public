// The game's own list of parts (GLOBAL-KART/PARTS.BIN) and their display names (LOCALIZATION/ENGLISH.XML).
import { hash, hashU, records, view } from './pack.js';

const KEYS = {}; for (const k of 'visible DefType Sorted Developer Limit description Brush Brush1 Brush2 Brush3 Brush4 length Area Theme Category HeightModel HeightBlendMode HeightTexture HeightShader NOISEMAP1 NoiseMap2 Frequency MinScale MaxScale ScaleFactor DiffuseTexture DetailTexture DiffuseModel DiffuseBlendMode DiffuseShader DetailModel DetailShader PhysicsModel PhysicsTexture PhysicsShader MaskTexture MaxInstances GroundCoverModel GroundCoverTexture GroundCoverShader Hidden SurfaceLayerOverride GeoMaskShader GeoMaskModel Model DeveloperTag TriggerRadiusScale CentreOfMass BrushHeightScale WaterProp ScatterDist ScatterRot ScatterScale BrushFlow BoundsScale OrientToMovement MultiItemSpray MultiItemWeight Icon Style SupportedStyles SupportedTypes PartType Tracked Type LayerOverride Transition BrushColourScale InitFunction CloseFunction ResetFunction UpdateFunction CollisionFunction TriggerFunction NetworkManaged PropType DisabledDuringCountdown AllowConnection AllowOnExit TriggerExitFunction EditFunction Scope KInD Default Minimum Maximum Increment NumNames Widget Connection NumProps Model1 Model2 Model3 Model4 Model5 Model6 Name1 Name2 Name3 Name4 Name5 Name6 Name7 Name8'.split(' ')) KEYS[hash(k)] = KEYS[hashU(k)] = k;
/** Reads every part: { name, id, a: { key: value } }. Unknown keys are kept under their number. */
export function readParts(file, names = {}) {
  const d = [...records(file)][0].data, v = view(d); let o = 0x40; const n = v.getUint32(o); o += 4; const out = [];
  const str = () => { let s = ''; for (;;) { const c = d[o++]; if (!c) break; s += String.fromCharCode(c); } o = o + 3 & ~3; return s; };
  for (let i = 0; i < n; i++) {
    const m = v.getUint32(o); o += 4; const p = { name: str(), a: {} };
    for (let k = 0; k < m; k++) {
      const key = v.getUint32(o), t = v.getUint32(o + 4); o += 8; let x;
      if (t === 0) { x = v.getInt32(o); o += 4; } else if (t === 1) { x = v.getUint32(o); o += 4; } else if (t === 2) { x = v.getFloat32(o); o += 4; }
      else if (t === 3) { x = [0, 4].map(q => v.getFloat32(o + q)); o += 8; } else if (t === 4) { x = [0, 4, 8].map(q => v.getFloat32(o + q)); o += 12; } else if (t === 5) { x = [0, 4, 8, 12].map(q => v.getFloat32(o + q)); o += 16; }
      else if (t === 7) x = str(); else throw new Error('part ' + p.name + ': value type ' + t + ' at ' + o);
      p.a[KEYS[key] || names[key] || key.toString(16)] = x;
    }
    p.id = hashU(p.name); out.push(p);
  }
  return out;
}
/** The second list of the same file: which parts go in which slot. Map(slot name -> [part ids]) */
export function readSlots(file) {
  const d = [...records(file)][1].data, v = view(d), out = new Map(); let o = 0x40; const n = v.getUint32(o); o += 4;
  for (let i = 0; i < n; i++) {
    const count = v.getUint32(o + 8); o += 12; let s = ''; for (;;) { const c = d[o++]; if (!c) break; s += String.fromCharCode(c); } o = o + 3 & ~3;
    const ids = []; for (let k = 0; k < count; k++, o += 4) ids.push(v.getUint32(o)); if (!out.has(s) || ids.length) out.set(s, ids);
  }
  return out;
}
/** Which behaviour each moving prop has: '<model>\0<Something>Behaviour\0' in a pack's CHUNKS.BIN. */
export function readBehaviours(file, out = new Map()) {
  const s = new TextDecoder('latin1').decode(file); for (const m of s.matchAll(/([A-Za-z0-9_]{3,60})\0+([A-Za-z0-9]{3,40})Behaviour\0/g)) for (let i = 0; i < 4; i++) { const k = m[1].slice(i).toLowerCase(); if (!out.has(k)) out.set(k, m[2]); } return out; // a byte of the size before it can look like a letter
}
export function readTexts(xml) {
  const m = new Map(); for (const x of xml.matchAll(/<entry key="([^"]+)"\s+value="([^"]*)"/g)) m.set(x[1].toLowerCase(), x[2].replace(/&amp;/g, '&').replace(/&lt;/g, '<').replace(/&gt;/g, '>').replace(/&quot;/g, '"').replace(/&apos;|&#39;/g, "'"));
  return m;
}
