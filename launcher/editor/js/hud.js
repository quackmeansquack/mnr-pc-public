// The game's race screen over a replay: the place, the lap and the time, the boost meter, the weapon with its level, the bar with everybody's heads and the
// little map. Where the parts are, their sizes and colours are the ones of the game's own screen (RACINGHUD, 1280 x 720), its pictures come from the
// player's own copy of the game, and the heads are pictures of the drivers in the replay.
import { STATE } from './replay.js';
import { picture } from './tags.js';

const { min, max, abs, floor, ceil, round, hypot, PI } = Math, clamp = (v, a, b) => min(b, max(a, v)), FONT = '"ModNation Title",Impact,"Arial Narrow",sans-serif', ALL = 'POSTRACE_FIRST POSTRACE_SECOND POSTRACE_THIRD LAPFLAG_START LAPFLAG_REGULAR LAPFLAG_SECONDLAST LAPFLAG_FINAL LEADERMAPBACKING LEADERMAPSHIELD SKULLHIT_ICON FINISHLINE BOOSTMETERBACKING BOOSTMETERGLOW WEAPONBACKING';
/** What each class is called in the pictures, the colour of its name, the names of its levels, and the colour of the three marks. */
const ARMS = [null, ['GUN', [230, 20, 20], ['Straight Shot', 'Swarm', 'Hydra'], [220, 0, 0]], ['BOLT', [255, 89, 191], ['Bolt', 'Chain Bolt', 'Bolt Storm'], [235, 0, 130]], ['SONIC', [0, 209, 242], ['Sonic Bomb', 'Sonic Cannon', 'Sonic Rift'], [40, 170, 225]], ['SUPERCRG', [179, 235, 0], ['Jumpstart', 'Supercharger', 'Warp'], [125, 210, 0]]];
const TICKS = ['M27.45 8.05Q22.65 4.45 18.65 0L0 0Q4.4 5.75 7.1 8.05Z', 'M0 0Q2.8 5.6 6.35 10.7L23.9 10.7Q19.95 5.6 17.3 0Z', 'M21.3 14.75Q18.4 7.6 17.35 0L0 0Q.55 4 1.55 7.4Q2.6 10.8 4.5 14.75Z'], TICK = [[1083.1, 659.6], [1076.8, 644.6], [1067.2, 623.2]];
const METER = 'M76.9-106.3L78.75-106.1Q81-105.7 82.9-104.7Q88.85-101.55 88.85-93.65L88.8 116.75Q88.55 118.8 87.75 120.5Q85.2 125.9 77.8 125.9Q70.45 125.9 67.6 120.5Q66.7 118.8 66.35 116.75L66.2 115.05Q66.55 39.85 53.55-22.9Q45.05-63.7 32.15-94.1Q30-99.35 32.25-102.75Q34.6-106.3 40.65-106.3Z', MARKS = 'M47.35-48.8L88.55-48.8L88.55-44.2L48.55-44.2ZM88.7 12.9L59.7 12.9L59.1 8.3L88.7 8.3ZM88.6 70L65.2 70L64.8 65.4L88.6 65.4Z';
const css = (c, a = 1) => `rgba(${c[0]},${c[1]},${c[2]},${a})`, nth = n => n % 100 > 10 && n % 100 < 14 ? 'th' : ['th', 'st', 'nd', 'rd'][n % 10] || 'th';
/** The bar: where the followed head is, how far one metre is, where heads begin to fade and where they are gone, how near they move aside and how far.
 *  The map: where the followed racer is, how long one metre is, where the road begins to fade and where it ends. All measured in the game. */
export const BAR = { x: 152.6, y: 414.7, k: 1.29, soft: 122, end: 215, near: 43, side: 32, line: 22.8 }, MAP = { x: 171.5, y: 133, k: .66, soft: 66, end: 84, lag: .2 };
/** The game keeps this far away from the edges of the picture. */
const EDGE = [26, 14];
/** What is at the right is a little smaller than its file says. */
const around = (x, X, Y, k = .957) => { x.translate(X, Y); x.scale(k, k); x.translate(-X, -Y); };

export class Hud {
  /** get(path): a file of the launcher's; ready: called when a picture is there. R: { racers, sum, at(i, s), lap: metres of one, whole: metres of the race (its progress goes to 1 over them), laps: how many (0: not known), path: the road's points in view axes [x, z], loop: does it end where it begins, start: the start line [[x, z], where the race goes], spot(s, t) } */
  constructor(get, ready, R) { Object.assign(this, R, { pics: {}, tints: new Map(), heads: [], hits: [], sides: new Map() }); this.meter = new Path2D(METER); this.marks = new Path2D(MARKS); this.ticks = TICKS.map(d => new Path2D(d)); const l = ALL.split(' '); for (let k = 1; k < 5; k++) for (let n = 1; n < 4; n++) l.push('POWERUP_' + ARMS[k][0] + n); Promise.all([...l.map(n => picture(get, n).then(c => this.pics[n] = c).catch(() => null)), document.fonts?.load('20px ' + FONT)]).then(() => ready?.()); }
  /** One of the pictures, in one colour where it is asked for. */
  pic(n, c) {
    const p = this.pics[n]; if (!p || !c) return p; const k = n + c; let t = this.tints.get(k); if (t) return t; t = document.createElement('canvas'); t.width = p.width; t.height = p.height; const x = t.getContext('2d'); x.drawImage(p, 0, 0); x.globalCompositeOperation = 'multiply'; x.fillStyle = css(c); x.fillRect(0, 0, t.width, t.height); x.globalCompositeOperation = 'destination-in'; x.drawImage(p, 0, 0); this.tints.set(k, t); return t;
  }
  text(x, s, X, Y, size, col, side = 'left') { x.font = `${size}px ${FONT}`; x.textAlign = side; x.textBaseline = 'alphabetic'; x.shadowColor = 'rgba(0,0,0,.85)'; x.shadowBlur = 5 * this.k; x.fillStyle = col; x.fillText(s, X, Y); x.shadowBlur = 0; }
  /** Draws it for racer s at t. x: a picture's context, wide: how wide that is, from and to: the lines it may use, left: where it begins. The bar and the map stay at the left end, the rest at the right one. */
  draw(x, t, s, wide, from, to, left = 0) {
    this.hits = []; const i = this.index(t), v = this.at(i, s); if (!v?.[0]) return; const k = min(wide / 1280, (to - from) / 720); this.box = { x: left, y: from, k }; this.k = k * x.getTransform().a; x.save(); x.translate(left, from); x.scale(k, k); x.imageSmoothingQuality = 'high';
    this.bar(x, t, i, s, v); if (this.path) this.map(x, t, s); x.translate(wide / k - 1280 - EDGE[0], EDGE[1]); this.top(x, t, i, s, v); x.translate(0, -EDGE[1]); this.boost(x, t, v); x.translate(0, -EDGE[1]); this.weapon(x, t, i, s, v); x.restore();
  }
  top(x, t, i, s, v) {
    const n = v[STATE.place], all = this.racers.filter((r, q) => r && this.at(i, q)?.[0]).length, big = this.pic(['', 'POSTRACE_FIRST', 'POSTRACE_SECOND', 'POSTRACE_THIRD'][n] || '');
    if (n > 0) { if (big) x.drawImage(big, 966.8 + [0, -16.6, -27, -25.2][n], 24.6 + [0, 2.7, 3, 3.6][n], 128, 128); else this.text(x, n, 1047, 90, 65, '#fff', 'right'); this.text(x, nth(n), 1055, 62, 27, '#afaabe'); this.text(x, '/' + all, 1051.5, 90, 27, '#fab400'); }
    const last = this.laps, lap = max(1, min(last || 99, this.lapOf(i, s))), flag = this.pic('LAPFLAG_' + (last && lap >= last ? 'FINAL' : lap === 1 ? 'START' : last && lap === last - 1 ? 'SECONDLAST' : 'REGULAR'));
    if (flag) x.drawImage(flag, 1159.2, 31.9, 64, 64); this.text(x, lap, 1161, 90, 65, '#afaabe', 'right'); if (last) this.text(x, '/' + last, 1164.7, 90.5, 27, '#fab400');
    const ms = max(0, v[STATE.time]) / 1000; this.text(x, `${floor(ms / 60)}:${(ms % 60).toFixed(2).padStart(5, '0')}`, 1206, 133, 33, '#fff', 'right');
  }
  /** The meter: only replays of newer versions know it. */
  boost(x, t, v) {
    const b = v[STATE.boost]; if (!b) return; x.save(); around(x, 1174, 369); const k = ((b & 2047) - 1) / 1000, does = b >> 11 & 3, back = this.pic('BOOSTMETERBACKING'), glow = this.pic('BOOSTMETERGLOW'); if (back) x.drawImage(back, 1128.1, 248.7, 128, 256); x.save(); x.translate(1114.8, 362.8);
    x.save(); x.clip(this.meter); const beat = .5 + .5 * Math.sin(t * PI * 2 / 1.7), c = does === 1 ? t % .2 < .1 ? [255, 255, 255] : [255, 225, 150] : does === 2 ? [225, 255, 170] : does === 3 ? t % .3 < .15 ? [235, 255, 190] : [128, 209, 0] : [255, 178 + 26 * beat, 4 + 20 * beat], y = 126 - 232.3 * k, g = x.createLinearGradient(0, -60, 0, 126); for (const [p, d] of [[0, 1], [.55, .97], [1, .76]]) g.addColorStop(p, css(c.map((q, i) => round(q * (1 - (1 - d) * (i ? 1.6 : 1)))))); x.fillStyle = g; x.fillRect(26, y, 64, 127 - y); x.restore(); x.fillStyle = 'rgba(255,255,255,.5)'; x.fill(this.marks);
    if (glow && does) { x.globalCompositeOperation = 'lighter'; x.globalAlpha = .45 + .25 * Math.sin(t * 14); x.drawImage(does > 1 ? this.pic('BOOSTMETERGLOW', [125, 210, 0]) : glow, 5.8, -122, 139.4, 278.7); } x.restore(); x.restore();
  }
  weapon(x, t, i, s, v) {
    const h = v[STATE.held], a = ARMS[h & 15], n = h >> 4 & 3; if (!a || !n) return; x.save(); around(x, 1142, 626); const back = this.pic('WEAPONBACKING'), p = this.pic('POWERUP_' + a[0] + n), col = css(a[1]); if (back) x.drawImage(back, 1014.9, 497.7, 256, 256); if (p) x.drawImage(p, 1084.7, 555.9, 128, 128);
    x.fillStyle = css(a[3]); for (let q = 0; q < n; q++) { x.save(); x.translate(...TICK[q]); x.fill(this.ticks[q]); x.restore(); }
    let j = i; const T = this.sum.t; while (j > 0 && T[i] - T[j] < 4 && (this.at(j, s)?.[STATE.held] & 63) === (h & 63)) j--; const age = t - T[j]; if (j && age < 3.6) { x.globalAlpha = clamp(min(age / .15, (3.6 - age) / .4), 0, 1); this.text(x, a[2][n - 1], 1058, 640, 24, '#fff', 'right'); this.text(x, 'Level ' + n, 1058, 670, 24, col, 'right'); x.globalAlpha = 1; } x.restore();
  }
  bar(x, t, i, s, v) {
    const back = this.pic('LEADERMAPBACKING'), off = d => d * BAR.k, seen = o => clamp((BAR.end - abs(o)) / (BAR.end - BAR.soft), 0, 1), go = w => w[STATE.progress] / 1e5 * this.whole, here = go(v); if (back) x.drawImage(back, BAR.x - 144.7, 157.2, 256, 545);
    const L = this.lap, mark = (d, line) => { x.globalAlpha = seen(off(d)); if (x.globalAlpha > 0) line(BAR.y + BAR.line - off(d)); x.globalAlpha = 1; }, fin = this.pic('FINISHLINE'), all = this.whole;
    for (let q = ceil((here - 180) / 100); q < (here + 190) / 100; q++) mark(q * 100 + 11.6 - here, y => { x.fillStyle = 'rgba(255,255,255,.45)'; x.fillRect(BAR.x - 19.3, y - 2, 38.6, 4); });
    for (let q = max(0, floor(here / L)); q <= here / L + 1; q++) mark(q * L - here, y => { if (fin && q * L > all - 9) x.drawImage(fin, BAR.x - 64, y - 16, 128, 32); else { x.fillStyle = 'rgba(255,255,255,.88)'; x.fillRect(BAR.x - 52, y - 7.5, 104, 15); } });
    const l = this.racers.map((r, q) => ({ q, v: r && this.at(i, q) })).filter(o => o.v?.[0]).sort((a, b) => (a.q === s) - (b.q === s) || a.v[STATE.progress] - b.v[STATE.progress]);
    for (const { q, v: w } of l) {
      const d = go(w) - here, o = q === s ? 0 : -off(d), y = BAR.y + o, e = q === s ? 0 : clamp((BAR.near + 3 - abs(d)) / 6, 0, 1), X = BAR.x + (e && e * BAR.side * this.side(i, s, q)), z = 1 - .2 * e, a = q === s ? 1 : max(.0, seen(o)); if (!a) continue; x.globalAlpha = a; const hit = w[STATE.hit] > 1;
      if (w[STATE.flags] & 2) { const g = x.createLinearGradient(0, y + 10, 0, y + 92); g.addColorStop(0, 'rgba(250,180,0,.95)'); g.addColorStop(1, 'rgba(250,180,0,0)'); x.globalCompositeOperation = 'lighter'; x.fillStyle = g; x.fillRect(X - 20.4, y + 10, 40.8, 82); x.globalCompositeOperation = 'source-over'; }
      const skull = hit && this.pic('SKULLHIT_ICON', [230, 20, 20]); if (skull) x.drawImage(skull, X - 40, y - 46, 80, 80);
      else if (this.heads[q]) x.drawImage(this.heads[q], X - 50 * z, y - 50 * z, 100 * z, 100 * z); else { x.fillStyle = q === s ? '#ff9a00' : '#f3f1ec'; x.beginPath(); x.arc(X, y, 14, 0, 7); x.fill(); }
      if (w[STATE.held] & 256) { const p = this.pic('LEADERMAPSHIELD', [250, 180, 0]); if (p) { x.globalCompositeOperation = 'lighter'; x.drawImage(p, X - 41.5, y - 41.5, 83, 83); x.globalCompositeOperation = 'source-over'; } }
      x.globalAlpha = 1; this.hits.push([q, this.box.x + X * this.box.k, this.box.y + y * this.box.k, 34 * this.box.k]);
    }
    this.hits.reverse();
  }
  /** On which side of the followed head another one is while the two are close, -1 to 1: where it last was clearly beside the followed racer. It slides over when that changes. */
  side(i, s, q) { let e = 0; for (let k = 0; k < 4; k++) e += this.beside(max(0, i - 5 * k), s, q) / 4; return e; }
  beside(i, s, q) {
    const k = i * 1e4 + s * 100 + q, was = this.sides.get(k); if (was) return was; let e = 0; for (let j = i, n = 0; j >= 0 && n < 150 && !e; j -= 6, n++) { const t = this.sum.t[j], a = this.spot(s, t), b = this.spot(q, t); if (!a || !b || !this.path) break; const w = this.over(b) - this.over(a); if (abs(w) > 2) e = w < 0 ? -1 : 1; }
    e ||= q < s ? -1 : 1; if (this.sides.size > 4e3) this.sides.clear(); this.sides.set(k, e); return e;
  }
  /** The point of the road that is nearest. */
  near(p) { let b = 0, d = 1e9; this.path.forEach((o, i) => { const q = hypot(o[0] - p.x, o[1] - p.z); if (q < d) { d = q; b = i; } }); return b; }
  /** How far to the right of the middle of the road something is. */
  over(p) { const P = this.path, n = P.length, b = this.near(p), a = P[max(0, b - 1)], c = P[min(n - 1, b + 1)], l = hypot(c[0] - a[0], c[1] - a[1]) || 1; return ((p.z - P[b][1]) * (c[0] - a[0]) - (p.x - P[b][0]) * (c[1] - a[1])) / l; }
  /** Where the camera behind a racer looks: where the kart looked in the moments before. */
  looks(s, t) { let X = 0, Z = 0; for (let k = 0; k < 16; k++) { const p = this.spot(s, max(this.sum.t[0], t - k * .1)), w = Math.exp(-k * .1 / MAP.lag); if (p) { X += p.f[0] * w; Z += p.f[2] * w; } } return Math.atan2(X, -Z); }
  /** The road around the kart, everybody on it, ahead is up. */
  map(x, t, s) {
    const me = this.spot(s, t); if (!me) return; const P = this.path, n = P.length, a = this.looks(s, t), c = Math.cos(a) * MAP.k, q = Math.sin(a) * MAP.k, R = MAP.end, to = (X, Z) => { X -= me.x; Z -= me.z; return [R + X * c + Z * q, R + Z * c - X * q]; }, k = this.k;
    const m = this.sheet ||= document.createElement('canvas'), w = ceil(2 * R * k); if (m.width !== w) m.width = m.height = w; const g = m.getContext('2d'); g.setTransform(1, 0, 0, 1, 0, 0); g.globalCompositeOperation = 'source-over'; g.clearRect(0, 0, w, w); g.setTransform(k, 0, 0, k, 0, 0);
    g.lineJoin = g.lineCap = 'round'; g.beginPath(); P.forEach((p, i) => g[i ? 'lineTo' : 'moveTo'](...to(p[0], p[1]))); if (this.loop) g.closePath(); g.strokeStyle = 'rgba(60,60,70,.35)'; g.lineWidth = 17.5; g.stroke(); g.globalCompositeOperation = 'destination-out'; g.strokeStyle = '#000'; g.lineWidth = 16; g.stroke(); g.globalCompositeOperation = 'source-over'; g.strokeStyle = 'rgba(255,255,255,.6)'; g.stroke();
    if (this.start) { const [o, d] = this.start, e = to(...o), u = [d[0] * c + d[1] * q, d[1] * c - d[0] * q], l = hypot(...u) || 1; g.save(); g.transform(u[0] / l, u[1] / l, -u[1] / l, u[0] / l, e[0], e[1]); for (let i = 0; i < 2; i++) for (let j = 0; j < 7; j++) { g.fillStyle = i + j & 1 ? '#fff' : '#111'; g.fillRect(i * 3.6 - 3.6, j * 3.4 - 11.9, 3.6, 3.4); } g.restore(); }
    const dot = (X, Y, r, l) => { const e = g.createRadialGradient(X - r * .3, Y - r * .35, 0, X, Y, r); l.forEach((h, i) => e.addColorStop(i / (l.length - 1), h)); g.fillStyle = e; g.beginPath(); g.arc(X, Y, r, 0, 7); g.fill(); };
    this.racers.forEach((r, j) => { const p = r && j !== s && this.spot(j, t); if (p) dot(...to(p.x, p.z), 7.5, ['#fff', '#dcd8e4', '#9d98aa']); });
    g.globalCompositeOperation = 'destination-in'; const f = g.createRadialGradient(R, R, MAP.soft, R, R, R); f.addColorStop(0, '#000'); f.addColorStop(1, 'transparent'); g.fillStyle = f; g.fillRect(0, 0, 2 * R, 2 * R); g.globalCompositeOperation = 'source-over'; dot(R, R, 10.7, ['#ffb52e', '#ff8a00', '#c85a00']);
    x.drawImage(m, MAP.x - R, MAP.y - R, 2 * R, 2 * R);
  }
  /** Whose head is at that place on the screen, or -1. */
  who(X, Y) { return this.hits.find(h => hypot(X - h[1], Y - h[2]) < h[3])?.[0] ?? -1; }
}
