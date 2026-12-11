'use strict';
const $ = id => document.getElementById(id);
const nf = new Intl.NumberFormat();
function el(tag, cls, text) { const e = document.createElement(tag); if (cls) e.className = cls; if (text != null) e.textContent = text; return e; }
function ago(sec) { sec = Math.max(0, sec); const d = Math.floor(sec / 86400), h = Math.floor(sec % 86400 / 3600), m = Math.floor(sec % 3600 / 60);
  return d ? `${d}d ${h}h` : h ? `${h}h ${m}m` : `${m}m`; }
function gb(b) { return (b / 1e9).toFixed(1) + ' GB'; }

async function get(path) {
  const r = await fetch(path, { cache: 'no-store', credentials: 'same-origin' });
  if (r.status == 401) { showLogin(); throw new Error('signed out'); }
  if (!r.ok) throw new Error((await r.json().catch(() => ({}))).error || r.status);
  return r.json();
}
async function post(path, body) {
  const r = await fetch(path, { method: 'POST', credentials: 'same-origin', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });
  const j = await r.json().catch(() => ({}));
  if (r.status == 401 && path != '/api/admin/login') { showLogin(); }
  if (!r.ok) throw new Error(j.error || `Failed (${r.status})`);
  return j;
}
function say(id, text, good) { const m = $(id); m.textContent = text; m.className = 'msg ' + (good ? 'ok' : 'bad'); }

/* sign in */
let timer = null;
function showLogin() { clearInterval(timer); timer = null; $('panel').hidden = true; $('logout').hidden = true; $('loginBox').hidden = false; $('pw').focus(); }
function showPanel() { $('loginBox').hidden = true; $('panel').hidden = false; $('logout').hidden = false; refresh(); loadLog();
  if (!timer) timer = setInterval(refresh, 10000); }
$('loginForm').onsubmit = async e => {
  e.preventDefault(); $('loginMsg').textContent = '';
  try { await post('/api/admin/login', { password: $('pw').value }); $('pw').value = ''; showPanel(); }
  catch (err) { $('loginMsg').textContent = err.message; $('pw').select(); }
};
$('logout').onclick = async () => { try { await post('/api/admin/logout', {}); } catch {} showLogin(); };

/* overview */
async function refresh() {
  let o; try { o = await get('/api/admin/overview'); } catch { return; }
  const up = o.service == 'active', busy = o.service == 'activating' || o.service == 'deactivating';
  const allUp = up && o.processes.filter(p => ['PLGarage', 'Bombd', 'MariaDB'].includes(p.name)).every(p => p.running);
  $('state').className = 'state ' + (busy ? 'mid' : allUp ? 'on' : up ? 'mid' : 'off');
  $('stateText').textContent = busy ? (o.service == 'activating' ? 'Starting…' : 'Stopping…') : allUp ? 'Running' : up ? 'Partly running' : 'Stopped';

  const sv = $('services'); sv.replaceChildren();
  for (const p of o.processes) { const li = el('li'); li.append(el('span', p.running ? 'ok' : 'bad', p.running ? '●' : '○'), el('span', 'grow', p.name),
    el('span', 'mute', p.running && p.started ? 'up ' + ago(o.now - p.started) : 'not running')); sv.append(li); }
  for (const p of o.ports) { const li = el('li'); li.append(el('span', p.open ? 'ok' : 'bad', p.open ? '●' : '○'), el('span', 'grow', `${p.name}`),
    el('span', 'mute', `port ${p.port} ${p.open ? 'open' : 'closed'}`)); sv.append(li); }

  const on = $('online'); on.replaceChildren();
  if (!o.online.length) on.append(el('li', 'mute', 'Nobody online.'));
  for (const p of o.online) { const li = el('li'), b = el('button', 'btn sm', 'Ban'); b.onclick = () => ban(p.name, true);
    li.append(el('span', 'grow', p.name), el('span', 'mute', `${p.mode} · ${ago(o.now - p.since)}`), b); on.append(li); }
  const t = o.totals; $('totals').textContent = `${nf.format(t.accounts || 0)} accounts · ${t.players_week || 0} players and ${t.races_week || 0} races this week · ` +
    `${nf.format(o.creations.shared)} shared creations, ${nf.format(o.creations.archive)} in the archive`;

  const m = $('machine'); m.replaceChildren();
  const add = (a, b) => { const li = el('li'); li.append(el('span', 'grow', a), el('span', 'mute', b)); m.append(li); };
  if (o.disk) add('Disk free', `${gb(o.disk.free)} of ${gb(o.disk.total)}`);
  add('Latest backup', o.backups.length ? new Date(o.backups[0].time * 1000).toLocaleString() : 'none');
  add('Discord alerts', o.webhook ? 'on' : 'off');

  const bn = $('banned'); bn.replaceChildren();
  for (const p of o.banned) { const li = el('li'), b = el('button', 'btn sm', 'Unban'); b.onclick = () => ban(p.name, false); li.append(el('span', 'grow', p.name), b); bn.append(li); }
  const hd = $('hidden'); hd.replaceChildren();
  for (const c of o.hidden) { const li = el('li'), b = el('button', 'btn sm', 'Show'); b.onclick = () => hide(c.id, false);
    li.append(el('span', 'grow', `${c.name} by ${c.creator}`), el('span', 'mute', '#' + c.id), b); hd.append(li); }
  if (document.activeElement !== $('notice')) $('notice').value = o.notice || '';

  const ev = $('events'); ev.replaceChildren();
  if (!o.events.length) ev.append(el('li', 'mute', 'Nothing yet.'));
  for (const e of o.events.slice(0, 25)) { const li = el('li'); li.append(el('span', 'grow', e.text), el('span', 'mute', ago(o.now - e.ts) + ' ago')); ev.append(li); }
  const au = $('audit'); au.replaceChildren();
  for (const a of o.audit.slice(0, 30)) { const tr = el('tr'); tr.append(el('td', null, a.time), el('td', null, a.what)); au.append(tr); }
  $('updated').textContent = 'Updated ' + new Date().toLocaleTimeString();
}

/* actions */
async function act(body, msgId) {
  try { const r = await post('/api/admin/action', body); say(msgId, r.message, true); refresh(); return true; }
  catch (e) { say(msgId, e.message, false); return false; }
}
document.querySelectorAll('[data-act]').forEach(b => b.onclick = async () => {
  const a = b.dataset.act;
  if (a != 'start' && !confirm(`${a == 'stop' ? 'Stop' : 'Restart'} the game server? Everyone online is disconnected.`)) return;
  document.querySelectorAll('[data-act]').forEach(x => x.disabled = true);
  await act({ action: a }, 'serverMsg');
  setTimeout(() => document.querySelectorAll('[data-act]').forEach(x => x.disabled = false), 5000);
  setTimeout(refresh, 3000); setTimeout(refresh, 15000);
});
function ban(name, on) { if (on && !confirm(`Ban ${name}?`)) return; act({ action: 'ban', name, on }, 'banMsg'); }
function hide(id, on) { act({ action: 'hide', id, on }, 'hideMsg'); }
$('banBtn').onclick = () => { const n = $('banName').value.trim(); if (!n) return say('banMsg', 'Enter a player name.'); ban(n, true); };
$('hideBtn').onclick = () => { const m = $('hideId').value.match(/(\d+)\s*$/); if (!m) return say('hideMsg', 'Enter a creation id or link.');
  if (confirm(`Hide creation ${m[1]}?`)) hide(+m[1], true); };
$('noticeBtn').onclick = () => act({ action: 'notice', text: $('notice').value }, 'noticeMsg');
$('noticeClear').onclick = () => { $('notice').value = ''; act({ action: 'notice', text: '' }, 'noticeMsg'); };
$('announceBtn').onclick = async () => { const t = $('announce').value.trim(); if (!t) return say('announceMsg', 'Write something first.');
  if (!confirm('Post this to the Discord channel?')) return; if (await act({ action: 'announce', text: t }, 'announceMsg')) $('announce').value = ''; };

/* log */
async function loadLog() {
  const q = new URLSearchParams({ src: $('logSrc').value, level: $('logLevel').value, q: $('logQ').value.trim() });
  let r; try { r = await get('/api/admin/log?' + q); } catch (e) { $('log').textContent = "Couldn't read the log: " + e.message; return; }
  const box = $('log'); box.replaceChildren();
  for (const l of r.lines) { const d = el('div', l.level == 'error' ? 'error' : l.level == 'warn' ? 'warn' : '', `${l.ts ? new Date(l.ts * 1000).toLocaleTimeString() : ''} ${l.source ? '[' + l.source + '] ' : ''}${l.text}`); box.append(d); }
  if (!r.lines.length) box.textContent = 'Nothing matches.';
  box.scrollTop = box.scrollHeight;
}
$('logBtn').onclick = loadLog; $('logSrc').onchange = loadLog; $('logLevel').onchange = loadLog;
$('logQ').onkeydown = e => { if (e.key == 'Enter') loadLog(); };

/* start: signed in already? */
get('/api/admin/overview').then(showPanel, () => showLogin());
