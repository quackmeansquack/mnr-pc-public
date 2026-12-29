// The names over the drivers, the way the game shows them (its PLAYERNAMES screen): a bubble as wide as the name, an arrow under it that points
// at the driver, and the name in the game's own letters. The bubble comes from the player's own copy of the game. They don't fade with the distance.
import { hashU } from './pack.js';
import { unpackDxt } from './models.js';

const { min, max } = Math, LINES = 720, FONT = '22px "ModNation Body","Segoe UI",sans-serif';
/** Where the parts are from the point over the driver, in lines of the game's 720: the bubble's top, its height, the ends that keep their width, the room beside a name, the narrowest one, and the middle of the letters. */
const TOP = -88, HIGH = 64, LEFT = 27, RIGHT = 28, ROOM = 50, LEAST = 120, MIDDLE = -47;

/** One of the game's own pictures, by its name. */
export async function picture(get, name) {
  const d = await get('/api/res/picture/' + hashU(name)); if (!d) return null; const v = new DataView(d.buffer, d.byteOffset), w = v.getInt32(0, true), h = v.getInt32(4, true), dxt = v.getInt32(12, true), p = dxt ? d.subarray(64) : d.slice(64, 64 + 4 * w * h), c = document.createElement('canvas'); c.width = w; c.height = h;
  if (!dxt) for (let i = 0; i < p.length; i += 4) { const a = p[i]; p[i] = p[i + 1]; p[i + 1] = p[i + 2]; p[i + 2] = p[i + 3]; p[i + 3] = a; } // (plain ones begin with how see-through a point is)
  c.getContext('2d').putImageData(new ImageData(new Uint8ClampedArray(dxt ? unpackDxt(p, w, h, dxt) : p), w, h), 0, 0); return c;
}

export class Tags {
  /** get(path): a file of the launcher's; ready: called when the bubble is there. */
  constructor(get, ready) { this.bubble = null; Promise.all([this.load(get).catch(e => console.warn('Name tags without the bubble of the game', e)), document.fonts?.load(FONT)]).then(() => ready?.()); }
  async load(get) { this.bubble = await picture(get, 'NAMEBUBBLES'); }
  /** Draws them, the furthest first. l: { x, y: the point over the driver on the screen, d: how far away, name, dots: a colour and how many }; high: of the picture. */
  draw(x, l, high) {
    x.save(); x.font = FONT; x.textAlign = 'center'; x.textBaseline = 'middle'; l.sort((a, b) => b.d - a.d); const all = max(.62, min(1.6, high / LINES));
    for (const n of l) {
      const k = all * max(.5, min(1, 28 / max(1, n.d))), tw = x.measureText(n.name).width + 4, w = tw > 100 ? tw + ROOM : LEAST, b = this.bubble; x.save(); x.translate(n.x, n.y); x.scale(k, k);
      x.fillStyle = 'rgba(255,255,255,.2)'; x.beginPath(); x.moveTo(-22.6, -25); x.lineTo(22.6, -25); x.lineTo(0, -2.3); x.closePath(); x.fill();
      if (b) { const q = b.width / 128, m = b.width - (LEFT + RIGHT) * q; x.drawImage(b, 0, 0, LEFT * q, b.height, -w / 2, TOP, LEFT, HIGH); x.drawImage(b, LEFT * q, 0, m, b.height, LEFT - w / 2, TOP, w - LEFT - RIGHT, HIGH); x.drawImage(b, b.width - RIGHT * q, 0, RIGHT * q, b.height, w / 2 - RIGHT, TOP, RIGHT, HIGH); }
      else { x.fillStyle = 'rgba(12,12,14,.68)'; x.beginPath(); x.roundRect(-w / 2 + 8, TOP + 20, w - 16, 43, 12); x.fill(); }
      x.shadowColor = '#000'; x.shadowBlur = 5 * k; x.fillStyle = '#fff'; x.fillText(n.name, 0, MIDDLE); x.shadowBlur = 0;
      if (n.dots) for (let i = 0; i < n.dots[1]; i++) { x.beginPath(); x.arc((i - (n.dots[1] - 1) / 2) * 13, TOP + 10, 4.5, 0, 7); x.fillStyle = n.dots[0]; x.fill(); x.lineWidth = 1.5; x.strokeStyle = '#000a'; x.stroke(); }
      x.restore();
    }
    x.restore();
  }
}
