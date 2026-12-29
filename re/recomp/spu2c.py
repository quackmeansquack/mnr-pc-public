"""Ahead-of-time compiler for the SPU programs embedded in the EBOOT.

Each program becomes one C function (two of them several, one per file: SPLIT): every instruction gets a label and a call
`spu_exec(s, <word>, <pc>)` (spu_core.h, always inlined), so Clang constant-folds the decoding. After
each instruction the generated code falls through if the PC moved on by 4, and otherwise re-dispatches
through a switch over all instruction addresses (branches, calls, returns). A PC outside the program
returns to the runner.

Programs:
- SPURS task ELFs (machine 0x17) found in the EBOOT, named by their guest address: the executable
  segments at their ELF load addresses.
- SPURS job binaries ("jobbin2"), named `job:<guest address>:<size>`: position-independent code that
  spu_run_job (spu.c) loads at LS 0x1000 (JOB_BIN).

Output: out/spu_p_<addr>.c per program (SPLIT ones in parts: spu_p_<addr>_<n>.c) and out/spu_progs.c with the table {guest address, function}.

Usage: python -I spu2c.py <EBOOT.elf> <out dir> [elf_va_hex | job:va_hex:size_hex ...]   (default: the
skin/morph tasks and the Wwise audio jobs)"""
import os
import struct
import sys

JOB_BIN = 0x1000
DEFAULT = ['f18580', 'f19e80', 'f1b680', 'f1d880',
           # qTask programs run in place of their PPU versions (SceneModel, OcclusionCull, KartTrackScene, TrackView)
           'f00480', 'f1f180', 'efb380', 'eec980', 'f0d880', 'ef5100', 'edd680', 'f38780', 'f2e400', 'f28180',
           # Wwise jobs seen in the first race (binary address : size in bytes)
           'job:e51a00:490', 'job:e51100:110', 'job:e70500:4c10', 'job:e67c00:88a0', 'job:e54a00:1b10',
           'job:e52d00:910', 'job:e54180:810', 'job:e7b100:f10', 'job:e58a00:1f10', 'job:e66200:1990',
           'job:e5e100:2610', 'job:e7a800:890', 'job:e64a80:1710', 'job:e75180:4590']


def segments(d):
    phoff, = struct.unpack_from('>Q', d, 0x20)
    phnum, = struct.unpack_from('>H', d, 0x38)
    for i in range(phnum):
        t, fl, off, va, pa, fs, ms, al = struct.unpack_from('>IIQQQQQQ', d, phoff + i * 0x38)
        if t == 1:
            yield off, va, fs


def file_offset(d, va):
    for off, sva, fs in segments(d):
        if sva <= va < sva + fs:
            return off + va - sva
    raise ValueError(f'0x{va:x} is not in a loadable segment')


def elf_insns(d, foff):
    e_phoff, = struct.unpack_from('>I', d, foff + 0x1C)
    e_phnum, = struct.unpack_from('>H', d, foff + 0x2C)
    insns = []
    for i in range(e_phnum):
        t, off, va, pa, fsz, msz, fl, al = struct.unpack_from('>8I', d, foff + e_phoff + i * 32)
        if t != 1 or not (fl & 1):
            continue
        for a in range(0, fsz & ~3, 4):
            insns.append((va + a, struct.unpack_from('>I', d, foff + off + a)[0]))
    return insns


RRR_OP4 = {0x8, 0xB, 0xC, 0xD, 0xE, 0xF}
RI18_RT_ONLY = {0x08, 0x09, 0x21}                                    # hbra, hbrr, ila (op7)
REL_BRANCH = {0x40, 0x42, 0x44, 0x46, 0x64, 0x66}                    # brz brnz brhz brhnz br brsl (op9)
ABS_BRANCH = {0x60, 0x62}                                            # bra brasl
ENDS_BLOCK_OP11 = {0x1A8, 0x1A9, 0x1AA, 0x1AB, 0x128, 0x129, 0x12A, 0x12B, 0x000, 0x140}   # bi* (indirect), stop, stopd
MAX_BLOCK = 48
DIRECT = os.environ.get('MNR_SPU_DIRECT', '1') != '0'
CLEAN = os.environ.get('MNR_SPU_CLEAN', '1') != '0'   # skip qf4 on operands an earlier f2w4 in the block produced
FNREGS = os.environ.get('MNR_SPU_FNREGS', '0') == '1'   # experiment: one register file per program instead of per block
LOOPS = os.environ.get('MNR_SPU_LOOPS', '013c1e80')  # programs whose loops keep their registers in one local array: skinning, one
                                                     # loop of 156 instructions, ran 24% faster. The bigger programs gained nothing and
                                                     # took minutes longer to compile. 'all' or '' to compare.
LOOP_MAX = 240                                       # ... up to this many instructions
# Native versions of hot loops (spu_native.h), called at the start of the block at that address: 'whole' functions run instead of
# the program and set the PC, 'part' ones only shorten the work that is left.
NATIVE = {('013c8a80', 0x66e0): ('part', 'SPN_CULL'), ('013c8a80', 0x8578): ('whole', 'SPN_HALVE'),
          ('013c8a80', 0x86d0): ('part', 'SPN_EXPAND'), ('013a9d00', 0xd1b8): ('whole', 'SPN_TRANSFER'),
          ('013a9d00', 0xbd4c): ('part', 'SPN_BIT'),
          ('01396080', 0x4360): ('whole', 'SPN_CURVE'), ('01396080', 0x4bc0): ('part', 'SPN_STEPS'),
          ('013c8a80', 0x4b58): ('part', 'SPN_ROWS'), ('013c1e80', 0x3740): ('part', 'SPN_SKIN')}
# Programs cut into several files, so that more than one core can compile them. Only these two: each is one huge function that compiled
# alone for minutes after everything else was done, and a race hardly uses them (4% and 1.6% of its SPU steps). Cutting all big
# programs cost 6 to 11% of the frame rate: the others are the ones a race runs all the time. 'all' or '' to compare.
SPLIT = os.environ.get('MNR_SPU_SPLIT', '01386600,013d7d00')
PART = int(float(os.environ.get('MNR_SPU_PART', '6')) * 2**20)   # ... into files of about this much C
TASK_BLOCKS = os.environ.get('MNR_SPU_TASK_BLOCKS', '1') != '0'   # task ELFs as blocks too (0: one dispatch per instruction)


def regs(w):
    """Every register an instruction could touch: all of its 7-bit register fields (a superset is always safe)."""
    if w >> 28 in RRR_OP4:
        return {w & 0x7F, (w >> 7) & 0x7F, (w >> 14) & 0x7F, (w >> 21) & 0x7F}
    if w >> 25 in RI18_RT_ONLY:
        return {w & 0x7F}
    return {w & 0x7F, (w >> 7) & 0x7F, (w >> 14) & 0x7F}


def branch_target(pc, w):
    i16 = (w >> 7) & 0xFFFF
    i16 -= (i16 & 0x8000) << 1
    if w >> 23 in REL_BRANCH: return (pc + i16 * 4) & 0x3FFFF
    if w >> 23 in ABS_BRANCH: return (i16 * 4) & 0x3FFFF
    return None


def float_out(w):
    """The register an instruction fills through f2w4 (fa, fs, fm, fma, fms, fnms, frest, frsqest, csflt, cuflt), else None."""
    if w >> 28 in (0xD, 0xE, 0xF): return (w >> 21) & 0x7F
    if w >> 21 in (0x2C4, 0x2C5, 0x2C6, 0x1B8, 0x1B9): return w & 0x7F
    if w >> 22 in (0x1DA, 0x1DB): return w & 0x7F
    return None


def clean_bits(w, clean):
    """spu_exec_r's cl: which of this instruction's operands (ra, rb, rc) are known clean float results."""
    if not CLEAN: return 0
    ra, rb = (w >> 7) & 0x7F, (w >> 14) & 0x7F
    cl = (1 if ra in clean else 0) | (2 if rb in clean else 0)
    if w >> 28 in (0xD, 0xE, 0xF) and (w & 0x7F) in clean: cl |= 4
    return cl


def emit_per_insn(name, insns):
    # One label and spu_exec call per instruction, registers in *s; after each, fall through if the PC moved on
    # by 4, otherwise re-dispatch through the switch.
    lines = ['/* Generated by spu2c.py */', '#include "spu_core.h"', '#pragma clang diagnostic ignored "-Wunused-label"', '',
             f'void {name}(spu_t *s) {{', '  for (;;) {', '    switch (s->pc) {']
    lines += [f'    case 0x{pc:x}: goto L_{pc:x};' for pc, _ in insns]
    lines += ['    default: return;', '    }']
    for k, (pc, w) in enumerate(insns):
        nxt = insns[k + 1][0] if k + 1 < len(insns) else None
        fall = f'if (s->pc != 0x{nxt:x}) continue;' if nxt is not None else 'continue;'
        lines.append(f'L_{pc:x}: if (!spu_exec(s, 0x{w:08x}u, 0x{pc:x})) return; {fall}')
    lines += ['  }', '}', '']
    return '\n'.join(lines)


def find_loops(blocks):
    """Loops to emit as one piece: {index of the first block: index of the last}. A loop is a run of blocks in address order
    whose last one branches back to the first. Inner loops first; an outer loop replaces them when it is small and calls nothing."""
    at = {b[0][0]: i for i, b in enumerate(blocks)}
    found = {}
    for i, b in enumerate(blocks):
        t = branch_target(*b[-1])
        if t in at and at[t] <= i and b[-1][1] >> 23 not in (0x66, 0x62): found[at[t]] = max(found.get(at[t], 0), i)
    out = {}
    for h, t in sorted(found.items(), key=lambda x: x[1] - x[0]):
        size = sum(len(b) for b in blocks[h:t + 1])
        calls = any(b[-1][1] >> 23 in (0x66, 0x62) or b[-1][1] >> 21 in ENDS_BLOCK_OP11 for b in blocks[h:t + 1])
        inside = [x for x in out if h <= x <= t]
        if size > LOOP_MAX or (calls and (inside or t > h)): continue
        if any(x < h <= out[x] or h <= x <= t < out[x] for x in out): continue   # overlaps another one
        for x in inside: del out[x]
        out[h] = t
    return out


def split(blocks, loops):
    """Where to cut a big program into parts, each a function in a file of its own: [(first block, end), ...]. One function of
    20 MB of C compiled on one core for minutes after everything else was done. The cuts are where the fewest branches cross
    (those go through the program's dispatcher), never inside a loop emitted as one piece."""
    size = [sum(260 + 45 * len(regs(w)) for _, w in b) + 60 * len(set().union(*(regs(w) for _, w in b))) * len(b) for b in blocks]   # about its C, in bytes
    total = sum(size); n = round(total / PART)
    if n < 2: return [(0, len(blocks))]
    at = {b[0][0]: i for i, b in enumerate(blocks)}
    cross = [0] * (len(blocks) + 1)   # cross[i]: static branches over the boundary before block i
    for i, b in enumerate(blocks):
        t = at.get(branch_target(*b[-1]))
        if t is not None:
            for k in range(min(i, t) + 1, max(i, t) + 1): cross[k] += 1
    for h, t in loops.items():
        for k in range(h + 1, t + 1): cross[k] = 1 << 30
    acc = [0]
    for x in size: acc.append(acc[-1] + x)
    cuts = [0]
    for k in range(1, n):
        lo, hi = (k - 0.3) * total / n, (k + 0.3) * total / n
        near = [i for i in range(cuts[-1] + 1, len(blocks)) if lo <= acc[i] <= hi and cross[i] < 1 << 30]
        if near: cuts.append(min(near, key=lambda i: (cross[i], abs(acc[i] - k * total / n))))
    return list(zip(cuts, cuts[1:] + [len(blocks)]))


def emit(name, insns):
    """The program's C files: [text, ...], the first with the function `name`."""
    # Straight-line blocks. A block copies the registers its instructions name into a local array, runs them,
    # and writes them back when it leaves, so the compiler keeps them in CPU registers inside the block (see
    # spu_exec_r in spu_core.h). After every instruction the next PC is checked (for all but branches it is a
    # constant and the check folds away), so a branch the block split missed still leaves the block correctly.
    # Blocks start at the program start, at branch targets and after branches; any other PC (an indirect jump
    # into the middle of a block) runs instruction by instruction from local store. A PC outside the program
    # returns to the runner.
    addrs = {pc for pc, _ in insns}
    leaders = {insns[0][0]}; pads = set()
    for k, (pc, w) in enumerate(insns):
        t = branch_target(pc, w)
        if t is not None and t in addrs: leaders.add(t)
        if (t is not None or w >> 21 in ENDS_BLOCK_OP11) and k + 1 < len(insns): leaders.add(insns[k + 1][0])
        # a function starts after the last one's end and its padding (nop, lnop). The game enters the programs at such addresses:
        # with the padding in the same block they fell into the middle of it and ran one instruction at a time from there
        if w >> 21 in (0x001, 0x201) and pc in leaders and k + 1 < len(insns) and k and (insns[k - 1][1] >> 23 in (0x64, 0x60) or insns[k - 1][1] >> 21 in ENDS_BLOCK_OP11 or insns[k - 1][0] in pads):
            pads.add(pc); leaders.add(insns[k + 1][0])
    blocks, cur = [], []
    for k, (pc, w) in enumerate(insns):
        if cur and (pc in leaders or len(cur) >= MAX_BLOCK or pc != cur[-1][0] + 4):
            blocks.append(cur); cur = []
        cur.append((pc, w))
    if cur: blocks.append(cur)
    all_loops = find_loops(blocks) if (LOOPS == 'all' or name[-8:] in LOOPS.split(',')) and DIRECT and not FNREGS else {}
    parts = split(blocks, all_loops) if not FNREGS and (SPLIT == 'all' or name[-8:] in SPLIT.split(',')) else [(0, len(blocks))]
    if len(parts) == 1: return [emit_part(name, blocks, all_loops, insns[0][0], insns[-1][0] + 4, None)]
    # Parts: a part returns 1 when the PC left it (the program goes on in another part, or is over), 0 when the program stops.
    ends = [blocks[a][0][0] for a, _ in parts[1:]] + [insns[-1][0] + 4]
    out = [emit_part(f'{name}_{k}', blocks[a:b], {h - a: t - a for h, t in all_loops.items() if a <= h < b}, blocks[a][0][0], ends[k], k)
           for k, (a, b) in enumerate(parts)]
    pick = ' : '.join([f's->pc < 0x{e:x}u ? {name}_{k}(s)' for k, e in enumerate(ends[:-1])] + [f'{name}_{len(parts) - 1}(s)'])
    out[0] += '\n'.join([f'int {name}_{k}(spu_t *s);' for k in range(1, len(parts))] +
                        [f'void {name}(spu_t *s) {{', f'  while (s->pc >= 0x{insns[0][0]:x}u && s->pc < 0x{ends[-1]:x}u)', f'    if (!({pick})) return;', '}', ''])
    return out


def emit_part(name, blocks, loops, lo, hi, part):
    """One function over these blocks: the whole program (part None) or a part of it."""
    stop, leave = ('return;', 'return;') if part is None else ('return 0;', 'return 1;'); prog = name.split('_')[2]   # (spu_prog_<address>, with _<part> behind it)
    lines = ['/* Generated by spu2c.py */', '#include "spu_core.h"', '#pragma clang diagnostic ignored "-Wunused-label"', '',
             f'{"void" if part is None else "int"} {name}(spu_t *s) {{']
    if FNREGS:   # one register file for the whole program, copied in once and back out at every exit
        lines += ['  q_t rf[128]; memcpy(rf, s->r, sizeof rf);']
        sync_out, sync_in = 'memcpy(s->r, rf, sizeof rf);', 'memcpy(rf, s->r, sizeof rf);'
    else:
        sync_out = sync_in = ''
    lines += ['  uint32_t pcx = 0; (void)pcx;', '  for (;;) {', '    switch (s->pc) {']
    lines += [f'    case 0x{b[0][0]:x}: goto L_{b[0][0]:x};' for b in blocks]
    lines += ['    default:',
              f'      if (s->pc < 0x{lo:x}u || s->pc >= 0x{hi:x}u) {{ {sync_out} {leave} }}',
              f'      if (spu_mid_log) spu_mid_note(0x{prog}u, s->pc);',
              f'      {sync_out} if (!spu_exec(s, rd32(s, s->pc), s->pc)) {stop} {sync_in}',
              '      continue;', '    }']
    heads = {bb[0][0] for bb in blocks}
    natives = {} if FNREGS else {k: v for k, v in NATIVE.items() if k[0] == prog and lo <= k[1] < hi}
    if natives: lines[1] = '#include "spu_native.h"'
    for h, t in loops.items():
        # A loop: its registers are loaded once on the way in (always at its first block) and written back on the way out. Its
        # other blocks are also emitted on their own below, for jumps into the middle.
        body = blocks[h:t + 1]; inner = {bb[0][0] for bb in body}
        used = sorted(set().union(*(regs(w) for bb in body for _, w in bb)))
        load = ' '.join(f'rf[{r}] = s->r[{r}];' for r in used); wb = ' '.join(f's->r[{r}] = rf[{r}];' for r in used)
        lines += [f'L_{body[0][0][0]:x}: {{', f'    q_t rf[128]; uint32_t npc; {load}']
        for k0, b in enumerate(body):
            lines.append(f'I_{b[0][0]:x}:;')
            clean = set()
            for k, (pc, w) in enumerate(b):
                lines.append(f'    if (!spu_exec_r(s, rf, &npc, 0x{w:08x}u, 0x{pc:x}, {clean_bits(w, clean)})) {{ pcx = 0x{pc:x}; goto X_{h}; }}')
                fo = float_out(w); clean -= regs(w)
                if fo is not None: clean.add(fo)
                if k + 1 < len(b): lines.append(f'    if (npc != 0x{pc + 4:x}) goto O_{h};')
            tgt = branch_target(*b[-1])
            for x in dict.fromkeys((tgt, b[-1][0] + 4)):
                if x in inner: lines.append(f'    if (npc == 0x{x:x}) goto I_{x:x};')
                elif x in heads: lines.append(f'    if (npc == 0x{x:x}) {{ {wb} goto L_{x:x}; }}')
            lines.append(f'    goto O_{h};')
        lines += [f'O_{h}: {wb} s->pc = npc; continue;', f'X_{h}: {wb} s->pc = pcx; {stop}', '  }']
    for bi, b in enumerate(blocks):
        if bi in loops: continue
        used = sorted(set().union(*(regs(w) for _, w in b)))
        load = '' if FNREGS else ' '.join(f'rf[{r}] = s->r[{r}];' for r in used)
        wb = '' if FNREGS else ' '.join(f's->r[{r}] = rf[{r}];' for r in used)
        nxt = blocks[bi + 1][0][0] if bi + 1 < len(blocks) else None
        lines.append(f'L_{b[0][0]:x}: {{')
        if (prog, b[0][0]) in natives:
            kind, fn = natives.pop((prog, b[0][0]))
            lines.append(f'    if (SPN_CALL(s, {fn})) continue;' if kind == 'whole' else f'    SPN_CALL(s, {fn});')
        lines.append(f'    {"" if FNREGS else "q_t rf[128]; "}uint32_t npc; {load}')
        clean = set()
        for k, (pc, w) in enumerate(b):
            cl = clean_bits(w, clean)
            lines.append(f'    if (!spu_exec_r(s, rf, &npc, 0x{w:08x}u, 0x{pc:x}, {cl})) {{ {wb}{sync_out} s->pc = 0x{pc:x}; {stop} }}')
            fo = float_out(w)
            clean -= regs(w)   # anything else the instruction may write is no longer known clean (regs: a superset)
            if fo is not None: clean.add(fo)
            if k + 1 < len(b):
                lines.append(f'    if (npc != 0x{pc + 4:x}) {{ {wb} s->pc = npc; continue; }}')
        # leave the block: straight to the next block or the branch's (static) target without the switch
        # (MNR_SPU_DIRECT=0 in the environment at build time gives the old exits through the switch)
        tgt = branch_target(b[-1][0], b[-1][1]) if DIRECT else None
        go = ''
        if tgt is not None and tgt in heads and tgt != nxt:
            go += f'if (npc == 0x{tgt:x}) {{ {wb} goto L_{tgt:x}; }} '
        if nxt is not None:
            go += f'if (npc == 0x{nxt:x}) {{ {wb} goto L_{nxt:x}; }} ' if DIRECT else f'if (npc == 0x{nxt:x}) goto L_{nxt:x}; '
        if DIRECT:
            lines.append(f'    {go}{wb} s->pc = npc; continue;')
        else:
            lines.append(f'    {wb} s->pc = npc; {go}continue;')
        lines.append('  }')
    if natives: raise ValueError(f'{name}: no block starts at ' + ', '.join(hex(a) for _, a in natives))
    lines += ['  }', '}', '']
    return '\n'.join(lines)


def main():
    eboot, outdir = sys.argv[1], sys.argv[2]
    d = open(eboot, 'rb').read()
    table, made = [], set()
    for spec in sys.argv[3:] or DEFAULT:
        if spec.startswith('job:'):
            _, va, size = spec.split(':')
            va, size = int(va, 16), int(size, 16)
            off = file_offset(d, va)
            insns = [(JOB_BIN + a, struct.unpack_from('>I', d, off + a)[0]) for a in range(0, size & ~3, 4)]
        else:
            va = int(spec, 16)
            off = file_offset(d, va)
            if d[off:off + 4] != b'\x7fELF' or struct.unpack_from('>H', d, off + 0x12)[0] != 0x17:
                raise ValueError(f'no SPU ELF at 0x{va:x}')
            insns = elf_insns(d, off)
        name = f'spu_prog_{va:08x}'
        # block code for the SPURS jobs (Wwise's audio renderer: checked against the interpreter with MNR_SPU_VERIFY);
        # the task ELFs keep one dispatch per instruction until they are checked the same way
        texts = emit(name, insns) if spec.startswith('job:') or TASK_BLOCKS else [emit_per_insn(name, insns)]
        for k, src in enumerate(texts):
            base = f'spu_p_{va:08x}' + (f'_{k}' if k else ''); made.add(base)
            path = os.path.join(outdir, base + '.c')
            if not os.path.exists(path) or open(path).read() != src:   # keep the mtime when unchanged
                open(path, 'w').write(src)
        table.append((va, name, insns[0][0], insns[-1][0] + 4))
    for f in os.listdir(outdir):   # parts from an earlier cut: build.py compiles and links whatever is there
        if f.startswith('spu_p_') and f.split('.')[0] not in made: os.remove(os.path.join(outdir, f))
    lines = ['/* Generated by spu2c.py: SPU programs compiled ahead of time (see spu_core.h). */', '#include "spu_core.h"', '']
    lines += [f'void {name}(spu_t *s);' for _, name, _, _ in table]
    lines += ['typedef struct { uint32_t elf; void (*fn)(spu_t *); uint32_t lo, hi; } spu_prog_t;', 'const spu_prog_t spu_progs[] = {']
    lines += [f'  {{0x{va:08x}, {name}, 0x{lo:x}, 0x{hi:x}}},' for va, name, lo, hi in table]
    lines += ['};', f'const int spu_nprogs = {len(table)};', '']
    open(os.path.join(outdir, 'spu_progs.c'), 'w').write('\n'.join(lines))
    print(f'{len(table)} SPU programs compiled: ' + ', '.join(f'0x{va:08x}' for va, *_ in table))


if __name__ == '__main__':
    main()
