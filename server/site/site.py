#!/usr/bin/env python3
"""Public website for the MNR PC server (mnr.quackcraft.net): pages, a read-only public API, creation downloads,
share links with previews for Discord, and an optional Discord feed.

Runs beside the server panel on the Linux PC, as the mnr-server user, with the standard library only.

    site.py [--port 10092] [--bind 127.0.0.1]
    site.py --set-password        set the admin password (asks twice; stores only a salted scrypt hash)

Admin panel at /admin: start, stop and restart the server (systemctl, allowed to this account for mnr-server.service
only by a polkit rule), service and port status, logs, players online, bans, hiding creations, a notice on the site,
announcements to Discord, and an audit log. Login: one password (admin.json, hash only), a random session token in an
HttpOnly, Secure, SameSite=Strict cookie, POSTs only from this site's own pages, at most 5 failed logins per 10 minutes.

Reads the PLGarage database (the admin panel writes only Users.IsBanned and PlayerCreations.ModerationStatus) through the mariadb client, with the password from secrets.env.
Server status comes from the panel's /api/summary on 127.0.0.1:10090, cut down to public facts.
Creation files and pictures come from PLGarage on 127.0.0.1:10050.

site.env (beside this file, optional, keep it private: webhook addresses are secrets)
    SITE_URL=https://mnr.quackcraft.net
    CREATIONS_WEBHOOK=https://discord.com/api/webhooks/...   new creations uploaded on the server
    STATUS_WEBHOOK=https://discord.com/api/webhooks/...      server down / back up
"""
import argparse, base64, getpass, hashlib, hmac, html, io, json, os, re, secrets, subprocess, threading, time, urllib.parse, urllib.request, zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
SRV = os.environ.get('MNR_SRV', '/home/mnr-server/srv')
SECRETS = os.path.join(SRV, 'secrets.env')
PACKS = os.path.join(SRV, 'plgarage-app', 'mnrpc.packs.json')
PANEL = 'http://127.0.0.1:10090/api/summary'
PLG = 'http://127.0.0.1:10050'
STATIC = os.path.join(HERE, 'www')
ADMIN_FILE = os.path.join(HERE, 'admin.json')        # password hash (mode 600)
STATE_FILE = os.path.join(HERE, 'state.json')        # the site notice
AUDIT_FILE = os.path.join(HERE, 'audit.log')
PANEL_LOG = 'http://127.0.0.1:10090/api/log'
UNIT = 'mnr-server.service'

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
    return {**s, 'notice': load_state().get('notice', ''), 'creations': {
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



# ---------------------------------------------------------------- admin

def load_state():
    try:
        return json.load(open(STATE_FILE, encoding='utf-8'))
    except (OSError, ValueError):
        return {}


def save_state(st):
    tmp = STATE_FILE + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f:
        json.dump(st, f)
    os.replace(tmp, STATE_FILE)


def audit(who, what):
    line = f"{time.strftime('%Y-%m-%d %H:%M:%S')}\t{who}\t{what}\n"
    with open(AUDIT_FILE, 'a', encoding='utf-8') as f:
        f.write(line)


def audit_tail(n=60):
    try:
        lines = open(AUDIT_FILE, encoding='utf-8').read().splitlines()[-n:]
    except OSError:
        return []
    return [dict(zip(('time', 'who', 'what'), l.split('\t', 2))) for l in reversed(lines) if l.count('\t') >= 2]


SCRYPT = dict(n=2 ** 15, r=8, p=1, maxmem=64 * 1024 * 1024, dklen=32)


def hash_password(pw, salt):
    return hashlib.scrypt(pw.encode('utf-8'), salt=salt, **SCRYPT)


def check_password(pw):
    try:
        a = json.load(open(ADMIN_FILE, encoding='utf-8'))
        salt, want = base64.b64decode(a['salt']), base64.b64decode(a['hash'])
    except (OSError, ValueError, KeyError):
        hash_password(pw, b'x' * 16)        # same time either way
        return False
    return hmac.compare_digest(hash_password(pw, salt), want)


def set_password():
    pw = getpass.getpass('New admin password (12+ characters): ')
    if len(pw) < 12:
        raise SystemExit('Too short: use at least 12 characters.')
    if getpass.getpass('Again: ') != pw:
        raise SystemExit("The two don't match.")
    salt = secrets.token_bytes(16)
    old = os.umask(0o077)
    try:
        with open(ADMIN_FILE + '.tmp', 'w', encoding='utf-8') as f:
            json.dump({'salt': base64.b64encode(salt).decode(), 'hash': base64.b64encode(hash_password(pw, salt)).decode(),
                       'set': time.strftime('%Y-%m-%d %H:%M:%S')}, f)
        os.replace(ADMIN_FILE + '.tmp', ADMIN_FILE)
    finally:
        os.umask(old)
    audit('console', 'admin password set')
    print('Saved. Sign in at', SITE_URL + '/admin (existing sessions end when the site restarts).')


SESSION_TTL = 12 * 3600
_sessions = {}                 # token -> expiry
_fails = []                    # failed logins: (time, address)
_admin_lock = threading.Lock()


def new_session():
    tok = secrets.token_urlsafe(32)
    with _admin_lock:
        now = time.time()
        for t in [t for t, e in _sessions.items() if e < now]:
            del _sessions[t]
        _sessions[tok] = now + SESSION_TTL
    return tok


def valid_session(tok):
    if not tok:
        return False
    with _admin_lock:
        e = _sessions.get(tok)
        if e and e > time.time():
            return True
        _sessions.pop(tok, None)
    return False


def login_blocked(who):
    """5 wrong passwords in 10 minutes from one address, or 60 from everywhere (someone with many addresses). One limit for
    everybody let any visitor lock the admin out with five tries."""
    with _admin_lock:
        now = time.time()
        _fails[:] = [f for f in _fails if now - f[0] < 600]
        return len(_fails) >= 60 or sum(f[1] == who for f in _fails) >= 5


def systemctl(*args):
    r = subprocess.run(['systemctl', *args], capture_output=True, text=True, timeout=30)
    return r.returncode, (r.stdout + r.stderr).strip()


def admin_overview():
    try:
        with urllib.request.urlopen(PANEL, timeout=15) as r:
            s = json.load(r)
    except (OSError, ValueError):
        s = {}
    _, active = systemctl('is-active', UNIT)
    db = DB.get()
    hidden = query("select c.PlayerCreationId, c.Name, u.Username from PlayerCreations c join Users u on u.UserId = c.PlayerId "
                   "where c.ModerationStatus = 1204 order by c.PlayerCreationId desc limit 100")
    banned = query("select UserId, Username from Users where IsBanned = 1 order by Username limit 200")
    return {
        'service': active, 'now': s.get('now'), 'processes': s.get('processes', []), 'ports': s.get('ports', []),
        'disk': s.get('disk'), 'backups': (s.get('backups') or {}).get('list', [])[:7],
        'online': [{'name': o['name'], 'mode': mode_of(o.get('room')), 'since': o.get('since')} for o in s.get('online', [])],
        'events': [e for e in s.get('events', []) if e.get('kind') != 'import'][:40],
        'totals': {k: v for k, v in (s.get('totals') or {}).items() if k in ('accounts', 'players', 'players_week', 'races', 'races_week', 'hours')},
        'creations': {'shared': sum(1 for c in db.creations if not c['archive']), 'archive': sum(1 for c in db.creations if c['archive'])},
        'hidden': [{'id': int(r[0]), 'name': fix_text(r[1]), 'creator': r[2]} for r in hidden],
        'banned': [{'id': int(r[0]), 'name': r[1]} for r in banned],
        'notice': load_state().get('notice', ''), 'audit': audit_tail(),
        'webhook': bool(CONF.get('STATUS_WEBHOOK')),
    }


def admin_log(q):
    src = 'plgarage' if q.get('src') == 'plgarage' else 'bombd'
    level = q.get('level') if q.get('level') in ('all', 'warn', 'error') else 'all'
    text = (q.get('q') or '')[:100]
    u = PANEL_LOG + '?' + urllib.parse.urlencode({'src': src, 'limit': 300, 'level': level, 'q': text})
    with urllib.request.urlopen(u, timeout=20) as r:
        return json.load(r)


def admin_action(body, who):
    act = body.get('action')
    if act in ('start', 'stop', 'restart'):
        code, out = systemctl('--no-block', act, UNIT)
        audit(who, f'server {act}' + ('' if code == 0 else f' FAILED: {out[:200]}'))
        if code != 0:
            return 500, {'error': f"systemctl {act} failed: {out[:300]}"}
        _status['at'] = 0
        return 200, {'ok': True, 'message': {'start': 'Starting the server…', 'stop': 'Stopping the server…', 'restart': 'Restarting the server…'}[act]}
    if act == 'ban':
        name, on = str(body.get('name', '')).strip(), bool(body.get('on'))
        p = DB.get().players.get(name.lower())
        if not p:
            rows = query("select UserId, Username from Users")
            hit = [r for r in rows if r[1].lower() == name.lower()]
            if not hit:
                return 404, {'error': f'No player called {name}.'}
            pid, name = int(hit[0][0]), hit[0][1]
        else:
            pid, name = p['id'], p['name']
        query(f"update Users set IsBanned = {1 if on else 0} where UserId = {int(pid)}")
        DB.at = 0
        audit(who, f"{'banned' if on else 'unbanned'} player {name} ({pid})")
        return 200, {'ok': True, 'message': f"{name} {'banned' if on else 'unbanned'}."}
    if act == 'hide':
        try:
            cid = int(body.get('id'))
        except (TypeError, ValueError):
            return 400, {'error': 'Give a creation id (the number in its link).'}
        on = bool(body.get('on'))
        rows = query(f"select Name from PlayerCreations where PlayerCreationId = {cid}")
        if not rows:
            return 404, {'error': f'No creation {cid}.'}
        query(f"update PlayerCreations set ModerationStatus = {1204 if on else 1201} where PlayerCreationId = {cid}")
        DB.at = 0
        audit(who, f"{'hid' if on else 'unhid'} creation {cid} ({fix_text(rows[0][0])})")
        return 200, {'ok': True, 'message': f"Creation {cid} {'hidden' if on else 'visible again'}."}
    if act == 'notice':
        text = str(body.get('text', '')).strip()[:300]
        st = load_state(); st['notice'] = text; save_state(st)
        audit(who, f"site notice: {text or '(cleared)'}")
        return 200, {'ok': True, 'message': 'Notice updated.' if text else 'Notice cleared.'}
    if act == 'announce':
        text = str(body.get('text', '')).strip()[:1500]
        hook = CONF.get('STATUS_WEBHOOK')
        if not text:
            return 400, {'error': 'Write something first.'}
        if not hook:
            return 400, {'error': 'No Discord webhook is set up.'}
        post(hook, {'embeds': [{'title': 'Server announcement', 'description': text, 'color': 0xff8a1f, 'url': SITE_URL}],
                    'allowed_mentions': {'parse': []}})
        audit(who, f'Discord announcement: {text[:200]}')
        return 200, {'ok': True, 'message': 'Posted to Discord.'}
    return 400, {'error': 'Unknown action.'}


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
        self.send_header('X-Frame-Options', 'DENY')
        self.send_header('Referrer-Policy', 'same-origin')
        if self.path.startswith('/admin') or self.path.startswith('/api/admin'):
            self.send_header('Content-Security-Policy', "default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
                             "img-src 'self' data:; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'self'")
            self.send_header('X-Robots-Tag', 'noindex, nofollow')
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

    def cookie(self):
        for part in (self.headers.get('Cookie') or '').split(';'):
            k, _, v = part.strip().partition('=')
            if k == 'mnr_admin':
                return v
        return None

    def who(self):
        return self.headers.get('X-Forwarded-For') or self.client_address[0]

    def do_POST(self):
        path = urllib.parse.urlsplit(self.path).path
        if not path.startswith('/api/admin/'):
            return self.send(405, '{"error":"not allowed"}')
        # from this site's own pages only (and SameSite=Strict on the cookie)
        if self.headers.get('Origin') != SITE_URL or not (self.headers.get('Content-Type') or '').startswith('application/json'):
            return self.send(403, '{"error":"forbidden"}')
        try:
            n = int(self.headers.get('Content-Length') or 0)
        except ValueError:
            n = -1
        if not 0 <= n <= 8192:
            return self.send(413, '{"error":"too large"}')
        try:
            body = json.loads(self.rfile.read(n) or b'{}')
            if not isinstance(body, dict):
                raise ValueError
        except ValueError:
            return self.send(400, '{"error":"bad request"}')
        try:
            if path == '/api/admin/login':
                if login_blocked(self.who()):
                    audit(self.who(), 'login refused (too many failed attempts)')
                    return self.send(429, '{"error":"Too many failed attempts. Try again in 10 minutes."}')
                if check_password(str(body.get('password', ''))[:256]):
                    tok = new_session()
                    audit(self.who(), 'signed in')
                    return self.send(200, '{"ok":true}', extra={'Set-Cookie': f'mnr_admin={tok}; Path=/; Max-Age={SESSION_TTL}; HttpOnly; Secure; SameSite=Strict'})
                with _admin_lock:
                    _fails.append((time.time(), self.who()))
                audit(self.who(), 'failed sign-in')
                time.sleep(1)
                return self.send(401, '{"error":"Wrong password."}')
            if not valid_session(self.cookie()):
                return self.send(401, '{"error":"Sign in again."}')
            if path == '/api/admin/logout':
                with _admin_lock:
                    _sessions.pop(self.cookie(), None)
                audit(self.who(), 'signed out')
                return self.send(200, '{"ok":true}', extra={'Set-Cookie': 'mnr_admin=; Path=/; Max-Age=0; HttpOnly; Secure; SameSite=Strict'})
            if path == '/api/admin/action':
                code, out = admin_action(body, self.who())
                return self.send(code, json.dumps(out))
            return self.send(404, '{"error":"not found"}')
        except Exception as e:
            print('admin error', path, e, flush=True)
            return self.send(500, json.dumps({'error': f'{type(e).__name__}: {e}'[:300]}))

    def do_GET(self):
        u = urllib.parse.urlsplit(self.path)
        path, q = u.path, {k: v[-1] for k, v in urllib.parse.parse_qs(u.query).items()}
        try:
            if path == '/admin':
                return self.static('/admin.html')
            if path.startswith('/api/admin/'):
                if not valid_session(self.cookie()):
                    return self.send(401, '{"error":"Sign in again."}')
                if path == '/api/admin/overview':
                    return self.json(admin_overview())
                if path == '/api/admin/log':
                    return self.json(admin_log(q))
                return self.send(404, '{"error":"not found"}')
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
    ap.add_argument('--set-password', action='store_true')
    a = ap.parse_args()
    if a.set_password:
        return set_password()
    threading.Thread(target=feed, daemon=True).start()
    DB.get()
    print(f'mnr-site on http://{a.bind}:{a.port}/ ({len(DB.creations)} creations)', flush=True)
    ThreadingHTTPServer((a.bind, a.port), H).serve_forever()


if __name__ == '__main__':
    main()
