"""Publish the public edition to its repository (default quackmeansquack/mnr-pc-public):
    python -I launcher\\publish_public.py [--notes "what changed"] [--repo owner/name] [--dry-run [--no-build]] [--no-source] [--keep-launcher] [--out DIR]
1. The repository's source (public_files.source_files(): the PC runtime's source, the recompiler, the function list,
   the play profile, the data patches and the launcher's source) is committed and pushed. Run from the working folder
   (a clone of the repository, e.g. Desktop\\Claude\\MNR-public), that folder itself is committed: the listed files
   plus changes to files already in the repository; anything new beyond the list is only reported (add it with git).
   Run from the full MNR folder, a clone in launcher\\data\\public_repo is used. --no-source skips this.
2. A release: runtime.zip (public_files.runtime_files(), the files the launcher installs and builds the game from),
   the public-edition launcher for each platform, built from launcher/MNRLauncher.Avalonia with -p:Edition=Public
   (Windows: MNRLauncher.exe; Linux: MNRLauncher-linux-x64.tar.gz holding the self-contained launcher, a .desktop file,
   the icon and a README, from launcher/linux) and manifest.json, in the same format as the private releases. The
   manifest names the launchers twice: "launcher" (the Windows exe, read by launchers from before the Linux port) and
   "launchers" ({"win-x64": ..., "linux-x64": ...}, read by the Avalonia launcher for its own platform).
--dry-run builds both launchers into --out (default launcher/data/publish_public_tmp/dry_run; --no-build skips the build),
lists the files and prints the manifest. It makes no network request at all (no token needed, the previous release isn't
read) and changes nothing in any repository.
Nothing else ever goes up: no game files, no built game, no firmware, no saves. The repository's server/ folder (the
server patch and its guide) is maintained by hand: this script never adds, changes or deletes anything in it. The repository is created private
when it doesn't exist; make it public on GitHub (Settings > General > Danger zone) once testing is done.
Token: as publish_release.py (GITHUB_TOKEN, `gh auth token`, or %APPDATA%\\MNRLauncher\\publish_token.txt).
"""
import argparse, json, os, re, shutil, subprocess, sys, tarfile, time, zipfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import public_files
import publish_release as pr

ROOT = public_files.ROOT
HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_REPO = 'quackmeansquack/mnr-pc-public'
WORK = os.path.join(ROOT, 'launcher', 'data', 'publish_public_tmp')
CLONE = os.path.join(ROOT, 'launcher', 'data', 'public_repo')
APP_DIR = os.path.join(ROOT, 'launcher', 'app_public')   # build output (not in the repository)
DRY_OUT = os.path.join(WORK, 'dry_run')
WIN_EXE = 'MNRLauncher.exe'
LINUX_TAR = 'MNRLauncher-linux-x64.tar.gz'
def tar_name(rid): return f'MNRLauncher-{rid}.tar.gz'   # Linux and macOS launchers: a .tar.gz each
LINUX_PKG = os.path.join(ROOT, 'launcher', 'linux')   # the tarball's extra files: .desktop, icon, README, install script
LINUX_FOLDER = 'MNRLauncher'   # what the tarball extracts to
RIDS = ['win-x64', 'linux-x64', 'linux-arm64']   # built here (dotnet publish cross-compiles them)
# macOS launchers (experimental) are built and ad-hoc signed on a Mac: .github/workflows/mac-launcher.yml makes
# MNRLauncher-osx-arm64.tar.gz / -osx-x64.tar.gz (MNRLauncher.app) and their executables' SHA-256; --mac-launchers <dir>
# adds them to the release
MAC_RIDS = ['osx-arm64', 'osx-x64']
README = """# ModNation Racers PC (public edition)

A native Windows and Linux version of ModNation Racers (PS3, 1.11) made from your own copy of the game.

This repository holds no game files and no game code. The launcher asks for:
1. your **ModNation Racers disc** (US, BCUS98167): a decrypted disc image (.iso) or the game folder from your own dump;
2. your **1.11 update** package (UP9000-BCUS98167_00-MODNATIONKART002-A0111-V0200-PE.pkg);
3. optionally a **PS3 system update file** (PS3UPDAT.PUP) for voice chat, if your disc copy doesn't carry one.

It then translates the game's own executable to C and builds the PC version on your PC, once: about 10 to 30 minutes,
and about 20 GB of free space. On Windows the launcher downloads the free llvm-mingw compiler for this (about 200 MB);
on Linux it uses your distribution's clang (see below).

## Windows

Download MNRLauncher.exe from the latest release and run it.

## Linux (64-bit)

Download MNRLauncher-linux-x64.tar.gz from the latest release, extract it somewhere you own (no root needed) and run
the launcher in it:

    tar -xzf MNRLauncher-linux-x64.tar.gz -C ~
    ~/MNRLauncher/MNRLauncher

`~/MNRLauncher/install-desktop.sh` adds it to your applications menu. The launcher updates itself in place (it replaces
the `MNRLauncher` file in that folder), so don't put the folder in /usr/bin or /opt.

To build and play the game you need clang (with lld), python3, the SDL3, shaderc and Vulkan development packages, and a
Vulkan driver for your graphics card. The launcher's Setup page checks them and shows the install command for your
distribution; for example:

- Fedora: `sudo dnf install clang lld python3 SDL3-devel libshaderc-devel vulkan-loader-devel vulkan-headers mesa-vulkan-drivers`
- Debian/Ubuntu: `sudo apt install clang lld python3 libsdl3-dev libshaderc-dev libvulkan-dev mesa-vulkan-drivers`
- Arch: `sudo pacman -S --needed clang lld python sdl3 shaderc vulkan-icd-loader vulkan-headers vulkan-radeon`
- openSUSE: `sudo zypper install clang lld python3 SDL3-devel shaderc-devel vulkan-devel libvulkan_radeon`

(NVIDIA and Intel graphics: use the NVIDIA driver or `vulkan-intel` instead of the AMD driver package. Ubuntu 24.04
has no SDL3 package; use a newer release or build SDL3 yourself.)

## Source

- `launcher/MNRLauncher.Avalonia`: the launcher (C#, Avalonia, Windows and Linux); `launcher/MNRLauncher.Core`: its
  shared code (platform layer for Windows and Linux, setup, updater); `launcher/MNRLauncher.Core.Tests`: tests
  (`dotnet run --project launcher/MNRLauncher.Core.Tests`); `launcher/MNRSetupCli`: command-line setup;
  `launcher/MNRLauncher`: the previous launcher (C#, WPF, Windows). Public edition:
  `dotnet publish -c Release -r win-x64|linux-x64 -p:Edition=Public`; `launcher/linux`: the Linux package's files
- `re/recomp`: the PC runtime (C) and the recompiler (`ppu2c.py`, `spu2c.py`, `build.py`)
- `re/functions_v111.tsv`: the game executable's function list; `re/mnr_race.profdata`: the build's play profile
- `patches/patches_v111.txt`: data patches
"""
GITIGNORE = ("bin/\nobj/\n.vs/\n*.user\n__pycache__/\n"   # build output, and what a local game build or setup leaves
             "launcher/app_public/\nlauncher/data/\nre/bin_v111/\nre/recomp/out_v111/\nre/shadercache/\ntools/\n"
             "extracted/\nhdd0/\nfirmware/\nlogs/\nmods/\n*.iso\n*.pkg\n*.PUP\n*.rap\n*.edat\n*.EDAT\n")


def publish_rid(rid, version, out):
    """dotnet publish of launcher/MNRLauncher.Avalonia for one platform (single self-contained file, public edition) into
    <out>/<rid>; returns the launcher file."""
    src = os.path.join(ROOT, 'launcher', 'MNRLauncher.Avalonia')
    asm = '.'.join(str(int(x)) for x in version.split('.'))   # 2026.10.18.0825 -> 2026.10.18.825 (assembly versions are numbers)
    dest = os.path.join(out, rid)
    shutil.rmtree(dest, ignore_errors=True)
    print(f'building the public launcher {version} for {rid}...', flush=True)
    r = subprocess.run(['dotnet', 'publish', '-c', 'Release', '-p:Edition=Public', '-r', rid, '--self-contained', 'true',
                        '-p:PublishSingleFile=true', '-p:IncludeNativeLibrariesForSelfExtract=true', '-p:EnableCompressionInSingleFile=true',
                        '-p:DebugType=none', f'-p:Version={asm}', f'-p:InformationalVersion={version}', '-o', dest],
                       cwd=src, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f'Launcher build ({rid}) failed:\n' + r.stdout[-3000:] + r.stderr[-2000:])
    exe = os.path.join(dest, WIN_EXE if rid == 'win-x64' else 'MNRLauncher')
    if not os.path.isfile(exe):
        sys.exit(f'Launcher build ({rid}) produced no {os.path.basename(exe)} in {dest}: {os.listdir(dest)}')
    return exe


def make_linux_tarball(binary, tar_path):
    """MNRLauncher-linux-x64.tar.gz: one folder (MNRLauncher/) with the launcher, the .desktop file, the icon, the install
    script and the README (launcher/linux), all owned by root with sane modes so that extracting as any user works."""
    members = [(binary, 'MNRLauncher', 0o755)]
    for f in sorted(os.listdir(LINUX_PKG)):
        path = os.path.join(LINUX_PKG, f)
        if os.path.isfile(path):
            members.append((path, f, 0o755 if f.endswith('.sh') else 0o644))
    now = int(time.time())
    os.makedirs(os.path.dirname(tar_path), exist_ok=True)
    with tarfile.open(tar_path, 'w:gz', compresslevel=9) as t:
        d = tarfile.TarInfo(LINUX_FOLDER)
        d.type, d.mode, d.mtime = tarfile.DIRTYPE, 0o755, now
        t.addfile(d)
        for path, name, mode in members:
            ti = tarfile.TarInfo(f'{LINUX_FOLDER}/{name}')
            ti.size, ti.mode, ti.mtime = os.path.getsize(path), mode, now
            with open(path, 'rb') as f:
                t.addfile(ti, f)


def build_launchers(version, build_out):
    """Builds the launcher for every platform from launcher/MNRLauncher.Avalonia into <build_out>: {rid: asset} with the file to
    upload ('path'), its release asset name ('asset'), and the manifest fields ('size', 'sha256', and for the Linux
    tarball 'exeSha256': the hash of the executable inside it, which the running launcher is compared with)."""
    res = {}
    for rid in RIDS:
        exe = publish_rid(rid, version, build_out)
        if rid == 'win-x64':
            res[rid] = {'path': exe, 'asset': WIN_EXE, 'size': os.path.getsize(exe), 'sha256': pr.sha256(exe)}
        else:
            tgz = os.path.join(build_out, tar_name(rid))
            make_linux_tarball(exe, tgz)
            res[rid] = {'path': tgz, 'asset': tar_name(rid), 'size': os.path.getsize(tgz), 'sha256': pr.sha256(tgz), 'exeSha256': pr.sha256(exe)}
    return res


def mac_launchers(mac_dir, version):
    """The macOS launchers mac-launcher.yml built for this version: {rid: asset} as build_launchers returns them."""
    res = {}
    for rid in MAC_RIDS:
        tgz, sha = os.path.join(mac_dir, tar_name(rid)), os.path.join(mac_dir, f'MNRLauncher-{rid}.exe.sha256')
        if not os.path.isfile(tgz) or not os.path.isfile(sha):
            sys.exit(f'--mac-launchers: {tar_name(rid)} or its .exe.sha256 is missing in {mac_dir}')
        want = os.path.join(mac_dir, 'version.txt')
        if os.path.isfile(want) and open(want).read().strip() != version:
            sys.exit(f'--mac-launchers: built for version {open(want).read().strip()}, this release is {version} (run mac-launcher.yml with --version {version})')
        res[rid] = {'path': tgz, 'asset': tar_name(rid), 'size': os.path.getsize(tgz), 'sha256': pr.sha256(tgz),
                    'exeSha256': open(sha).read().split()[0].lower()}
    return res


def launcher_entry(tag, a):
    """A manifest launcher entry for a built launcher (see build_launchers)."""
    e = {'release': tag, 'asset': a['asset'], 'size': a['size'], 'sha256': a['sha256']}
    if 'exeSha256' in a:
        e['exeSha256'] = a['exeSha256']
    return e


def exe_sha(entry):
    """The executable's hash in a manifest launcher entry (a tarball's entry carries it as exeSha256)."""
    return entry.get('exeSha256') or entry['sha256']


def release_key(*a):
    """launcher/release_key.ps1: the key that signs the manifest (Windows only: it is encrypted for the account)."""
    r = subprocess.run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', os.path.join(HERE, 'release_key.ps1'), *a], capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f'release_key.ps1 {a[0]} failed: {r.stderr.strip()[:400]}')
    return r.stdout.strip()


def check_release_key():
    """Before anything is uploaded: the key is there, is the one the launchers know, and has a backup."""
    if release_key('-Public') not in open(os.path.join(HERE, 'MNRLauncher.Core', 'Core', 'Updater.cs'), encoding='utf-8-sig').read():
        sys.exit("The release key on this PC isn't the one in Updater.cs: launchers would refuse the release.")
    if not os.path.exists(os.path.join(os.path.expanduser('~'), 'mnr-release-key', 'backed_up.txt')):
        sys.exit('The release key has no backup yet. If it is lost, no launcher can ever be updated again.\n'
                 'Plug in a USB stick and run: powershell -File launcher\\release_key.ps1 -Backup E:\\')


def git(*a, cwd=CLONE, check=True):
    r = subprocess.run(['git', *a], cwd=cwd, capture_output=True, text=True)
    if check and r.returncode != 0:
        sys.exit(re.sub(r'(x-access-token:)[^@\s]+', r'\1***', f'git {" ".join(a)} failed:\n{r.stdout}{r.stderr}'))   # (the push URL holds the token)
    return r.stdout.strip()


def push_in_place(repo, tok, version, notes):
    """ROOT is itself a clone of the repository (the working folder): commit and push it."""
    url = f'https://x-access-token:{tok}@github.com/{repo}.git'
    g = lambda *a, check=True: git(*a, cwd=ROOT, check=check)
    for name, text in (('README.md', README), ('.gitignore', GITIGNORE)):
        if not os.path.exists(os.path.join(ROOT, name)):   # (yours once they exist: not overwritten)
            open(os.path.join(ROOT, name), 'w', newline='\n').write(text)
    want = public_files.source_files() + ['README.md', '.gitignore']
    g('add', '--', *want)
    g('add', '-u', '--', '.', f':(exclude){public_files.HAND_MAINTAINED}')   # changed or deleted files already in the repository
    extra = [l[3:] for l in g('status', '--porcelain', '--', '.', f':(exclude){public_files.HAND_MAINTAINED}').splitlines() if l.startswith('??')]
    if extra:
        print('not in the repository (add with git if they belong there):\n  ' + '\n  '.join(extra))
    if not g('diff', '--cached', '--name-only'):
        print('source: no changes')
        return
    g('-c', 'user.name=MNR PC', '-c', 'user.email=noreply@users.noreply.github.com', 'commit', '-m', f'v{version}' + (f': {notes}' if notes else ''))
    g('push', url, 'HEAD')
    print('source pushed')


def push_source(repo, tok, version, notes):
    if os.path.exists(os.path.join(ROOT, '.git')):   # (a file in a git worktree)
        return push_in_place(repo, tok, version, notes)
    url = f'https://x-access-token:{tok}@github.com/{repo}.git'
    if not os.path.isdir(os.path.join(CLONE, '.git')):
        os.makedirs(os.path.dirname(CLONE), exist_ok=True)
        git('clone', url, CLONE, cwd=os.path.dirname(CLONE))
    git('remote', 'set-url', 'origin', url)
    git('pull', '--ff-only', check=False)
    want = set(public_files.source_files())
    for d, dirs, fs in os.walk(CLONE):   # files no longer published leave the repository (server/ is not ours to touch)
        dirs[:] = [x for x in dirs if x != '.git' and not (d == CLONE and x == public_files.HAND_MAINTAINED)]
        for f in fs:
            rel = os.path.relpath(os.path.join(d, f), CLONE).replace('\\', '/')
            if rel not in want and rel not in ('README.md', '.gitignore'):
                os.remove(os.path.join(d, f))
    for rel in sorted(want):
        to = os.path.join(CLONE, rel)
        os.makedirs(os.path.dirname(to), exist_ok=True)
        shutil.copy2(os.path.join(ROOT, rel), to)
    open(os.path.join(CLONE, 'README.md'), 'w', newline='\n').write(README)
    open(os.path.join(CLONE, '.gitignore'), 'w', newline='\n').write(GITIGNORE)
    git('add', '-A')
    if not git('status', '--porcelain'):
        print('source: no changes')
        return
    git('-c', 'user.name=MNR PC', '-c', 'user.email=noreply@users.noreply.github.com', 'commit', '-m', f'v{version}' + (f': {notes}' if notes else ''))
    git('push', 'origin', 'HEAD')
    print('source pushed')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--repo', default=DEFAULT_REPO)
    ap.add_argument('--notes', default='')
    ap.add_argument('--dry-run', action='store_true', help='build both launchers into --out, list the files and print the manifest; no network access, nothing is pushed or uploaded')
    ap.add_argument('--no-build', action='store_true', help="with --dry-run: don't build the launchers (the manifest shows placeholders)")
    ap.add_argument('--no-source', action='store_true', help="don't push the source tree")
    ap.add_argument('--keep-launcher', action='store_true', help="the release keeps the previous release's launchers")
    ap.add_argument('--mac-launchers', metavar='DIR', help='the macOS launchers mac-launcher.yml built (its artifact, unpacked); without it the release keeps the previous macOS launchers')
    ap.add_argument('--version', help='the release version (default: now, YYYY.MM.DD.HHMM); the macOS launchers are built with it first')
    ap.add_argument('--out', help=f'where the launchers are built (default launcher/app_public; with --dry-run {os.path.relpath(DRY_OUT, ROOT)})')
    args = ap.parse_args()
    if args.notes and '\n' not in args.notes and os.path.exists(args.notes):
        sys.exit('--notes takes the text, not a file')
    if args.no_build and not args.dry_run:
        sys.exit('--no-build only goes with --dry-run.')
    pr.REPO = repo = args.repo
    version = args.version or time.strftime('%Y.%m.%d.%H%M')
    tag = f'v{version}'
    out = os.path.abspath(args.out) if args.out else (DRY_OUT if args.dry_run else APP_DIR)
    tok = None if args.dry_run else pr.token()   # (a dry run never reads or writes GitHub)

    if not args.dry_run:
        st, info = pr.api('GET', f'/repos/{repo}', tok)
        if st == 404:
            owner, name = repo.split('/', 1)
            st, info = pr.api('POST', '/user/repos', tok, {'name': name, 'private': True, 'auto_init': True,
                                                            'description': 'ModNation Racers PC, made from your own copy of the game'})
            if st != 201:
                sys.exit(f'Could not create {repo}: {info}')
            print(f'created private repository {repo}')
        elif st != 200:
            sys.exit(f'GitHub: {st} {info}')
        else:
            print(f"{repo}: {'private' if info.get('private') else 'PUBLIC'}")

    files = public_files.runtime_files()
    prev = None
    if not args.dry_run:
        st, rel = pr.api('GET', f'/repos/{repo}/releases/latest', tok)
        if st == 200:
            m = next((a for a in rel['assets'] if a['name'] == 'manifest.json'), None)
            if m:
                prev = json.loads(pr.get_asset(m['url'], tok))
    entries = [{'path': f, 'size': os.path.getsize(os.path.join(ROOT, f)), 'sha256': pr.sha256(os.path.join(ROOT, f))} for f in files]
    old = prev['packs'][0] if prev and prev.get('packs') else None
    rt_changed = not old or sorted((e['path'], e['sha256']) for e in old['files']) != sorted((e['path'], e['sha256']) for e in entries)
    prev_l = pr.prev_launchers(prev)   # the previous release's launchers by platform (an older manifest has only "launcher": Windows)
    if args.keep_launcher and pr.WIN_RID not in prev_l:
        sys.exit('--keep-launcher needs a previous release with a launcher.')
    print(f"{len(files)} runtime files ({'changed' if rt_changed else 'unchanged'}{'; a dry run compares with no previous release' if args.dry_run else ''})")

    if args.dry_run:
        for f in files: print('  ', f)
        src = public_files.source_files()
        print(f'{len(src)} files in the repository source tree')
        built = {} if args.no_build else build_launchers(version, out)
        if args.mac_launchers: built.update(mac_launchers(args.mac_launchers, version))
        manifest = {'version': version, 'notes': args.notes,
                    'packs': [{'name': 'runtime', 'files': f'({len(entries)} files)', 'release': tag, 'asset': 'runtime.zip',
                               'size': '(zip built at upload)', 'sha256': '(zip built at upload)'}]}
        launchers = {}
        for rid in RIDS + MAC_RIDS:
            a = built.get(rid)
            asset = WIN_EXE if rid == 'win-x64' else tar_name(rid)
            launchers[rid] = launcher_entry(tag, a) if a else {'release': tag, 'asset': asset, 'size': '(not built)', 'sha256': '(not built)'}
            print('launcher asset ' + rid + ': ' + (f"{a['path']} ({a['size']:,} bytes)" if a else asset + ' (not built: --no-build)'))
        pr.set_launchers(manifest, launchers)
        print('manifest (dry run):')
        print(json.dumps(manifest, indent=1))
        if 'linux-x64' in built:
            print('contents of ' + LINUX_TAR + ':')
            with tarfile.open(built['linux-x64']['path']) as t:
                for ti in t.getmembers():
                    print(f'  {oct(ti.mode)[2:]:>4} {ti.size:>10,}  {ti.name}')
        return

    if not args.no_source:
        push_source(repo, tok, version, args.notes)
    built = {} if args.keep_launcher else build_launchers(version, out)
    if args.mac_launchers: built.update(mac_launchers(args.mac_launchers, version))
    # per platform: a launcher whose executable is the previous release's keeps its entry (and its upload)
    l_changed = {rid: rid not in prev_l or exe_sha(prev_l[rid]) != (built[rid].get('exeSha256') or built[rid]['sha256'])
                 for rid in built}
    if not rt_changed and not any(l_changed.values()):
        print('Nothing changed in the release.')
        return

    check_release_key()
    st, draft = pr.api('POST', f'/repos/{repo}/releases', tok, {'tag_name': tag, 'name': f'pending {tag}', 'draft': True,
                                                                'body': args.notes or 'Update'})
    if st != 201:
        sys.exit(f'Could not create the release: {draft}')
    os.makedirs(WORK, exist_ok=True)
    manifest = {'version': version, 'notes': args.notes, 'packs': []}
    if rt_changed:
        zp = os.path.join(WORK, 'runtime.zip')
        with zipfile.ZipFile(zp, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for f in files:
                z.write(os.path.join(ROOT, f), f)
        st, draft = pr.api('GET', f"/repos/{repo}/releases/{draft['id']}", tok)
        pr.upload(tok, draft, zp, 'runtime.zip')
        manifest['packs'].append({'name': 'runtime', 'files': entries, 'release': tag, 'asset': 'runtime.zip', 'size': os.path.getsize(zp), 'sha256': pr.sha256(zp)})
        os.remove(zp)
    else:
        manifest['packs'].append(old)
    launchers = {}
    for rid in RIDS + MAC_RIDS:
        if rid not in built:   # --keep-launcher: whatever the previous release had for this platform
            if rid in prev_l: launchers[rid] = prev_l[rid]
        elif l_changed[rid]:
            st, draft = pr.api('GET', f"/repos/{repo}/releases/{draft['id']}", tok)
            pr.upload(tok, draft, built[rid]['path'], built[rid]['asset'])
            launchers[rid] = launcher_entry(tag, built[rid])
        else:
            launchers[rid] = prev_l[rid]
    pr.set_launchers(manifest, launchers)
    mp = os.path.join(WORK, 'manifest.json')
    json.dump(manifest, open(mp, 'w'), indent=1)
    st, draft = pr.api('GET', f"/repos/{repo}/releases/{draft['id']}", tok)
    pr.upload(tok, draft, mp, 'manifest.json')
    release_key('-Sign', mp)   # launchers install nothing without it (Updater.cs SignedByUs)
    st, draft = pr.api('GET', f"/repos/{repo}/releases/{draft['id']}", tok)
    pr.upload(tok, draft, os.path.join(WORK, 'manifest.sig'), 'manifest.sig')
    st, res = pr.api('PATCH', f"/repos/{repo}/releases/{draft['id']}", tok, {'draft': False, 'name': tag, 'make_latest': 'true'})
    if st != 200:
        sys.exit(f'Could not publish the release: {res}')
    print(f'published {tag}: https://github.com/{repo}/releases/tag/{tag}')


if __name__ == '__main__':
    main()
