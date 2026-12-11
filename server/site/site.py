#!/usr/bin/env python3
"""Public website for the MNR PC server (mnr.quackcraft.net): pages, a read-only public API, creation downloads,
share links with previews for Discord, and an optional Discord feed.

Runs beside the server panel on the Linux PC, as the mnr-server user, with the standard library only.

    site.py [--port 10092] [--bind 127.0.0.1]

Reads (never writes) the PLGarage database through the mariadb client, with the password from secrets.env.
Server status comes from the panel's /api/summary on 127.0.0.1:10090, cut down to public facts.
Creation files and pictures come from PLGarage on 127.0.0.1:10050.

site.env (beside this file, optional, keep it private: webhook addresses are secrets)
    SITE_URL=https://mnr.quackcraft.net
    CREATIONS_WEBHOOK=https://discord.com/api/webhooks/...   new creations uploaded on the server
    STATUS_WEBHOOK=https://discord.com/api/webhooks/...      server down / back up
"""
import argparse, html, io, json, os, re, subprocess, threading, time, urllib.parse, urllib.request, zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
SRV = os.environ.get('MNR_SRV', '/home/mnr-server/srv')
SECRETS = os.path.join(SRV, 'secrets.env')
PACKS = os.path.join(SRV, 'plgarage-app', 'mnrpc.packs.json')
PANEL = 'http://127.0.0.1:10090/api/summary'
PLG = 'http://127.0.0.1:10050'
STATIC = os.path.join(HERE, 'www')

TYPES = {2: 'TRACK', 6: 'CHARACTER', 7: 'KART'}
HIDDEN_STATUS = (1204, 1205)          # BANNED, ILLEGAL
ALLOW_ALL = 2                         # PrivacyType.AllowAll
SERVICES = ('PLGarage', 'Bombd', 'MariaDB')
MODES = (('competitive', 'Racing'), ('kartpark', 'Kart Park'), ('casual', 'Racing'), ('modspot', 'ModSpot'))


def env_file(path):
    out = {}
    try:
        for line in open(path, encoding='utf-8'):
            if '=' in line and not line.lstrip().startswith('#'):
                k, v = line.split('=', 1)
                out[k.strip()] = v.strip().strip('"\'')
    except OSError:
        pass
    return out


CONF = env_file(os.path.join(HERE, 'site.env'))
SITE_URL = CONF.get('SITE_URL', 'https://mnr.quackcraft.net').rstrip('/')


# ---------------------------------------------------------------- database (read only)

def unescape(s):   # mariadb --batch escapes \ \t \n \0 in values and prints NULL for null
    if s == 'NULL':
        return None
    return re.sub(r'\\(.)', lambda m: {'t': '\t', 'n': '\n', '0': '\0', '\\': '\\'}.get(m.group(1), m.group(1)), s)


def query(sql):
    pw = env_file(SECRETS).get('DBPW', '')
    r = subprocess.run(['mariadb', '-h', '127.0.0.1', '-u', 'plgarage', '--batch', '--skip-column-names', 'PLGarage', '-e', sql],
                       capture_output=True, text=True, env=dict(os.environ, MYSQL_PWD=pw), timeout=30)
    if r.returncode != 0:
        raise RuntimeError(r.stderr.strip()[:200])
    return [[unescape(c) for c in line.split('\t')] for line in r.stdout.split('\n') if line]


def fix_text(s):
    """Names in the archive were stored as UTF-8 read as Latin-1 ("Â»" for "»"): undo that where it round-trips."""
    if not s or not any(ord(ch) > 127 for ch in s):
        return s
    try:
        return s.encode('latin-1').decode('utf-8')
    except (UnicodeEncodeError, UnicodeDecodeError):
        return s


def iso(s):
    return s.replace(' ', 'T') if s else None


class Cache:
    """Everything the pages need from the database, reloaded at most once a minute."""

    def __init__(self):
        self.lock = threading.Lock()
        self.at = 0
        self.creations, self.by_id, self.players, self.archive = [], {}, {}, set()

    def get(self):
        with self.lock:
            if time.time() - self.at > 60:
                try:
                    self.load()
                    self.at = time.time()
                except Exception as e:      # keep serving the last good copy
                    print('reload failed:', e, flush=True)
                    self.at = time.time() - 45
            return self

    def load(self):
        try:
            packs = json.load(open(PACKS, encoding='utf-8'))
            archive = {i for ids in packs.values() for i in ids}
        except (OSError, ValueError):
            archive = set()
        rows = query(f"""
select c.PlayerCreationId, c.Name, c.Description, c.Type, u.Username, u.UserId, c.CreatedAt, c.HasPreview, c.RequiresDLC,
       c.RacesFinished, (select count(*) from PlayerCreationDownloads d where d.PlayerCreationId = c.PlayerCreationId),
       (select count(*) from HeartedPlayerCreations h where h.HeartedPlayerCreationId = c.PlayerCreationId), c.ParentCreationId
from PlayerCreations c join Users u on u.UserId = c.PlayerId
where c.IsMNR = 1 and c.Platform = 2 and c.Type in (2, 6, 7) and c.ModerationStatus not in {HIDDEN_STATUS} and u.IsBanned = 0""")
        creations = []
        for r in rows:
            cid = int(r[0])
            creations.append({
                'id': cid, 'name': fix_text(r[1]) or 'Untitled', 'description': fix_text(r[2]) or '', 'type': TYPES[int(r[3])], 'creator': r[4],
                'creator_id': int(r[5]), 'created': iso(r[6]), 'has_preview': r[7] == '1', 'requires_dlc': r[8] == '1',
                'races': int(r[9] or 0), 'downloads': int(r[10]), 'hearts': int(r[11]), 'remix_of': int(r[12] or 0) or None,
                'archive': cid in archive,
            })
        users = query("""
select u.UserId, u.Username, u.CreatedAt, u.PlayedMNR, u.ProfilePrivacy, u.LongestWinStreak, u.ModMiles, u.LongestDrift, u.LongestHangTime,
       (select count(*) from OnlineRacesFinished f where f.PlayerId = u.UserId),
       (select count(*) from OnlineRacesFinished f where f.PlayerId = u.UserId and f.IsWinner = 1)
from Users u where u.IsBanned = 0""")
        players = {}
        for r in users:
            players[r[1].lower()] = {
                'id': int(r[0]), 'name': r[1], 'joined': iso(r[2]), 'plays': r[3] == '1', 'public': int(r[4] or 0) == ALLOW_ALL,
                'streak': int(r[5] or 0), 'miles': round(float(r[6] or 0)), 'drift': round(float(r[7] or 0), 1),
                'hang': round(float(r[8] or 0), 1), 'races': int(r[9]), 'wins': int(r[10]),
            }
        self.creations, self.players, self.archive = creations, players, archive
        self.by_id = {c['id']: c for c in creations}


DB = Cache()


# ---------------------------------------------------------------- server status (from the panel)

_status = {'at': 0, 'data': None}


def mode_of(room):
    r = re.sub(r'[^a-z]', '', (room or '').lower())
    for key, name in MODES:
        if key in r:
            return name
    return 'Online' if room else 'In menus'


def status():
    if time.time() - _status['at'] < 15 and _status['data']:
        return _status['data']
    try:
        with urllib.request.urlopen(PANEL, timeout=15) as r:
            s = json.load(r)
    except (OSError, ValueError):
        return {'up': False, 'reachable': False, 'online': [], 'daily': [], 'races': []}
    procs = {p['name']: p for p in s.get('processes', [])}
    up = all(procs.get(n, {}).get('running') for n in SERVICES) and all(p.get('open') for p in s.get('ports', []))
    started = [procs[n].get('started') for n in ('PLGarage', 'Bombd') if procs.get(n, {}).get('started')]
    t = s.get('totals', {})
    races = []
    for e in s.get('events', []):
        m = re.match(r'Online race started: (.+)', e.get('text', '')) if e.get('kind') == 'race' else None
        if m:
            races.append({'ts': e['ts'], 'players': [n.strip() for n in m.group(1).split(',') if n.strip()]})
    data = {
        'now': s.get('now'), 'up': bool(up), 'reachable': True, 'up_since': max(started) if started else None,
        'online': [{'name': o['name'], 'mode': mode_of(o.get('room')), 'since': o.get('since')} for o in s.get('online', [])],
        'week': {'players': t.get('players_week', 0), 'races': t.get('races_week', 0)},
        'hours': t.get('hours', 0),
        'daily': [{'date': d['date'], 'players': len(d.get('players') or []), 'races': d.get('races', 0)} for d in s.get('daily', [])],
        'races': sorted(races, key=lambda r: -r['ts'])[:12],
    }
    _status.update(at=time.time(), data=data)
    return data


# ---------------------------------------------------------------- api

def public_creation(c):
    return {k: v for k, v in c.items() if k != 'creator_id'}


def api_stats():
    db = DB.get()
    s = status()
    new = [c for c in db.creations if not c['archive']]
    count = lambda cs, t: sum(1 for c in cs if c['type'] == t)
    return {**s, 'creations': {
        'uploaded': len(new), 'archive': len(db.creations) - len(new),
        'types': {t: count(db.creations, t) for t in ('CHARACTER', 'KART', 'TRACK')},
        'uploaded_types': {t: count(new, t) for t in ('CHARACTER', 'KART', 'TRACK')},
    }}


SORTS = {
    'newest': lambda c: (c['created'] or '', c['id']),
    'downloads': lambda c: (c['downloads'], c['hearts'], c['id']),
    'hearts': lambda c: (c['hearts'], c['downloads'], c['id']),
    'name': lambda c: c['name'].lower(),
    'oldest': lambda c: c['id'],
}


def api_creations(q):
    db = DB.get()
    text = (q.get('query') or '').strip().lower()
    typ = (q.get('type') or '').upper()
    source = q.get('source') or 'uploaded'
    creator = (q.get('creator') or '').strip().lower()
    sort = q.get('sort') if q.get('sort') in SORTS else 'newest'
    try:
        page, per = max(1, int(q.get('page') or 1)), min(60, max(1, int(q.get('per_page') or 24)))
    except ValueError:
        page, per = 1, 24
    cs = db.creations
    if source == 'uploaded':
        cs = [c for c in cs if not c['archive']]
    elif source == 'archive':
        cs = [c for c in cs if c['archive']]
    if typ in ('CHARACTER', 'KART', 'TRACK'):
        cs = [c for c in cs if c['type'] == typ]
    if creator:
        cs = [c for c in cs if c['creator'].lower() == creator]
    if text:
        cs = [c for c in cs if text in c['name'].lower() or text in c['creator'].lower() or text in c['description'].lower()]
    cs = sorted(cs, key=SORTS[sort], reverse=sort not in ('name', 'oldest'))
    return {'total': len(cs), 'page': page, 'per_page': per, 'creations': [public_creation(c) for c in cs[(page - 1) * per: page * per]]}


def api_creation(cid):
    c = DB.get().by_id.get(cid)
    if not c:
        return None
    out = public_creation(c)
    parent = DB.by_id.get(c['remix_of'] or -1)
    out['remix_of'] = {'id': parent['id'], 'name': parent['name'], 'creator': parent['creator']} if parent else None
    out['remixes'] = sum(1 for x in DB.creations if x['remix_of'] == cid)
    return out


def board(players, key, n=10):
    rows = sorted((p for p in players if p[key] > 0), key=lambda p: -p[key])[:n]
    return [{'name': p['name'], 'value': p[key]} for p in rows]


def api_leaderboards():
    db = DB.get()
    shown = [p for p in db.players.values() if p['plays'] and p['public']]
    creators = {}
    for c in db.creations:
        if not c['archive']:
            e = creators.setdefault(c['creator'], {'name': c['creator'], 'value': 0, 'creations': 0})
            e['value'] += c['downloads'] + c['hearts']
            e['creations'] += 1
    top_new = sorted((c for c in db.creations if not c['archive']), key=lambda c: (-(c['downloads'] + c['hearts']), -c['id']))[:8]
    return {
        'wins': board(shown, 'wins'), 'races': board(shown, 'races'), 'streak': board(shown, 'streak'),
        'miles': board(shown, 'miles'), 'drift': board(shown, 'drift'), 'hang': board(shown, 'hang'),
        'creators': sorted(creators.values(), key=lambda e: (-e['value'], -e['creations']))[:10],
        'creations': [public_creation(c) for c in top_new],
    }


def api_player(name):
    db = DB.get()
    p = db.players.get(name.lower())
    if not p:
        return None
    mine = [c for c in db.creations if c['creator_id'] == p['id']]
    out = {'name': p['name'], 'uploaded': sum(1 for c in mine if not c['archive']), 'archive': sum(1 for c in mine if c['archive']),
           'downloads': sum(c['downloads'] for c in mine), 'hearts': sum(c['hearts'] for c in mine),
           'online': next((o for o in status().get('online', []) if o['name'].lower() == p['name'].lower()), None)}
    if p['plays'] and p['public']:
        out.update(player=True, joined=p['joined'], races=p['races'], wins=p['wins'], streak=p['streak'], miles=p['miles'],
                   drift=p['drift'], hang=p['hang'])
    else:
        out['player'] = False
    return out


# ---------------------------------------------------------------- share pages (link previews for Discord and others)

SHARE = """<!DOCTYPE html><html lang="en"><head><meta charset="utf-8"><title>{title}</title>
<meta property="og:site_name" content="ModNation Racers PC"><meta property="og:title" content="{title}">
<meta property="og:description" content="{desc}"><meta property="og:url" content="{url}">{image}
<meta name="theme-color" content="#ff8a1f"><meta http-equiv="refresh" content="0;url={target}">
</head><body><a href="{target}">{title}</a></body></html>"""


def share_page(title, desc, url, target, image=None, large=False):
    img = ''
    if image:
        img = f'<meta property="og:image" content="{html.escape(image)}"><meta name="twitter:card" content="{"summary_large_image" if large else "summary"}">'
    return SHARE.format(title=html.escape(title), desc=html.escape(desc[:300]), url=html.escape(url), target=html.escape(target), image=img)


def share_creation(cid):
    c = DB.get().by_id.get(cid)
    if not c:
        return None
    kind = c['type'].title()
    source = 'from the creation archive' if c['archive'] else 'shared on the server'
    desc = f"{kind} by {c['creator']}, {source}. {c['downloads']} downloads." + (f" {c['description']}" if c['description'] else '')
    return share_page(f"{c['name']} · ModNation Racers PC", desc, f'{SITE_URL}/c/{cid}', f'/#c{cid}',
                      f'{SITE_URL}/player_creations/{cid}/preview_image.png' if c['has_preview'] else None, large=True)


def share_player(name):
    p = api_player(name)
    if not p:
        return None
    bits = [f"{p['wins']} wins in {p['races']} races"] if p.get('player') else []
    if p['uploaded'] or p['archive']:
        bits.append(f"{p['uploaded'] + p['archive']} creations")
    return share_page(f"{p['name']} · ModNation Racers PC", ', '.join(bits) or 'ModNation Racers PC player',
                      f"{SITE_URL}/p/{urllib.parse.quote(p['name'])}", f"/#p/{urllib.parse.quote(p['name'])}", f'{SITE_URL}/logo.png')


# ---------------------------------------------------------------- discord feed (off unless site.env has webhooks)

def post(hook, payload):
    req = urllib.request.Request(hook, json.dumps(payload).encode(), {'Content-Type': 'application/json', 'User-Agent': 'mnr-site'})
    urllib.request.urlopen(req, timeout=20).read()


def feed():
    seen, was_up, flips = None, None, 0
    while True:
        try:
            hook = CONF.get('CREATIONS_WEBHOOK')
            if hook:
                db = DB.get()
                new = [c for c in db.creations if not c['archive']]
                if seen is None:
                    seen = {c['id'] for c in new}            # announce only what arrives after start
                for c in sorted((c for c in new if c['id'] not in seen), key=lambda c: c['id'])[:5]:
                    seen.add(c['id'])
                    embed = {'title': c['name'], 'url': f"{SITE_URL}/c/{c['id']}", 'color': 0xff8a1f,
                             'description': (c['description'] or '')[:300],
                             'author': {'name': f"New {c['type'].lower()} by {c['creator']}"}}
                    if c['has_preview']:
                        embed['thumbnail'] = {'url': f"{SITE_URL}/player_creations/{c['id']}/preview_image.png"}
                    post(hook, {'embeds': [embed]})
            hook = CONF.get('STATUS_WEBHOOK')
            if hook:
                _status['at'] = 0
                up = status()['up']
                if was_up is None:
                    was_up = up
                elif up != was_up:
                    flips += 1
                    if flips >= 2:                             # two checks in a row, so a blip doesn't post
                        was_up, flips = up, 0
                        post(hook, {'embeds': [{'title': 'Server is back up' if up else 'Server is down',
                                                'description': 'Online play works again.' if up else 'Online play is unavailable for now. We\'re on it.',
                                                'color': 0x3ddc84 if up else 0xff5b5b, 'url': SITE_URL}]})
                else:
                    flips = 0
        except Exception as e:
            print('feed:', e, flush=True)
        time.sleep(60)


# ---------------------------------------------------------------- http

CTYPES = {'.html': 'text/html; charset=utf-8', '.css': 'text/css', '.js': 'text/javascript', '.png': 'image/png',
          '.svg': 'image/svg+xml', '.woff2': 'font/woff2', '.ico': 'image/x-icon', '.jpg': 'image/jpeg', '.json': 'application/json'}


def file_name(name):
    n = re.sub(r'[^A-Za-z0-9]+', '_', name).strip('_')
    return n or 'creation'


def plg_get(path):
    with urllib.request.urlopen(PLG + path, timeout=30) as r:
        return r.read()


def creation_file(c):
    """A .mnrcreation: a zip of data.bin (the creation as the game downloads it), record.xml (the server's
    player_creations/<id>.xml, which the launcher writes into the creation's .CMD as the game does) and preview.png.
    The launcher's Creations tab installs it with "Install from file"."""
    try:
        data, record = plg_get(f"/player_creations/{c['id']}/data.bin"), plg_get(f"/player_creations/{c['id']}.xml")
    except OSError:
        return None
    out = io.BytesIO()
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('data.bin', data)
        z.writestr('record.xml', record)
        if c['has_preview']:
            try:
                z.writestr('preview.png', plg_get(f"/player_creations/{c['id']}/preview_image.png"))
            except OSError:
                pass
    return out.getvalue()


class H(BaseHTTPRequestHandler):
    server_version = 'mnr-site'

    def log_message(self, *a):
        pass

    def send(self, code, body, ctype='application/json', cache='no-store', extra=None):
        if isinstance(body, str):
            body = body.encode()
        self.send_response(code)
        self.send_header('Content-Type', ctype)
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Cache-Control', cache)
        self.send_header('X-Content-Type-Options', 'nosniff')
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(body)

    def json(self, data, cache='no-store'):
        if data is None:
            return self.send(404, '{"error":"not found"}')
        self.send(200, json.dumps(data, separators=(',', ':')), cache=cache)

    def plg(self, path, ctype, cache, extra=None):
        try:
            with urllib.request.urlopen(PLG + path, timeout=30) as r:
                body = r.read()
        except urllib.error.HTTPError as e:
            return self.send(404 if e.code == 404 else 502, '', 'text/plain')
        except OSError:
            return self.send(502, '', 'text/plain')
        self.send(200, body, ctype, cache, extra)

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        u = urllib.parse.urlsplit(self.path)
        path, q = u.path, {k: v[-1] for k, v in urllib.parse.parse_qs(u.query).items()}
        try:
            if path == '/api/stats':
                return self.json(api_stats())
            if path == '/api/creations':
                return self.json(api_creations(q), 'max-age=30')
            if m := re.fullmatch(r'/api/creation/(\d+)', path):
                return self.json(api_creation(int(m.group(1))), 'max-age=30')
            if path == '/api/leaderboards':
                return self.json(api_leaderboards(), 'max-age=60')
            if m := re.fullmatch(r'/api/player/([^/]+)', path):
                return self.json(api_player(urllib.parse.unquote(m.group(1))), 'max-age=30')
            if m := re.fullmatch(r'/player_creations/(\d+)/preview_image\.png', path):
                return self.plg(path, 'image/png', 'public, max-age=86400')
            if m := re.fullmatch(r'/download/(\d+)', path):
                c = DB.get().by_id.get(int(m.group(1)))
                if not c:
                    return self.send(404, 'No such creation.', 'text/plain')
                body = creation_file(c)
                if body is None:
                    return self.send(502, 'The creation is unavailable right now.', 'text/plain')
                name = f"{file_name(c['name'])}_{c['id']}.mnrcreation"
                return self.send(200, body, 'application/octet-stream', 'public, max-age=3600',
                                 {'Content-Disposition': f'attachment; filename="{name}"'})
            if m := re.fullmatch(r'/c/(\d+)', path):
                page = share_creation(int(m.group(1)))
                return self.send(200, page, CTYPES['.html'], 'max-age=300') if page else self.redirect('/#creations')
            if m := re.fullmatch(r'/p/([^/]+)', path):
                page = share_player(urllib.parse.unquote(m.group(1)))
                return self.send(200, page, CTYPES['.html'], 'max-age=300') if page else self.redirect('/')
            return self.static(path)
        except Exception as e:
            print('error', path, e, flush=True)
            return self.send(500, '{"error":"server error"}')

    def redirect(self, to):
        self.send_response(302)
        self.send_header('Location', to)
        self.send_header('Content-Length', '0')
        self.end_headers()

    def static(self, path):
        rel = 'index.html' if path in ('', '/') else path.lstrip('/')
        full = os.path.realpath(os.path.join(STATIC, rel))
        if not full.startswith(os.path.realpath(STATIC) + os.sep) or not os.path.isfile(full):
            return self.send(404, 'Not found', 'text/plain')
        ext = os.path.splitext(full)[1].lower()
        with open(full, 'rb') as f:
            body = f.read()
        self.send(200, body, CTYPES.get(ext, 'application/octet-stream'), 'no-cache' if ext == '.html' else 'public, max-age=3600')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--port', type=int, default=10092)
    ap.add_argument('--bind', default='127.0.0.1')
    a = ap.parse_args()
    threading.Thread(target=feed, daemon=True).start()
    DB.get()
    print(f'mnr-site on http://{a.bind}:{a.port}/ ({len(DB.creations)} creations)', flush=True)
    ThreadingHTTPServer((a.bind, a.port), H).serve_forever()


if __name__ == '__main__':
    main()
