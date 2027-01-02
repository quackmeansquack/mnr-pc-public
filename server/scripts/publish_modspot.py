#!/usr/bin/env python3
"""Makes a ModSpot the current one: what every launcher gets before the game starts with Play online on
(launcher/MNRLauncher.Core/Core/ModSpotServer.cs). Runs on the owner's PC, not on the server: the key never goes there.

    python -I publish_modspot.py <ModSpot's folder in launcher/data/modspots> --key key.pem [--ssh root@host --www DIR]
    python -I publish_modspot.py --built-in launcher/hub/modspot.hub --name ... --author ... --key key.pem      back to the one in the launcher

Open the hub file in the launcher's ModSpot editor and use "Try it in the game" first: that checks it and makes its hub.bin.
Without --ssh the two files are only written to --out, to look at. --check signs nothing and says what is live.
A new key: openssl ecparam -name prime256v1 -genkey -noout -out key.pem; its public half goes into ModSpotServer.Key
(openssl ec -in key.pem -pubout -outform DER | base64 -w0). Needs openssl, and ssh and scp to publish.
"""
import argparse, base64, hashlib, json, os, re, shlex, subprocess, sys, tempfile, urllib.error, urllib.request

SITE = 'https://mnr.quackcraft.net/modspot/'


def live():
    try:
        with urllib.request.urlopen(urllib.request.Request(SITE + 'current.json', headers={'User-Agent': 'MNR-PC/1.0'}), timeout=15) as r:
            return json.loads(json.loads(r.read())['hub'])
    except urllib.error.HTTPError as e:
        if e.code == 404:
            return None
        raise


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('hub', nargs='?')
    ap.add_argument('--built-in', metavar='HUB_FILE', help="publish the launcher's own recipe (launcher/hub/modspot.hub) again")
    ap.add_argument('--name'); ap.add_argument('--author')
    ap.add_argument('--key'); ap.add_argument('--number', type=int, help='default: one more than the live one')
    ap.add_argument('--out', default=None); ap.add_argument('--ssh'); ap.add_argument('--www', default='/home/mnr-server/srv/site/www/modspot')
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    if a.check:
        print(live() or "none: everyone has the launcher's own"); return
    if bool(a.hub) == bool(a.built_in) or not a.key:
        ap.error('give a ModSpot (or --built-in) and --key')
    if a.built_in:
        recipe, design = open(a.built_in, 'rb').read(), {}
    else:
        made, drawn = os.path.join(a.hub, 'hub.bin'), os.path.join(a.hub, 'design.json')
        if not os.path.isfile(made) or os.path.getmtime(made) < os.path.getmtime(drawn):
            sys.exit('It was changed since it was last made. Use "Try it in the game" in the editor first.')
        recipe = open(made, 'rb').read(); design = json.load(open(drawn, encoding='utf-8'))
    if not recipe.startswith(b'MNRHUB1\n') or len(recipe) > 32 << 20:
        sys.exit('This is not a ModSpot the launcher can make.')
    name, author = a.name or design.get('name') or '', a.author or design.get('author') or ''
    if not name or not author:
        sys.exit('It needs a name and an author (--name, --author).')
    sha = hashlib.sha256(recipe).hexdigest(); number = a.number or max((live() or {}).get('number', 1), 1) + 1
    hub = json.dumps({'format': 1, 'number': number, 'name': name, 'author': author, 'file': sha[:16] + '.hub', 'size': len(recipe), 'sha256': sha}, ensure_ascii=False)
    out = a.out or tempfile.mkdtemp(prefix='modspot-'); os.makedirs(out, exist_ok=True)
    sig = subprocess.run(['openssl', 'dgst', '-sha256', '-sign', a.key], input=hub.encode(), stdout=subprocess.PIPE, check=True).stdout
    with open(os.path.join(out, sha[:16] + '.hub'), 'wb') as f:
        f.write(recipe)
    with open(os.path.join(out, 'current.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump({'hub': hub, 'sig': base64.b64encode(sig).decode()}, f, ensure_ascii=False)
    print(f'{hub}\nwritten to {out}')
    if not a.ssh:
        return
    w = shlex.quote(a.www)
    def sh(c): subprocess.run(['ssh', a.ssh, c], check=True)
    sh(f'mkdir -p {w}')
    for f, t in ((sha[:16] + '.hub', sha[:16] + '.hub'), ('current.json', 'current.json.new')):   # the recipe first, then the note in one step
        subprocess.run(['scp', '-q', f, f'{a.ssh}:{a.www}/{t}'], check=True, cwd=out)
    sh(f'chown -R --reference={w}/.. {w} && chmod 755 {w} && chmod 644 {w}/* && mv {w}/current.json.new {w}/current.json')
    got = live(); print('live:', got); sys.exit(0 if got and got['sha256'] == sha else 'The website does not show it.')


if __name__ == '__main__':
    main()
