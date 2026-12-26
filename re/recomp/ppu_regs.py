"""Whole-program register analysis for ppu2c.py (MNR_PPU_REGS=1).

Every translated function keeps the console's registers in local variables, which the compiler puts in processor registers:
r0, r3-r12, f0-f13, the condition register, the carry and the count register, and those it saves on the stack and hands
back at its end (NV: r14-r31, f14-f31), and the stack pointer. The guest's register file (ctx_t) only gets what
somebody reads: before a call the registers the callee needs, on return those a caller uses, and the stack pointer on every
change. Saving a register for the caller then stores a value nobody reads, and the compiler drops it with its restore.
r2 is a constant, and so are the entries of the table it points at. r13, LR and the vectors stay in the register file.

NV registers go to another function only when it is jumped to (a later piece of the same function, cut where a switch
leads) and have the function's own value then (args in arguments()), and to hooks and system calls (host.c reads some).

What is needed is proved, not assumed: need(g) are the registers g (or what it calls) may read before writing them,
must(g) those it writes on every way out, out(g) those some caller reads after calling it. Hooked functions and those
called through pointers get every register that can hold an argument and are assumed to write nothing. Taken from the
calling convention: such a call returns its result in r3, r4 and f1, arguments are set after the call before (SOFT
below), and the condition register saved whole at a function's start is only of interest for its non-volatile fields.
(Checked on the 1.11 game, 2026-12-26: of 205,000 calls 158 are followed by a read of another register, all of them system
calls, calls that never return, or a few of the memory allocator's own; the proof covers these.)

MNR_PPU_REGS=poison: also fill the register file with rubbish wherever the analysis says nobody reads it (tests)."""
import functools, re, struct

GPR = [0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12]
BIT = {}
for n in GPR: BIT['r', n] = 1 << len(BIT)
for n in range(14): BIT['f', n] = 1 << len(BIT)
for n in range(14, 32): BIT['r', n] = 1 << len(BIT)
for n in range(14, 32): BIT['f', n] = 1 << len(BIT)
BIT['ca'] = 1 << len(BIT)
BIT['ctr'] = 1 << len(BIT)
CR0 = len(BIT)                                             # the condition register's 32 bits, bit 0 first
for n in range(8): BIT['cr', n] = 0xF << (CR0 + 4 * n)
ALL = (1 << (CR0 + 32)) - 1
CRS = sum(BIT['cr', n] for n in range(8))
CRNV = BIT['cr', 2] | BIT['cr', 3] | BIT['cr', 4]
NV = sum(BIT[k, n] for k in 'rf' for n in range(14, 32))            # registers a function hands back as it found them
ARGS = sum(BIT['r', n] for n in GPR) | sum(BIT['f', n] for n in range(1, 14))   # what an unknown callee may read
RET = BIT['r', 3] | BIT['r', 4] | BIT['f', 1] | CRNV                            # what host code calling a function reads
# A set of live registers has two halves: those certainly read, and (shifted up by SOFT) those only read if they hold an
# argument: passed on to a function called through a pointer, or stored on the stack at the start of a function (which
# printf-like functions do with all of them). A call ends the second kind: it leaves nothing but its result.
SOFT = CR0 + 32
LEFT = ~((ALL & ~CRNV & ~RET & ~NV) << SOFT)


def flat(m): return (m | m >> SOFT) & ALL


def names(m):
    return ' '.join(k if isinstance(k, str) else k[0] + str(k[1]) for k, v in BIT.items() if m & v) or '-'


def crmask(m):
    """The register's own 32-bit mask of the condition bits in m."""
    return int(f'{m >> CR0 & 0xFFFFFFFF:032b}'[::-1], 2)


TOK = re.compile(r'\bR\((\d+)\)|\bFU?\((\d+)\)|\bSET_CRBIT\((\d+),|\bCRBIT\((\d+)\)|\b(XER_CA)\b|(--c->ctr)|(c->ctr)\b|\b(?:set_crf_[su]|set_cr_field|fcmp)\(c, (\d),|\bset_cr([01])\(c')
ASSIGN = re.compile(r'^\s*(?:R\((\d+)\)|FU?\((\d+)\)|(XER_CA)|(c->ctr)) = ')
MTCRF = re.compile(r'^\s*c->cr = \(c->cr & ~(0x[0-9a-fA-F]+)u\)')
MCRF = re.compile(r'c->cr >> \(28 - 4 \* (\d)\)')
MFCR = re.compile(r'^\s*R\(\d+\) = c->cr$')
CALL = re.compile(r'\bf_([0-9a-f]{8})\(c\);')


def crbit(i): return 1 << (CR0 + int(i))


def mfcr_fields(s, rest):
    """The condition fields that R(n) = c->cr is for: those of the bits the function then takes out of it, or, saved to
    memory for the function's end, the non-volatile ones."""
    n = int(re.match(r'^\s*R\((\d+)\)', s)[1])
    for _, t in rest:
        if f'R({n})' not in t: continue
        m = re.match(r'^R\((\d+)\) = rotl32d\(R\((\d+)\), (\d+)\) & 0x([0-9A-Fa-f]+)ULL;$', t)
        if m and int(m[1]) == int(m[2]) == n:
            k = int(m[4], 16); return sum(crbit(31 - (p - int(m[3])) % 32) for p in range(32) if k >> p & 1)
        return CRNV if 'st_u' in t and re.search(r'\bst_u\d+\(.*, R\(%d\)\)' % n, t) else CRS
    return CRNV


def usedef(s, mfcr=CRS):
    """(registers read before being written, registers written) by a statement; mfcr: what reading the whole condition
    register is for."""
    use = d = 0
    for part in s.split(';'):
        defs = pos = 0
        if 'c->cr' in part:
            m = MTCRF.match(part)
            if m:
                k = int(m[1], 16)
                defs |= sum(crbit(n) for n in range(32) if k >> (31 - n) & 1)
                pos = m.end()
            elif MCRF.search(part): use |= BIT['cr', int(MCRF.search(part)[1])] & ~d
            elif MFCR.match(part): use |= mfcr & ~d
            else: raise ValueError('condition register in ' + s)
        a = ASSIGN.match(part)
        if a:
            pos = a.end()
            if a[1]: defs |= BIT.get(('r', int(a[1])), 0)
            elif a[2]: defs |= BIT.get(('f', int(a[2])), 0)
            elif a[3]: defs |= BIT['ca']
            else: defs |= BIT['ctr']
        for t in TOK.finditer(part, pos):
            if t[1]: u = BIT.get(('r', int(t[1])), 0)
            elif t[2]: u = BIT.get(('f', int(t[2])), 0)
            elif t[3]: u = 0; defs |= crbit(t[3])
            elif t[4]: u = crbit(t[4])
            elif t[5]: u = BIT['ca'] if part[t.start() - 1] != '&' else 0; defs |= BIT['ca'] ^ u      # &XER_CA: a shift sets it
            elif t[6]: u = BIT['ctr']; defs |= u
            elif t[7]: u = BIT['ctr']
            else: u = 0; defs |= BIT['cr', int(t[8] or t[9])]
            use |= u & ~d
        d |= defs
    return use, d


seen_use = functools.lru_cache(None)(usedef)
LOOP = re.compile(r'^\{ uint32_t ea_ = (.*?); for \(int i_ = (\d+); i_ < 32; i_\+\+, ea_ \+= (\d)\) (.*c->r\[i_\].*) \}$')
SPILL = re.compile(r'^st_u64\(\(uint32_t\)\(R\((\d+)\) \+ (-?\d+)\), R\((\d+)\)\);$')
SPILLF = re.compile(r'^\{ uint32_t ea_ = \(uint32_t\)\(R\((\d+)\) \+ (-?\d+)\); st_u64\(ea_, FU\((\d+)\)\); \}$')
RESTORE = re.compile(r'^(?:R\((?:1[4-9]|2\d|3[01])\) = ld_u64\(\(uint32_t\)\(R\((?:0|1|11|12)\) \+ -\d+\)\);|\{ uint32_t ea_ = \(uint32_t\)\(R\((?:0|1|11|12)\) \+ -\d+\); FU\((?:1[4-9]|2\d|3[01])\) = ld_u64\(ea_\); \})$')   # below the frame that was just taken down
POP = re.compile(r'^R\(1\) = R\(1\) \+ \(int64_t\)\d+;')
TOCW = re.compile(r'^R\(\d+\) = \(uint64_t\)ld_u32\(\(uint32_t\)\(R\(2\) \+ (-?\d+)\)\);$')
TOCF = re.compile(r'^\{ uint32_t ea_ = \(uint32_t\)\(R\(2\) \+ (-?\d+)\); F\((\d+)\) = \(double\)ld_f32\(ea_\); \}$')
NOP = re.compile(r'^R\((\d+)\) = R\((\d+)\) \| 0ULL;$')   # ori r0,r0,0
SHIFT = re.compile(r'^(sraw|srad)\(c, (\d+), (\d+), (.*)\);$')
VREC = re.compile(r'^(v_vcmp\w+)\(c, (.*), 1\);$')
LOCAL = ('set_crf_s(', 'set_crf_u(', 'set_cr_field(', 'fcmp(', 'set_cr0(', 'set_cr1(')


def is_spill(s):
    """A register stored on the stack for the function's end, or an argument where printf-like functions keep them."""
    m = SPILL.match(s); f = not m; m = m or SPILLF.match(s)
    if not m: return False
    b, off, n = int(m[1]), int(m[2]), int(m[3])
    if n >= 14: return b == 1 or (b in (0, 11, 12) and off < 0)
    return not f and 3 <= n <= 10 and (b == 1 and off >= 0 or off == 24 + 8 * n)


TOC = [0, None, False]   # the game's table pointer (r2), a function that reads the game file's words, check them at run time?


def table(s):
    """r2 always points at the same table, which nothing writes to: its entries become constants.
    The register itself is left alone (host.c sets it before the game starts, and native.c reads it)."""
    if re.match(r'^R\(2\) = [^;]*;$', s) or s == 'st_u64((uint32_t)(R(1) + 40), R(2));': return ';'
    m = TOCW.match(s)
    if m:
        v = TOC[1]((TOC[0] + int(m[1])) & 0xFFFFFFFF)
        if v: return s[:s.index('=')] + (f'= TOC_CHECK(0x{TOC[0] + int(m[1]):x}, 0x{v:x});' if TOC[2] else f'= 0x{v:x}ULL;')
    m = TOCF.match(s)
    if m:
        v = TOC[1]((TOC[0] + int(m[1])) & 0xFFFFFFFF)
        if v is not None and v >> 23 & 255 not in (0, 255) or v == 0:
            return f'F({m[2]}) = {struct.unpack(">f", struct.pack(">I", v))[0].hex()};'
    return s if 'R(2) = ' in s else s.replace('R(2)', f'0x{TOC[0]:x}ULL')


def rewrite(s):
    """One statement for a body whose c is the local copy and C the register file."""
    m = NOP.match(s)
    if m and m[1] == m[2]: return ';'
    m = LOOP.match(s)
    if m:
        ea, first, step, act = m[1], int(m[2]), m[3], m[4]
        return '{ uint32_t ea_ = %s; %s }' % (ea, f' ea_ += {step}; '.join(act.replace('c->r[i_]', f'R({i})') for i in range(first, 32)))
    m = SHIFT.match(s)
    if m: return f'{{ unsigned n_ = {m[4]}; R({m[2]}) = {m[1]}_l(R({m[3]}), n_, &XER_CA); }}'
    m = VREC.match(s)
    if m: return f'{m[1]}(C, {m[2]}, 1); set_cr_field(c, 6, C->cr >> 4 & 0xF);'
    s = table(s)
    if re.search(r'\bR\(1\) = ', s): s += ' C->r[1] = R(1);'
    s = re.sub(r'\bc->(lr|v\[|fpscr|vrsave)', r'C->\1', s)
    s = re.sub(r'\b(v_\w+|lwarx|ldarx|stwcx|stdcx)\(c\b', r'\1(C', s)
    for m in re.finditer(r'(\w+\()c\b(?!->)', s):
        if m[1] not in LOCAL: raise ValueError('register file passed in ' + s)
    return s


class FnInfo:
    __slots__ = ('entry', 'blocks', 'succ', 'mod', 'app', 'need', 'must', 'out', 'fall_args', 'labels', 'given', 'gives', 'raw', 'body', 'calls')


FILE_REG = re.compile(r'\b(R|FU?)\((\d+)\)')


def in_file(s):
    """R(13) -> C->r[13]: the registers that stay in the guest's register file."""
    def f(m): return f'C->r[{m[2]}]' if m[1] == 'R' and m[2] in ('2', '13') else m[0]
    return FILE_REG.sub(f, s)


IFWRAP = re.compile(r'^if \((.*)\) \{ (.*) \}$')


def classify(s):
    """(kind, condition or None, text, ...): 'call' tail/not, 'ret', 'goto' target, 'jump', 'plain'."""
    cond, t = None, s
    if s.startswith('if ('):
        m = IFWRAP.match(s)
        if m: cond, t = m[1], m[2]
        else:
            m = re.match(r'^if \((.*)\) (return;|goto L_[0-9a-f]{8};)$', s)
            if not m: raise ValueError('condition form: ' + s)
            cond, t = m[1], m[2]
        if cond == '1': cond = None
    if t == 'return;': return ('ret', cond)
    m = re.match(r'^(GM_BARRIER\(\); )?goto L_([0-9a-f]{8});$', t)
    if m: return ('goto', cond, int(m[2], 16), t)
    if t == 'JUMP_CTR();': return ('jump', cond)
    if re.search(r'\b(f_[0-9a-f]{8}|dispatch|hle_call|hle_syscall|trap_always|unimpl)\(c\b', t):
        tail = t.endswith(' return;')
        if tail: t = t[:-8]
        return ('call', cond, t, tail)
    if s.startswith('if ('): raise ValueError('condition form: ' + s)
    return ('plain', None, s)


SEEN = {}   # statement -> what classify and plain say of it (the same few are most of the game)


def plain(s, mfcr):
    m = is_spill(s); pop = 1 if POP.match(s) else 2 if RESTORE.match(s) else 0; s = rewrite(s); u, d = usedef(s, mfcr)
    return ('plain', None, s, u << SOFT if m else u, d, pop)


class Program:
    def __init__(self, special):
        self.f = {}; self.special = special; self.stat = [0, 0, 0]   # functions, registers saved, reloaded

    def add(self, entry, body, labels, tables, fall):
        """body: [(address, statement)]; labels: branch targets; tables: {address of a bctr: the entries it can go to};
        fall: the function control falls into at the end, or None."""
        blocks = []; at = {}; cur = None
        for n, (a, s) in enumerate(body):
            k = SEEN.get(s)
            if not k:
                k = classify(s)
                if k[0] == 'plain': k = plain(s, mfcr_fields(s, body[n + 1:n + 400]) if ' = c->cr;' in s else CRS)
                if ' = c->cr;' not in s: SEEN[s] = k
            if cur is None or a in labels:
                cur = (a, []); at[a] = len(blocks); blocks.append(cur)
            cur[1].append((a, k if k[0] != 'jump' else ('jump', k[1], tables.get(a) or [-1])))
            if k[0] in ('ret', 'goto', 'jump') or (k[0] == 'call' and k[3]): cur = None
        fi = FnInfo(); fi.entry = entry; fi.body = blocks; fi.labels = labels; n = len(blocks)
        nxt = lambda i: [i + 1] if i + 1 < n else ['end']
        fi.succ = []
        for i, b in enumerate(blocks):
            k = b[1][-1][1]; sc = []
            if k[0] == 'goto': sc.append(at[k[2]])
            if k[1] is not None or k[0] == 'plain' or (k[0] == 'call' and not k[3]): sc += nxt(i)
            fi.succ.append(sc)
        fi.calls = fall
        # compressed items for the analysis: ('s', use, def) and ('c', target or 0, tail, cond)
        fi.blocks = []; fi.mod = fi.app = 0
        for b in blocks:
            it = []; u = d = 0
            for a, k in b[1]:
                cu, cd = (k[3], k[4]) if k[0] == 'plain' else seen_use(k[1]) if k[1] is not None else (0, 0)
                fi.app |= flat(cu) | cd; fi.mod |= cd
                u |= cu & ~(d | d << SOFT); d |= cd
                if k[0] == 'plain' and k[5]: it += [('s', u, d), ('p', NV if k[5] == 1 else cd)]; u = d = 0
                if k[0] == 'call' or k[0] == 'ret' or k[0] == 'jump':
                    if u or d: it.append(('s', u, d)); u = d = 0
                    if k[0] == 'ret': it.append(('r', k[1] is not None))
                    elif k[0] == 'jump':
                        it.append(('s', BIT['ctr'], 0)); fi.app |= BIT['ctr']
                        for x, t in enumerate(k[2]): it.append(('c', t, True, k[1] is not None or x + 1 < len(k[2]), ARGS))
                    else:
                        cu, cd = seen_use(k[2]); it.append(('s', cu, 0)); fi.app |= cu      # (the address in CTR; setjmp's buffer in r3)
                        if cd: raise ValueError('a call that writes registers: ' + k[2])
                        m = CALL.search(k[2]); t = int(m[1], 16) if m else -2 if 'hle_syscall(' in k[2] or 'trap_always(' in k[2] else -1
                        # neither comes back: data after a function read as code, and its branches to where no code is
                        if 'unimpl(' in k[2] or (not m and re.search(r'dispatch\(c, 0x', k[2])): it.append(('x',)); continue
                        it.append(('c', t, k[3], k[1] is not None, ARGS))
            if u or d: it.append(('s', u, d))
            fi.blocks.append(it)
        fi.need = 0; fi.must = ALL; fi.out = 0; fi.fall_args = ARGS; fi.given = fi.gives = 0; fi.raw = 0
        self.f[entry] = fi

    def callee(self, t):
        """What a call needs (in two halves) and surely writes."""
        if t not in self.f: return ARGS << SOFT, 0
        g = self.f[t]
        return (g.need | (ARGS | NV) << SOFT, 0) if t in self.special else (g.need, g.must)

    def solve_must(self):
        work = set(self.f); callers = {}
        for e, fi in self.f.items():
            for b in fi.blocks:
                for it in b:
                    if it[0] == 'c' and it[1] >= 0: callers.setdefault(it[1], set()).add(e)
            if fi.calls: callers.setdefault(fi.calls, set()).add(e)
        self.callers = callers
        while work:
            e = work.pop(); fi = self.f[e]; n = len(fi.blocks)
            if not n: fi.must = 0; continue
            inn = [ALL] * n; inn[0] = 0; res = ALL; todo = [0]; seen = {0}
            while todo:
                i = todo.pop(); v = inn[i]
                for it in fi.blocks[i]:
                    if it[0] == 's': v |= it[2]
                    elif it[0] == 'r': res &= v
                    elif it[0] == 'x': v = ALL
                    elif it[0] == 'c':
                        m = self.callee(it[1])[1]
                        if it[2]: res &= v | m
                        if not it[3]: v |= m
                for j in fi.succ[i]:
                    if j == 'end': res &= v | (self.callee(fi.calls)[1] if fi.calls else 0); continue
                    w = inn[j] & v
                    if w != inn[j] or j not in seen: inn[j] = w; seen.add(j); todo.append(j)
            if e in self.special: res = 0
            if res != fi.must: fi.must = res; work |= callers.get(e, set()) & self.f.keys()

    def back(self, fi, out, record=None):
        """Live registers at the start of fi when `out` is read after it returns. record(block, item, live after)."""
        n = len(fi.blocks); live = [0] * n; todo = list(range(n)); inq = set(todo); pred = [[] for _ in range(n)]
        for i, sc in enumerate(fi.succ):
            for j in sc:
                if j != 'end': pred[j].append(i)
        def end():
            if fi.calls: ne, mu = self.callee(fi.calls); return ne | (out & ~mu)
            return out
        def flow(i, rec=None):
            v = 0
            for j in fi.succ[i]: v |= end() if j == 'end' else live[j]
            for x in range(len(fi.blocks[i]) - 1, -1, -1):
                it = fi.blocks[i][x]
                if it[0] == 's': v = (v & ~(it[2] | it[2] << SOFT)) | it[1]
                elif it[0] == 'r': v = (v if it[1] else 0) | out
                elif it[0] == 'x': v = 0
                elif it[0] == 'c':
                    ne, mu = self.callee(it[1]); aft = out if it[2] else v if it[1] == -2 else v & LEFT   # (-2: a system call)
                    if not it[2]: ne &= ~(NV | NV << SOFT); mu &= ~NV      # it hands them back
                    if rec: rec(i, x, it, flat(aft))
                    w = ne | (aft & ~(mu | mu << SOFT)); v = (v | w) if it[3] else w
            return v
        while todo:
            i = todo.pop(); inq.discard(i); v = flow(i)
            if v != live[i]:
                live[i] = v
                for p in pred[i]:
                    if p not in inq: inq.add(p); todo.append(p)
        if record:
            for i in range(n): flow(i, record)
            if fi.calls and any('end' in s for s in fi.succ): record(-1, 0, ('c', fi.calls, True, False, fi.fall_args), out)
        return live

    def arguments(self, e, fi):
        """Which registers can hold an argument at each call of fi: those written since the last call, or at the start.
        And which of the NV registers hold a value of this function's (or the one it is a later piece of) and not its
        caller's; a function that is jumped to is told. Taking the stack frame down gives the caller's values back."""
        n = len(fi.blocks); inn = [0] * n; inn[0] = ALL & ~NV | fi.given; todo = [0]; seen = {0}; end = 0; told = []
        def tell(t, v):
            g = self.f.get(t)
            if g and v & NV & ~g.given: g.given |= v & NV; told.append(t)
        fi.gives = 0
        while todo:
            i = todo.pop(); v = inn[i]
            for x, it in enumerate(fi.blocks[i]):
                if it[0] == 's': v |= it[2]
                elif it[0] == 'p': v &= ~it[1]
                elif it[0] == 'r': fi.gives |= v & NV
                elif it[0] == 'c':
                    fi.blocks[i][x] = it[:4] + (v & (ARGS | NV),)
                    if it[2]: tell(it[1], v)
                    elif it[1] != -2: v = (v if it[3] else 0) | v & NV | RET
            for j in fi.succ[i]:
                if j == 'end': end |= v
                elif (inn[j] | v != inn[j] or j not in seen): inn[j] |= v; seen.add(j); todo.append(j)
        fi.fall_args = end & (ARGS | NV)
        if fi.calls: tell(fi.calls, end)
        return told

    def spills(self, fi):
        """The NV registers fi saves itself. One it doesn't save and still reads is its caller's (raw): only setjmp's."""
        m = 0
        for b in fi.blocks:
            for it in b:
                if it[0] == 's': m |= it[1] >> SOFT
        return m & NV

    def solve(self):
        work = {e for e, fi in self.f.items() if fi.blocks}
        while work: e = work.pop(); work.update(t for t in self.arguments(e, self.f[e]) if self.f[t].blocks)
        self.solve_must()
        work = set(self.f)
        while work:
            e = work.pop(); fi = self.f[e]
            if not fi.blocks: continue
            v = self.back(fi, 0)[0]
            fi.raw = v & NV & ~fi.given & ~self.spills(fi)
            if v & ~fi.need: fi.need |= v; work |= self.callers.get(e, set()) & self.f.keys()
        for fi in self.f.values(): fi.out |= RET
        work = set(self.f)
        while work:
            e = work.pop(); fi = self.f[e]
            def rec(i, x, it, aft):
                g = self.f.get(it[1])
                if g and aft & ~NV & ~g.out: g.out |= aft & ~NV; work.add(it[1])
            self.back(fi, fi.out, rec)

    # ---- output
    def copy(self, m, into):
        """Copy the registers in m from the local copy into the register file (into='C') or the other way."""
        a, b = ('C', 'c') if into == 'C' else ('c', 'C'); s = []
        for n in range(32):
            if m & BIT.get(('r', n), 0): s.append(f'{a}->r[{n}] = {b}->r[{n}];')
        for n in range(32):
            if m & BIT['f', n]: s.append(f'{a}->f[{n}] = {b}->f[{n}];')
        k = crmask(m)
        if k == 0xFFFFFFFF: s.append(f'{a}->cr = {b}->cr;')
        elif k: s.append(f'{a}->cr = ({a}->cr & ~0x{k:08x}u) | ({b}->cr & 0x{k:08x}u);')
        if m & BIT['ca']: s.append(f'{a}->ca = {b}->ca;')
        if m & BIT['ctr']: s.append(f'{a}->ctr = {b}->ctr;')
        return ' '.join(s)

    def rubbish(self, m):
        s = [f'C->r[{n}] = 0xDEAD00000BAD0000ull + {n};' for n in range(32) if m & BIT.get(('r', n), 0)]
        s += [f'C->f[{n}].u = 0x7FF4DEAD00000000ull + {n};' for n in range(32) if m & BIT['f', n]]
        k = crmask(m)
        if k: s.append(f'C->cr ^= 0x{k:08x}u;')
        if m & BIT['ca']: s.append('C->ca ^= 1;')
        if m & BIT['ctr']: s.append('C->ctr = 0xDEAD0BAD;')
        return ' '.join(s)

    def emit(self, entry, poison=False):
        """Lines of the body (labels: (address, None)), the registers to load first, and what to save before falling
        into the next function."""
        fi = self.f[entry]; aft = {}
        live = self.back(fi, fi.out, lambda i, x, it, a: aft.__setitem__((i, x), a))
        def before(t, a, args, tail):
            ne, mu = self.callee(t); own = args & NV; bad = 0
            s = (ne & ALL | ne >> SOFT & args | a & ~mu) & ~NV
            if tail: own &= flat(ne)
            elif t != -2 and t not in self.special: bad = self.f[t].raw if t in self.f else 0; own &= bad
            r = self.copy(s & fi.mod | own, 'C'); s |= own | bad
            if poison and t >= 0 and t in self.f and t not in self.special: r += ' ' + self.rubbish(ALL & ~s & ~CRNV)
            return r
        ret = self.copy(fi.out & fi.mod, 'C')
        if poison: ret += ' ' + self.rubbish(ALL & ~fi.out & ~CRNV)
        lines = []; self.stat[0] += 1
        for i, b in enumerate(fi.body):
            lines.append((b[0], None)); items = fi.blocks[i]
            pos = [q for q, it in enumerate(items) if it[0] in 'cx']; pi = 0
            for a, k in b[1]:
                if k[0] == 'plain': lines.append((a, k[2])); continue
                c0, c1 = (f'if ({k[1]}) {{ ', ' }') if k[1] is not None else ('', '')
                if k[0] == 'goto': lines.append((a, c0 + k[3] + c1)); continue
                if k[0] == 'ret': lines.append((a, c0 + ret + ' return;' + c1)); continue
                if k[0] == 'jump':
                    args = [items[q][4] for q in pos[pi:pi + len(k[2])]]; pi += len(k[2]); m = n_ = 0
                    for t in k[2]: ne, mu = self.callee(t); m |= (ne & ALL | ne >> SOFT & args[n_] | fi.out & ~mu) & ~NV | flat(ne) & args[n_] & NV; n_ += 1
                    r = self.copy(m & (fi.mod | NV), 'C') + (' ' + self.rubbish(ALL & ~m & ~CRNV & ~BIT['ctr']) if poison else '')
                    lines.append((a, c0 + r + ' switch ((uint32_t)c->ctr) {' + c1.replace(' }', '')))
                    lines += [(a, f'case 0x{t:x}: f_{t:08x}(C); return;') for t in k[2] if t >= 0]
                    lines.append((a, f'default: dispatch(C, (uint32_t)c->ctr, 0x{a:x}); return; }}' + c1)); continue
                q = pos[pi]; pi += 1; it = items[q]
                if it[0] == 'x': lines.append((a, c0 + k[2].replace('(c,', '(C,') + c1)); continue
                la = aft[i, q]; t = re.sub(r'\bc->lr\b', 'C->lr', k[2]); t = re.sub(r'(\w\()c\b(?!->)', r'\1C', t)
                post = '' if k[3] else (f' if (C->r[1] != c->r[1]) ppu_regs_bad(0x{a:x}, C->r[1], c->r[1]);' if poison else '') + ' ' + self.copy(la & fi.app & ~NV, 'c')
                pre = before(it[1], la, it[4], it[2]); self.stat[1] += pre.count('='); self.stat[2] += post.count('=')
                lines.append((a, c0 + pre + ' ' + t + (' return;' if k[3] else '') + post + c1))
        fall = before(fi.calls, fi.out, fi.fall_args, True) if fi.calls else ret
        load = flat(live[0]) & (fi.app & ~NV | fi.given | fi.raw); first = 'c->so = 0; c->r[1] = C->r[1]; '   # (nothing in the game sets the summary overflow bit)
        lines = [(a, t if t is None or '(2)' not in t and '(13)' not in t else in_file(t)) for a, t in lines]
        if fi.app & CRS & ~load or load & CRS not in (0, CRS): first += 'c->cr = 0; '
        zero = live[0] & NV & ~load      # read on a path that never runs: any value will do, but a value
        first += ''.join(f'c->r[{n}] = 0; ' for n in range(14, 32) if zero & BIT['r', n]) + ''.join(f'c->f[{n}].u = 0; ' for n in range(14, 32) if zero & BIT['f', n])
        if poison and TOC[0]: first = f'if (C->r[2] != 0x{TOC[0]:x}) ppu_regs_bad(0x{entry:x}, C->r[2], 0x{TOC[0]:x}); ' + first
        return lines, first + self.copy(load, 'c'), fall


HELPERS = r'''
/* ---- registers kept in locals (ppu_regs.py): c is the function's own copy, C the guest's register file */
#include <stdio.h>
__attribute__((noinline, unused)) static void ppu_regs_bad(uint32_t a, uint64_t is, uint64_t want) {   /* (the poison build's checks) */
    static unsigned n; if (n++ < 20) printf("[regs] 0x%x: 0x%llx, should be 0x%llx\\n", a, (unsigned long long)is, (unsigned long long)want);
}
#define TOC_CHECK(at, v) ({ uint32_t t_ = ld_u32(at); if (t_ != (v)) ppu_regs_bad(at, t_, v); (uint64_t)(v); })
static inline uint64_t sraw_l(uint64_t s, unsigned n, uint8_t *ca) {
    int32_t v = (int32_t)s;
    if (n & 32) { *ca = v < 0; return (uint64_t)(int64_t)(v >> 31); }
    n &= 31; *ca = v < 0 && n && ((uint32_t)v & ((1u << n) - 1));
    return (uint64_t)(int64_t)(v >> n);
}
static inline uint64_t srad_l(uint64_t s, unsigned n, uint8_t *ca) {
    int64_t v = (int64_t)s;
    if (n & 64) { *ca = v < 0; return (uint64_t)(v >> 63); }
    n &= 63; *ca = v < 0 && n && ((uint64_t)v & ((1ULL << n) - 1));
    return (uint64_t)(v >> n);
}
'''
