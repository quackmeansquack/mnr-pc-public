"""Packs the macOS launcher without a Mac: MNRLauncher.app with an ad-hoc signature, as .github/workflows/mac-launcher.yml
makes it with Apple's codesign (GitHub often has no Mac free).

    python -I launcher/mac_pack.py <version YYYY.MM.DD.HHMM> <out dir>     builds both launchers with dotnet and packs them
    python -I launcher/mac_pack.py --check <MNRLauncher.app made by codesign>   signs it again: must give the same bytes

An Apple Silicon Mac runs only signed code. Ad-hoc means without a certificate: checksums of the program's 4 KB pages, of
Info.plist and of the list of the app's other files (_CodeSignature/CodeResources). Players still right-click > Open once."""
import base64, hashlib, io, os, re, struct, subprocess, sys, tarfile, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
IDENT = b'net.quackcraft.mnrlauncher'
sha = lambda b: hashlib.sha256(b).digest()

# the workflow's Info.plist
PLIST = '''<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleName</key><string>ModNation Racers PC</string>
  <key>CFBundleDisplayName</key><string>ModNation Racers PC</string>
  <key>CFBundleIdentifier</key><string>net.quackcraft.mnrlauncher</string>
  <key>CFBundleExecutable</key><string>MNRLauncher</string>
  <key>CFBundleIconFile</key><string>MNRLauncher</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>@VERSION@</string>
  <key>CFBundleVersion</key><string>@ASM@</string>
  <key>LSMinimumSystemVersion</key><string>12.0</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>NSAppTransportSecurity</key><dict><key>NSAllowsLocalNetworking</key><true/></dict>
  <key>NSMicrophoneUsageDescription</key><string>Voice chat in online races.</string>
</dict></plist>
'''


def rule(key, **kv):
    if not kv: return f'\t\t<key>{key}</key>\n\t\t<true/>\n'
    body = ''.join(f'\t\t\t<key>{k}</key>\n\t\t\t' + ('<true/>' if v is True else f'<real>{v}</real>') + '\n' for k, v in kv.items())
    return f'\t\t<key>{key}</key>\n\t\t<dict>\n{body}\t\t</dict>\n'


LPROJ = (rule(r'^Resources/.*\.lproj/', optional=True, weight=1000) + rule(r'^Resources/.*\.lproj/locversion.plist$', omit=True, weight=1100)
         + rule(r'^Resources/Base\.lproj/', weight=1010))
RULES = rule('^Resources/') + LPROJ + rule('^version.plist$')
RULES2 = (rule(r'.*\.dSYM($|/)', weight=11) + rule(r'^(.*/)?\.DS_Store$', omit=True, weight=2000)
          + rule('^(Frameworks|SharedFrameworks|PlugIns|Plug-ins|XPCServices|Helpers|MacOS|Library/(Automator|Spotlight|LoginItems))/', nested=True, weight=10)
          + rule('^.*') + rule(r'^Info\.plist$', omit=True, weight=20) + rule('^PkgInfo$', omit=True, weight=20) + rule('^Resources/', weight=20)
          + LPROJ + rule('^[^/]+$', nested=True, weight=10) + rule(r'^embedded\.provisionprofile$', weight=20) + rule(r'^version\.plist$', weight=20))


def code_resources(res):   # {name under Contents: bytes}
    b64 = lambda b: base64.b64encode(b).decode()
    f1 = ''.join(f'\t\t<key>{n}</key>\n\t\t<data>\n\t\t{b64(hashlib.sha1(d).digest())}\n\t\t</data>\n' for n, d in sorted(res.items()))
    f2 = ''.join(f'\t\t<key>{n}</key>\n\t\t<dict>\n\t\t\t<key>hash2</key>\n\t\t\t<data>\n\t\t\t{b64(sha(d))}\n\t\t\t</data>\n\t\t</dict>\n' for n, d in sorted(res.items()))
    return ('<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n'
            f'<plist version="1.0">\n<dict>\n\t<key>files</key>\n\t<dict>\n{f1}\t</dict>\n\t<key>files2</key>\n\t<dict>\n{f2}\t</dict>\n'
            f'\t<key>rules</key>\n\t<dict>\n{RULES}\t</dict>\n\t<key>rules2</key>\n\t<dict>\n{RULES2}\t</dict>\n</dict>\n</plist>\n').encode()


def sign(exe, info, resources, size=0):
    """The Mach-O program with a new ad-hoc signature in place of the one it has (dotnet's). size: the room to give it."""
    d = bytearray(exe)
    if struct.unpack_from('<I', d)[0] != 0xFEEDFACF: sys.exit('not a 64-bit Mach-O program')
    o, sig, text, link = 32, None, None, None
    for _ in range(struct.unpack_from('<I', d, 16)[0]):
        cmd, n = struct.unpack_from('<2I', d, o); name = bytes(d[o + 8:o + 24]).rstrip(b'\0')
        if cmd == 0x19 and name == b'__TEXT': text = o
        if cmd == 0x19 and name == b'__LINKEDIT': link = o
        if cmd == 0x1D: sig = o
        o += n
    if None in (sig, text, link): sys.exit('no signature to replace in this program')
    limit = struct.unpack_from('<I', d, sig + 8)[0]; pages = (limit + 4095) // 4096
    if limit + struct.unpack_from('<I', d, sig + 12)[0] != len(d) or limit % 16: sys.exit('the signature is not at the end of the program')
    hash_at = 88 + len(IDENT) + 1 + 3 * 32; cd_len = hash_at + 32 * pages
    req, cms = struct.pack('>3I', 0xFADE0C01, 12, 0), struct.pack('>2I', 0xFADE0B01, 8)
    total = 36 + cd_len + len(req) + len(cms); size = max(size, (total + 15) & ~15)
    struct.pack_into('<I', d, sig + 12, size)
    lk = struct.unpack_from('<Q', d, link + 40)[0]; fs = limit + size - lk
    struct.pack_into('<Q', d, link + 48, fs); struct.pack_into('<Q', d, link + 32, (fs + 0x3FFF) & ~0x3FFF)
    d = bytes(d[:limit])
    cd = struct.pack('>9I4B4I3Q2Q'.replace('3Q2Q', 'Q3Q'), 0xFADE0C02, cd_len, 0x20400, 2, hash_at, 88, 3, pages, limit, 32, 2, 0, 12, 0, 0, 0, 0, 0, 0,
                     struct.unpack_from('<Q', d, text + 48)[0], 1)
    cd += IDENT + b'\0' + sha(resources) + sha(req) + sha(info) + b''.join(sha(d[i:i + 4096]) for i in range(0, limit, 4096))
    assert len(cd) == cd_len
    sb = struct.pack('>3I', 0xFADE0CC0, total, 3) + struct.pack('>6I', 0, 36, 2, 36 + cd_len, 0x10000, 36 + cd_len + len(req)) + cd + req + cms
    return d + sb.ljust(size, b'\0')


def check(app):
    c = os.path.join(app, 'Contents'); rd = lambda *p: open(os.path.join(c, *p), 'rb').read()
    res = {'Resources/' + n: rd('Resources', n) for n in os.listdir(os.path.join(c, 'Resources'))}
    exe, info, cr = rd('MacOS', 'MNRLauncher'), rd('Info.plist'), rd('_CodeSignature', 'CodeResources')
    mine = code_resources(res); print('CodeResources:', 'the same' if mine == cr else 'DIFFERENT')
    o = 32
    while struct.unpack_from('<I', exe, o)[0] != 0x1D: o += struct.unpack_from('<I', exe, o + 4)[0]
    again = sign(exe, info, cr, struct.unpack_from('<I', exe, o + 12)[0])
    diff = [i for i in range(min(len(exe), len(again))) if exe[i] != again[i]] if again != exe else []
    print('program:', 'the same' if again == exe else f'DIFFERENT ({len(exe)} / {len(again)} bytes, {len(diff)} differ, first at {diff[:1]})')
    return mine == cr and again == exe


def pack(version, out):
    if not re.fullmatch(r'\d{4}\.\d\d\.\d\d\.\d{4}', version): sys.exit('version: YYYY.MM.DD.HHMM')
    asm = '.'.join(str(int(x)) for x in version.split('.')); os.makedirs(out, exist_ok=True)
    rd = lambda p: open(os.path.join(HERE, *p.split('/')), 'rb').read()
    res = {'Resources/MNRLauncher.icns': rd('mac/MNRLauncher.icns'), 'Resources/THIRD_PARTY_NOTICES.txt': rd('linux/THIRD_PARTY_NOTICES.txt').replace(b'\r\n', b'\n')}
    info = PLIST.replace('@VERSION@', version).replace('@ASM@', asm).encode(); cr = code_resources(res)
    for rid in ('osx-arm64', 'osx-x64'):
        with tempfile.TemporaryDirectory() as t:
            subprocess.run(['dotnet', 'publish', os.path.join(HERE, 'MNRLauncher.Avalonia'), '-c', 'Release', '-p:Edition=Public', '-r', rid, '--self-contained', 'true',
                            '-p:PublishSingleFile=true', '-p:IncludeNativeLibrariesForSelfExtract=true', '-p:EnableCompressionInSingleFile=true', '-p:DebugType=none',
                            f'-p:Version={asm}', f'-p:InformationalVersion={version}', '-o', t, '-v', 'q', '-nologo'], check=True)
            exe = sign(open(os.path.join(t, 'MNRLauncher'), 'rb').read(), info, cr)
        files = {'Contents/MacOS/MNRLauncher': exe, 'Contents/Info.plist': info, 'Contents/_CodeSignature/CodeResources': cr, **{'Contents/' + n: d for n, d in res.items()}}
        with tarfile.open(os.path.join(out, f'MNRLauncher-{rid}.tar.gz'), 'w:gz') as tf:
            dirs = sorted({'MNRLauncher.app'} | {'MNRLauncher.app/' + os.path.dirname(n) for n in files} | {'MNRLauncher.app/Contents'})
            for n in dirs + sorted(files):
                i = tarfile.TarInfo(n if n in dirs else 'MNRLauncher.app/' + n); i.mtime = int(os.path.getmtime(__file__)); i.uname, i.gname = 'root', 'wheel'
                if n in dirs: i.type, i.mode = tarfile.DIRTYPE, 0o755; tf.addfile(i)
                else: i.size, i.mode = len(files[n]), 0o755 if '/MacOS/' in n else 0o644; tf.addfile(i, io.BytesIO(files[n]))
        open(os.path.join(out, f'MNRLauncher-{rid}.exe.sha256'), 'w', newline='\n').write(hashlib.sha256(exe).hexdigest() + '\n')
        print(rid, len(exe), 'bytes, signed')
    open(os.path.join(out, 'version.txt'), 'w', newline='\n').write(version + '\n')


if __name__ == '__main__':
    if len(sys.argv) != 3: sys.exit(__doc__)
    if sys.argv[1] == '--check': sys.exit(0 if check(sys.argv[2]) else 1)
    pack(sys.argv[1], sys.argv[2])
