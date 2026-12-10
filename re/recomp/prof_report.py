"""Report for the Linux MNR_PROFILE sampler (host.c): per thread name, the hottest functions by own and inclusive samples.

  python3 -I prof_report.py <dir with mnr_profile.bin> <the mnr executable that ran> [thread-name filter] [rows]

<dir> holds mnr_profile.bin, mnr_profile_threads.txt and mnr_profile_maps.txt (the game's working directory).
SKIP=0.3 drops the first 30% of the samples (boot, menus); CALLERS=<name> also lists the call paths into a function
(DEPTH=<n> frames). Symbols come from llvm-symbolizer; generated guest code shows as f_<guest address>.
"""
import bisect, collections, os, struct, subprocess, sys

d, exe = sys.argv[1], sys.argv[2]
only = sys.argv[3] if len(sys.argv) > 3 and sys.argv[3] != '-' else None
top = int(sys.argv[4]) if len(sys.argv) > 4 else 40
names = {}
for l in open(os.path.join(d, 'mnr_profile_threads.txt')):
    i, n = l.rstrip('\n').split(' ', 1); names[int(i)] = n
maps = []
for l in open(os.path.join(d, 'mnr_profile_maps.txt')):
    p = l.split()
    if len(p) >= 6 and 'x' in p[1]:
        a, b = (int(x, 16) for x in p[0].split('-')); maps.append((a, b, int(p[2], 16), p[5]))
maps.sort(); starts = [m[0] for m in maps]
data = open(os.path.join(d, 'mnr_profile.bin'), 'rb').read()
recs, o = [], 0
while o + 8 <= len(data):
    t, n = struct.unpack_from('<II', data, o); o += 8
    recs.append((names.get(t, '?'), struct.unpack_from('<%dQ' % n, data, o))); o += 8 * n
recs = [r for r in recs[int(len(recs) * float(os.environ.get('SKIP', '0'))):] if not only or only in r[0]]
exe_name = os.path.basename(exe)
by_obj = collections.defaultdict(set)   # object file -> pcs (file offsets for libraries; the exe is not PIE)
for _, pcs in recs:
    for i, pc in enumerate(pcs):
        q = pc if i == 0 else pc - 1
        k = bisect.bisect_right(starts, q) - 1
        if k >= 0 and maps[k][0] <= q < maps[k][1] and os.path.basename(maps[k][3]) != exe_name and maps[k][3].startswith('/'):
            by_obj[maps[k][3]].add((q, q - maps[k][0] + maps[k][2]))
        else:
            by_obj[exe].add((q, q))
sym = {}
for path, pcs in by_obj.items():
    pcs = sorted(pcs)
    out = subprocess.run(['llvm-symbolizer', '--obj=' + path, '--functions=linkage', '--no-inlines'],
                         input='\n'.join(hex(off) for _, off in pcs), capture_output=True, text=True).stdout.strip('\n').split('\n\n')
    pre = '' if path == exe else os.path.basename(path) + ':'
    for (q, off), b in zip(pcs, out):
        f = b.split('\n')[0]; sym[q] = pre + (f if f != '??' else hex(off))
def S(pc, i): q = pc if i == 0 else pc - 1; return sym.get(q, hex(q))
groups = collections.defaultdict(list)
for g, pcs in recs: groups[g].append([S(pc, i) for i, pc in enumerate(pcs)])
tgt, depth = os.environ.get('CALLERS'), int(os.environ.get('DEPTH', '3'))
for g, lst in sorted(groups.items(), key=lambda x: -len(x[1])):
    tot = len(lst)
    print('=== %s: %d samples' % (g, tot))
    flat = collections.Counter(p[0] for p in lst if p)
    incl = collections.Counter(); [incl.update(set(p)) for p in lst]
    print('  -- self');      [print('  %5.1f%% %s' % (100 * n / tot, f)) for f, n in flat.most_common(top)]
    print('  -- inclusive'); [print('  %5.1f%% %s' % (100 * n / tot, f)) for f, n in incl.most_common(top)]
    if tgt:
        c = collections.Counter()
        for p in lst:
            for i, nm in enumerate(p):
                if tgt in nm: c[' <- '.join(p[i + 1:i + 1 + depth])] += 1; break
        print('  -- callers of %s' % tgt); [print('  %5.1f%% %s' % (100 * n / tot, f)) for f, n in c.most_common(25)]
