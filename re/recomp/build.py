"""Build the recompiled EBOOT + host into recomp/out*/mnr[.exe] with clang, in parallel.

Usage: python -I build.py [--target windows|linux|linux-arm64|macos-arm64|macos-x64] [--regen] [--opt O1] [--jobs N] [--host-only [--errors N]]
  --target     windows (llvm-mingw; cross-compiles from a Linux host) or linux (system clang, or $CC); default = this OS.
               linux-arm64, macos-arm64, macos-x64 (experimental): $CC or clang; output out[_v111]_<target>/mnr.
               Windows output is out[_v111]/mnr.exe, Linux output is out[_v111]_linux/mnr (objects never mix).
  --regen      re-run ppu2c.py over the whole EBOOT text first
  --host-only  fast check: compile only the host runtime files (HOST_FILES) into out_hostcheck_<target>/; no
               translation, no link, no EBOOT.elf needed. Prints the first --errors N error lines per failed file,
               then 'host-only <target>: X ok, Y failed'; exit code 1 if any failed.
Object files are reused when newer than their source and runtime.h.
"""
import argparse
import threading
import concurrent.futures
import hashlib
import os
import re
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
RE = os.path.dirname(HERE)
OUT = os.path.join(HERE, 'out')
# Builds of the game's executable: the disc version and the 1.11 patch. Each has its own decrypted ELF,
# Ghidra function list, hooks, guest-address header, SPU program list and output directory.
GAMES = {
    'v100': dict(elf=os.path.join(RE, 'bin', 'EBOOT.elf'), funcs=os.path.join(RE, 'functions.tsv'), hooks='hooks_v100.txt',
                 header='game_v100.h', out=os.path.join(HERE, 'out'), text_hi='d30a28', spu=None),
    'v111': dict(elf=os.path.join(RE, 'bin_v111', 'EBOOT.elf'), funcs=os.path.join(RE, 'functions_v111.tsv'), hooks='hooks_v111.txt',
                 header='game_v111.h', out=os.path.join(HERE, 'out_v111'), text_hi='d53b78',
                 spu=['13c1e80', '13c3780', '13c4f80', '13c7180',
                      '13a9d00', '13c8a80', '13a4c00', '1396080', '13b7180', '139e980', '1386600', '13e2080', '13d7d00', '13d1a80',
                      'job:e7d700:490', 'job:e7ce00:110', 'job:e80700:1b10', 'job:e7ea00:910', 'job:e7fe80:810',
                      'job:e84700:1f10', 'job:e89e00:2610', 'job:e90780:1710', 'job:e91f00:1990', 'job:e93900:88a0', 'job:e9c200:4c10',
                      'job:ea6480:890', 'job:ea6d80:f10', 'job:ea0e80:4510']),
}
TOOLS = os.path.join(os.path.dirname(RE), 'tools')
LLVM_MINGW_URL = 'https://github.com/mstorsjo/llvm-mingw/releases/download/20261006/'
MAC_LIBS = ['-lSDL3', '-lshaderc_shared', '-lMoltenVK']   # macOS: the game links MoltenVK (Vulkan on Metal) itself: no Vulkan loader
LINUX_LIBS = ['-lSDL3', '-lshaderc_shared', '-lvulkan']   # SDL3 (present_sdl.c, input_sdl.c, audio_sdl.c, voice_sdl.c); shaderc (-lshaderc_shared: rsx_glsltest.c, the Vulkan backend's runtime compile); Vulkan (rsx_vk*.c)
# Per-target compiler, extra compile flags, link flags, libraries, default exe name and output-dir suffix.
if sys.platform == 'win32':
    WIN_CC = os.path.join(TOOLS, 'llvm-mingw-20261006-ucrt-x86_64', 'bin', 'clang.exe')
    WIN_URL = LLVM_MINGW_URL + 'llvm-mingw-20261006-ucrt-x86_64.zip'
else:   # cross-compile from Linux
    WIN_CC = os.path.join(TOOLS, 'llvm-mingw-20261006-ucrt-ubuntu-22.04-x86_64', 'bin', 'x86_64-w64-mingw32-clang')
    WIN_URL = LLVM_MINGW_URL + 'llvm-mingw-20261006-ucrt-ubuntu-22.04-x86_64.tar.xz'
TARGETS = {
    'windows': dict(cc=WIN_CC, url=WIN_URL, cflags=[], ldflags=['-Wl,--stack,268435456'],
                    libs=['-lgdi32', '-luser32', '-lwinmm', '-ld3d11', '-ldinput8', '-lws2_32', '-ldxgi', '-ld3dcompiler_47',
                          '-ldxguid', '-lsynchronization', '-lbcrypt'],
                    exe='mnr.exe', suffix=''),
    'linux': dict(cc=os.environ.get('CC') or 'clang', url=None, cflags=['-fno-pie'], ldflags=['-no-pie', '-pthread'],
                  libs=['-lm', '-ldl', *LINUX_LIBS], exe='mnr', suffix='_linux'),   # main stack: set up in C
    # ARM64 Linux (handhelds, Raspberry Pi 4/5 class boards; experimental): the same build for aarch64. $CC: the build
    # kit's script for Zig's clang -target aarch64-linux-gnu.2.35, or the system clang on an ARM Linux PC
    'linux-arm64': dict(cc=os.environ.get('CC') or 'clang', url=None, cflags=['-fno-pie'], ldflags=['-no-pie', '-pthread'],
                        libs=['-lm', '-ldl', *LINUX_LIBS], exe='mnr', suffix='_linux_arm64', arch='arm64'),
    # macOS (experimental): Apple Silicon and Intel Macs. Apple's clang (Xcode command line tools), SDL3, shaderc and
    # the Vulkan loader with MoltenVK (Vulkan on Metal). macOS programs are always position-independent
    'macos-arm64': dict(cc=os.environ.get('CC') or 'clang', url=None, cflags=['-target', 'arm64-apple-macos11'],
                        ldflags=['-target', 'arm64-apple-macos11', '-pthread', '-Wl,-rpath,@executable_path'],
                        libs=['-lm', *MAC_LIBS], exe='mnr', suffix='_macos_arm64', arch='arm64'),
    'macos-x64': dict(cc=os.environ.get('CC') or 'clang', url=None, cflags=['-target', 'x86_64-apple-macos10.15'],
                      ldflags=['-target', 'x86_64-apple-macos10.15', '-pthread', '-Wl,-rpath,@executable_path'],
                      libs=['-lm', *MAC_LIBS], exe='mnr', suffix='_macos_x64'),
}
# CPU baselines for ARM64 (--march auto): any ARMv8 Linux board (Cortex-A53/A55/A72 handhelds), Apple M1 and newer
ARM_MARCH = {'linux-arm64': ['-mcpu=generic'], 'macos-arm64': ['-mcpu=apple-m1']}
# The runtime/host sources + headers copied next to the generated code (single source of truth for build and --host-only)
HOST_FILES = ['plat.h', 'simd.h', 'simd_port.h', 'spu_native.h', 'plat_sock.h', 'cpu_pick.h', 'plat_win.c', 'plat_posix.c', 'runtime.h', 'vmx.h', 'host.h', 'host.c', 'replay.h', 'speedo.h', 'rtmode.h', 'rtweap.h', 'rsx.h', 'rsx.c', 'present.h', 'present.c', 'present_sdl.c', 'rsx_shader.h', 'rsx_shader.c', 'rsx_render.c', 'png.h', 'png.c', 'imgenc.h', 'imgenc.c', 'input.h', 'ps_rumble.h', 'input.c', 'input_sdl.c', 'net.h', 'net.c', 'p2p.h', 'p2p.c', 'native.c', 'audio.h', 'audio_core.h', 'audio_core.c', 'audio.c', 'audio_sdl.c', 'pcsettings.h', 'pcsettings.c', 'rsx_hlsl.h', 'rsx_hlsl.c', 'rsx_hlsltest.c', 'rsx_glsl.h', 'rsx_glsl.c', 'rsx_glsltest.c', 'rsx_tex.h', 'rsx_gpu.h', 'rsx_upscale.h', 'shader_seed.h', 'rsx_gpu_common.c', 'rsx_d3d.c', 'rsx_vk.h', 'rsx_vk.c', 'rsx_vk_dev.c', 'rsx_vk_present.c', 'overlay_text.h', 'overlay_text.c', 'trophy.h', 'trophy.c', 'stb_truetype.h', 'spu.h', 'spu.c', 'spu_core.h', 'voice.h', 'voice_core.h', 'voice_core.c', 'voice.c', 'voice_sdl.c', 'voice_celp.c', 'fwextract.h', 'fwextract.c', 'fwaes.h', 'fwaes.c', 'fwkeys.h', 'assets/sign_community_hot_laps.dxt1']
CC = None          # the active target's compiler / extra compile flags (set in main)
CFLAGS = []


def dep_mtime(path, seen=None):
    """Newest mtime of a source and the local headers it includes, recursively."""
    seen = set() if seen is None else seen
    if path in seen or not os.path.exists(path):
        return 0
    seen.add(path)
    t = os.path.getmtime(path)
    for m in re.finditer(r'^\s*#\s*include\s+"([^"]+)"', open(path, errors='replace').read(), re.M):
        t = max(t, dep_mtime(os.path.join(os.path.dirname(path), m.group(1)), seen))
    return t


MARCH = 'x86-64-v2'   # (set in main: --march)
TARGET = 'windows'    # (set in main: --target)


def cpu_has_v3():
    """This PC's CPU has the x86-64-v3 set (AVX2, FMA, BMI1/2, LZCNT, MOVBE, F16C): Haswell / Excavator / Ryzen and newer."""
    try:
        if sys.platform == 'win32':
            import ctypes
            if not ctypes.windll.kernel32.IsProcessorFeaturePresent(40):   # PF_AVX2_INSTRUCTIONS_AVAILABLE
                return False
            # every CPU with AVX2 has the rest of the v3 set except a few VIA/Zhaoxin parts; ask clang to be sure
            probe = os.path.join(HERE, 'out_cpuprobe')
            os.makedirs(probe, exist_ok=True)
            src, exe = os.path.join(probe, 'probe.c'), os.path.join(probe, 'probe.exe')
            open(src, 'w').write('int main(void){__builtin_cpu_init();return !(__builtin_cpu_supports("avx2")&&__builtin_cpu_supports("fma")'
                                 '&&__builtin_cpu_supports("bmi")&&__builtin_cpu_supports("bmi2")&&__builtin_cpu_supports("movbe")'
                                 '&&__builtin_cpu_supports("f16c")&&__builtin_cpu_supports("lzcnt"));}\n')
            if subprocess.run([CC, '-O1', src, '-o', exe], capture_output=True).returncode: return False
            return subprocess.run([exe], capture_output=True).returncode == 0
        flags = open('/proc/cpuinfo').read().split('flags')[1].split('\n')[0].split()
        return all(f in flags for f in ('avx2', 'fma', 'bmi1', 'bmi2', 'movbe', 'f16c', 'abm'))
    except Exception:
        return False
DEBUG = '-gline-tables-only'   # function names and line numbers (crash reports, profiles); full -g took 2.5 times the memory on the big files
PGO = []   # -fprofile-generate / -fprofile-use=... (main)
PGO_GEN_SKIP = {'recomp_041.c', 'recomp_063.c', 'recomp_065.c', 'recomp_068.c'}   # their huge functions took the instrumented -O2 compile over an hour each
# A profile names a file's static functions with the path of the file: without this they were only found in the folder the
# profile was recorded in (938 functions, gcm_thread among them, went without one everywhere else until 2026-12-25)
PGO_NAMES = ['-mllvm', '-static-func-strip-dirname-prefix=99']


def compile_one(src, opt, lto):
    obj = src[:-2] + ('.lto.o' if lto else '.o')
    if os.path.exists(obj) and os.path.getmtime(obj) > dep_mtime(src):
        return src, 0, ''
    flags = ['-flto=thin'] if lto else []
    # CPU level (--march): x86-64-v2 runs on any x86-64 PC from ~2009 (SSE4.2; the VMX helpers in vmx.h have SSE versions
    # of their AVX2/FMA operations); x86-64-v3 adds AVX2/FMA. No FP contraction, so results match the Cell
    flags = flags + (ARM_MARCH[TARGET] if TARGET in ARM_MARCH else x86_cpu_flags()) + ['-ffp-contract=off']
    pgo = PGO
    if '-fprofile-generate' in PGO and os.path.basename(src) in PGO_GEN_SKIP: pgo = []   # instrumenting these took hours
    p = subprocess.run([CC, f'-{opt}', DEBUG, '-w', '-fwrapv', *CFLAGS, *flags, *pgo, '-c', src, '-o', obj],
                       capture_output=True, text=True)
    return src, p.returncode, p.stderr


def free_memory():
    """Memory programs can still get, in bytes (0: unknown). MNR_BUILD_MEMORY=<GB> sets it by hand."""
    try:
        if os.environ.get('MNR_BUILD_MEMORY'): return int(float(os.environ['MNR_BUILD_MEMORY']) * 2**30)
        if sys.platform == 'win32':
            import ctypes
            m = (ctypes.c_uint64 * 8)(); m[0] = 64   # MEMORYSTATUSEX: length + load, total, available, ...
            return m[2] if ctypes.windll.kernel32.GlobalMemoryStatusEx(m) else 0
        if sys.platform == 'darwin':
            return int(subprocess.run(['sysctl', '-n', 'hw.memsize'], capture_output=True, text=True).stdout) // 2
        return next(int(l.split()[1]) * 1024 for l in open('/proc/meminfo') if l.startswith('MemAvailable:'))
    except Exception:
        return 0
def jobs_for(jobs, base, each, what):
    """Fewer threads at once when the memory wouldn't do for all of them: slower, but it gets there."""
    free = free_memory()
    n = max(1, min(jobs, int((free - base) // each))) if free else jobs
    if n < jobs: print(f'{what}: {n} at a time instead of {jobs} ({free / 2**30:.1f} GB of memory free)', flush=True)
    return n
class Memory:
    """Lets a compile start once the memory it needs is free: about 120 MB per MB of C (measured: 1.8 GB for an 18 MB SPU
    program, 0.7 GB for a 5 MB file). A file too big for the budget runs alone."""
    def __init__(self):
        self.budget = self.left = max((free_memory() or 1 << 50) - (512 << 20), 1)
        self.cv = threading.Condition()
    def run(self, fn, src, *args):
        need = min((200 << 20) + 120 * os.path.getsize(src), self.budget)
        with self.cv:
            self.cv.wait_for(lambda: self.left >= need)
            self.left -= need
        try:
            return fn(src, *args)
        finally:
            with self.cv: self.left += need; self.cv.notify_all()
# The ThinLTO link takes under 2.5 GB with 4 threads, and more threads don't make it faster (one huge file sets the pace)
LINK_BASE, LINK_MEM, LTO_MEM = 512 << 20, 512 << 20, 4 << 30


def stamp_mode(out, mode):
    """Objects built for another CPU baseline / target / PGO mode are deleted."""
    stamp = os.path.join(out, 'march.txt')
    if not os.path.exists(stamp) or open(stamp).read().strip() != mode:
        for f in os.listdir(out):
            if f.endswith('.o'):
                os.remove(os.path.join(out, f))
        open(stamp, 'w').write(mode)


def write_opts(out, args):
    opts = os.path.join(out, 'build_opts.h')   # rewritten only when it changes (everything including runtime.h rebuilds)
    want = ('#define MNR_TRACE 1' + chr(10) if args.trace else '') + ('#define MNR_PGO_GEN 1' + chr(10) if args.pgo_gen else '') or '/* no options */' + chr(10)
    if not os.path.exists(opts) or open(opts).read() != want:
        open(opts, 'w').write(want)


_ZIG = None
def x86_cpu_flags():
    """-march for the compiler. Zig's clang (the Linux kit) knows no x86-64-v2 and takes -mtune=haswell as the CPU to build
    for: every Linux build until 2026-12-21 needed a Haswell (2013) and died of an illegal instruction on anything older."""
    global _ZIG
    if _ZIG is None and TARGET != 'linux': _ZIG = False   # (only that kit; an ARM Mac's clang, asked without the -target, knows no x86 at all)
    if _ZIG is None:
        r = subprocess.run([CC, *CFLAGS, '-march=x86-64-v2', '-E', '-x', 'c', '-'], input='', capture_output=True, text=True)
        _ZIG = r.returncode != 0
    return ['-mcpu=' + MARCH.replace('-', '_')] if _ZIG else [f'-march={MARCH}', '-mtune=haswell']


def host_only(args, g):
    """Compile just the HOST_FILES .c files for the target (no ppu2c/spu2c, no link); returns the exit code."""
    global OUT, PGO
    OUT = os.path.join(HERE, f'out_hostcheck_{args.target}')
    os.makedirs(OUT, exist_ok=True)
    shutil.copy2(os.path.join(HERE, g['header']), os.path.join(OUT, 'game.h'))
    if args.pgo_gen: PGO = ['-fprofile-generate', *PGO_NAMES]
    elif args.pgo_use: PGO = [f'-fprofile-use={os.path.abspath(args.pgo_use)}', *PGO_NAMES, '-Wno-profile-instr-out-of-date', '-Wno-profile-instr-unprofiled']
    stamp_mode(OUT, f'{MARCH} {args.target} {args.opt} {DEBUG}' + (' pgo-gen' if args.pgo_gen else ' pgo-use' if args.pgo_use else ''))
    write_opts(OUT, args)
    for f in HOST_FILES:
        shutil.copy2(os.path.join(HERE, f), OUT)
    sources = [os.path.join(OUT, f) for f in HOST_FILES if f.endswith('.c')]
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(lambda s: compile_one(s, args.opt, False), sources))
    failed = [(s, e) for s, rc, e in results if rc]
    for s, e in failed:
        lines = e.splitlines()
        errs = [l for l in lines if 'error:' in l] or lines   # clang's notes/source excerpts are noise here
        print(f'--- {os.path.basename(s)}: {len(errs)} error line(s)' + (f', first {args.errors}' if len(errs) > args.errors else ''))
        print('\n'.join(l.replace(OUT + os.sep, '') for l in errs[:args.errors]))
    print(f'host-only {args.target}: {len(results) - len(failed)} ok, {len(failed)} failed')
    return 1 if failed else 0


def default_target():
    import platform
    arm = platform.machine().lower() in ('arm64', 'aarch64')
    if sys.platform == 'win32': return 'windows'
    if sys.platform == 'darwin': return 'macos-arm64' if arm else 'macos-x64'
    return 'linux-arm64' if arm else 'linux'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--regen', action='store_true')
    ap.add_argument('--opt', default=None, help='clang -O level (default O2; O0 with --host-only)')
    ap.add_argument('--pgo-gen', action='store_true', help='profile-guided optimisation, step 1: an instrumented build (writes re/mnr.profraw on close)')
    ap.add_argument('--pgo-use', metavar='PROFDATA', help='step 2: build optimised with a merged profile (llvm-profdata merge -o mnr.profdata mnr.profraw)')
    ap.add_argument('--trace', action='store_true', help='fill the per-thread call ring on every guest call (crash dumps; slower)')
    ap.add_argument('--jobs', type=int, default=os.cpu_count())
    ap.add_argument('--exe', default=None, help='output name in the output dir (default mnr.exe / mnr; link a copy while it is running)')
    ap.add_argument('--lto', action='store_true', help='ThinLTO: cross-file inlining (objects *.lto.o)')
    ap.add_argument('--spu', action='store_true', help='recompile the SPU programs (spu2c.py) for this build')
    ap.add_argument('--game', default='v111', choices=sorted(GAMES), help='which EBOOT build: v100 (disc) or v111 (1.11 patch)')
    ap.add_argument('--target', default=default_target(), choices=sorted(TARGETS),
                    help='windows (llvm-mingw, cross-compiles on Linux), linux, linux-arm64, macos-arm64 or macos-x64 (system clang / $CC); default: this PC')
    ap.add_argument('--march', default='auto', choices=['auto', 'x86-64-v2', 'x86-64-v3'],
                    help='CPU level. auto (default): x86-64-v3 when building for this PC and its CPU has it (AVX2/FMA, about 8%% faster), '
                         'else x86-64-v2. Builds handed to other PCs (publish_release.py) must be x86-64-v2')
    ap.add_argument('--host-only', action='store_true', help='compile only the host runtime files into out_hostcheck_<target>/ (fast check; no translation or link)')
    ap.add_argument('--errors', type=int, default=20, metavar='N', help='--host-only: error lines shown per failed file')
    args = ap.parse_args()
    t0 = time.time()
    g = GAMES[args.game]
    tg = TARGETS[args.target]
    global OUT, CC, CFLAGS
    CC, CFLAGS = tg['cc'], tg['cflags']
    if args.target == 'windows' and not os.path.exists(CC):
        sys.exit(f'build.py: the Windows compiler is missing: {CC}\n'
                 f'download {tg["url"]}\nand extract it into {TOOLS}')
    if args.target != 'windows' and not shutil.which(CC):
        sys.exit(f'build.py: C compiler not found: {CC} (set $CC)')
    if args.lto and not args.host_only and 0 < free_memory() < LTO_MEM:
        print(f'[memory] {free_memory() / 2**30:.1f} GB free: building without the optimisation across files, which needs {LTO_MEM >> 30} GB', flush=True)
        args.lto = False
    if args.lto and args.target.startswith('linux') and not args.host_only and not shutil.which('ld.lld'):
        print('warning: ld.lld not found on PATH; ThinLTO needs it, building the linux target without --lto', flush=True)
        args.lto = False
    if args.opt is None: args.opt = 'O0' if args.host_only else 'O2'
    global MARCH, TARGET
    TARGET = args.target
    native = args.target == default_target()
    MARCH = args.march if args.march != 'auto' else 'x86-64-v3' if native and cpu_has_v3() else 'x86-64-v2'
    if tg.get('arch') == 'arm64': MARCH = ' '.join(ARM_MARCH[args.target])
    print(f'[march] {MARCH}', flush=True)
    if args.host_only: sys.exit(host_only(args, g))
    OUT = g['out'] + tg['suffix']
    os.makedirs(OUT, exist_ok=True)
    # again whenever the translator or the hook list changes: a new hook would silently be left out
    ppu_stamp, ppu_hash = os.path.join(OUT, 'ppu2c.stamp'), hashlib.sha256()
    for f in ('ppu2c.py', 'ppu_regs.py', g['hooks']):
        with open(os.path.join(HERE, f), 'rb') as h: ppu_hash.update(h.read())
    ppu_old = open(ppu_stamp).read().strip() if os.path.exists(ppu_stamp) else ''
    if args.regen or ppu_old != ppu_hash.hexdigest() or not any(f.startswith('recomp_') for f in os.listdir(OUT)):
        print('[stage] translating the game code to C', flush=True)   # ([stage]/[compile] lines: the launcher's progress)
        env = dict(os.environ, MNR_HOOKS=os.path.join(HERE, g['hooks']))
        subprocess.run([sys.executable, '-I', os.path.join(HERE, 'ppu2c.py'), g['elf'], g['funcs'], OUT, '10000', g['text_hi']],
                       check=True, env=env)
        with open(ppu_stamp, 'w') as f: f.write(ppu_hash.hexdigest())
    # SPU programs compiled ahead of time: again whenever spu2c.py changes (its output and table layout change with it,
    # and the launcher's update builds don't pass --spu)
    spu_stamp = os.path.join(OUT, 'spu2c.stamp')
    with open(os.path.join(HERE, 'spu2c.py'), 'rb') as f: spu_hash = hashlib.sha256(f.read()).hexdigest()
    spu_old = open(spu_stamp).read().strip() if os.path.exists(spu_stamp) else ''
    if g['spu'] and (args.spu or spu_old != spu_hash or not os.path.exists(os.path.join(OUT, 'spu_progs.c'))):
        print('[stage] translating the SPU programs', flush=True)
        subprocess.run([sys.executable, '-I', os.path.join(HERE, 'spu2c.py'), g['elf'], OUT, *g['spu']], check=True)
        with open(spu_stamp, 'w') as f: f.write(spu_hash)
    shutil.copy2(os.path.join(HERE, g['header']), os.path.join(OUT, 'game.h'))
    global PGO
    if args.pgo_gen: PGO = ['-fprofile-generate', *PGO_NAMES]
    elif args.pgo_use: PGO = [f'-fprofile-use={os.path.abspath(args.pgo_use)}', *PGO_NAMES, '-Wno-profile-instr-out-of-date', '-Wno-profile-instr-unprofiled']
    mode = MARCH + ('' if args.target == 'windows' else ' ' + args.target) + (' pgo-gen' if args.pgo_gen else f' pgo-use {os.path.getmtime(args.pgo_use):.0f}' if args.pgo_use else '')
    if MARCH == 'x86-64-v2' and args.target == 'linux' and x86_cpu_flags()[0].startswith('-mcpu'): mode += ' cpu2'   # (objects from before x86_cpu_flags were Haswell's: made again)
    stamp_mode(OUT, mode)
    write_opts(OUT, args)
    for f in HOST_FILES:
        shutil.copy2(os.path.join(HERE, f), OUT)
    sources = sorted(os.path.join(OUT, f) for f in os.listdir(OUT) if f.endswith('.c'))
    sources.sort(key=os.path.getsize, reverse=True)   # the big ones first: they'd hold up the end
    failed = []
    print(f'[stage] compiling {len(sources)} files', flush=True)
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        mem = Memory()
        futs = [pool.submit(mem.run, compile_one, s, args.opt, args.lto) for s in sources]
        for i, fu in enumerate(concurrent.futures.as_completed(futs), 1):
            src, rc, err = fu.result()
            print(f'[compile] {i}/{len(sources)} {os.path.basename(src)}', flush=True)
            if rc:
                failed.append(f'{os.path.basename(src)}: {err}')
    if failed:
        print('\n'.join(x[:600] for x in failed[:5]))
        sys.exit('compile failed')
    suffix = '.lto.o' if args.lto else '.o'
    objs = sorted(os.path.join(OUT, f) for f in os.listdir(OUT) if f.endswith(suffix) and (args.lto or not f.endswith('.lto.o')))
    print('[stage] linking (optimising across files)' if args.lto else '[stage] linking', flush=True)
    lto_link = ['-flto=thin', f'-{args.opt}', f'-Wl,--thinlto-jobs={jobs_for(min(args.jobs, 4), LINK_BASE, LINK_MEM, "linking")}'] if args.lto else []
    if args.lto and args.target.startswith('linux'): lto_link.insert(0, '-fuse-ld=lld')   # (the system default, GNU ld, has no ThinLTO options)
    exe = args.exe or tg['exe']
    subprocess.run([CC, *lto_link, *(['-fprofile-generate'] if args.pgo_gen else []), DEBUG, *tg['ldflags'], *objs, *tg['libs'], '-o', os.path.join(OUT, exe)], check=True)
    # the Linux build kit's SDL3 and shaderc go next to the game, which finds them there ($ORIGIN): nothing to install
    kit_libs = os.environ.get('MNR_RUNTIME_LIBS') if args.target != 'windows' else None
    if kit_libs:
        for f in os.listdir(kit_libs):
            if ('.so' in f or f.endswith('.dylib')) and not (f.startswith('libvulkan') and args.target.startswith('linux')):   # (Linux: the system's Vulkan loader, which finds the GPU driver; macOS has none: the kit's loader and MoltenVK go with the game)
                dst = os.path.join(OUT, f)
                if os.path.lexists(dst): os.remove(dst)
                src = os.path.join(kit_libs, f)
                if os.path.islink(src): os.symlink(os.readlink(src), dst)
                else: shutil.copy2(src, dst)
    print(f'built {os.path.relpath(os.path.join(OUT, exe), HERE)} ({args.game}) from {len(sources)} sources in {time.time() - t0:.0f}s')


if __name__ == '__main__':
    main()
