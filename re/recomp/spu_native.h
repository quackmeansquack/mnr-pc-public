/* Native versions of the hottest loops of the scenery jobs' SPU programs (spu2c.py NATIVE says where each is called). They
 * give exactly the program's results in local store and guest memory: MNR_SPU_VERIFY=3 compares them with the interpreter.
 * MNR_SPU_NATIVE=0 runs the compiled program everywhere, =2 checks each call against the interpreter from the same state. Registers a function may change freely (r2 to r79) are left alone. */
#ifndef SPU_NATIVE_H
#define SPU_NATIVE_H
#include "plat.h"
#include "spu_core.h"
extern int spu_native_on;   /* spu.c */

/* Transfer of any size (SceneModel 0xd1b8): r3 local store, r4 guest address (64-bit), r5 size, r6 tag, r7 command. Pieces of
 * 16 KB, then whole quadwords, then 8, 4, 2 and 1 bytes. */
static int spn_transfer(spu_t *s) {
    if (!spu_native_on) return 0;
    uint32_t lsa = s->r[3].w[0], n = s->r[5].w[0], tag = s->r[6].w[0], cmd = s->r[7].w[0];
    uint64_t ea = (uint64_t)s->r[4].w[0] << 32 | s->r[4].w[1];
    while (n) {
        uint32_t k = n > 0x3FFF ? 0x4000 : n > 15 ? n & ~15u : n > 7 ? 8 : n > 3 ? 4 : n > 1 ? 2 : 1;
        if (spu_vmode) { wrch(s, 16, lsa); wrch(s, 17, (uint32_t)(ea >> 32)); wrch(s, 18, (uint32_t)ea); wrch(s, 19, k); wrch(s, 20, tag); wrch(s, 21, cmd); }
        else { s->lsa = lsa; s->eah = (uint32_t)(ea >> 32); s->eal = (uint32_t)ea; s->size = k; s->tag = tag; mfc_cmd(s, cmd); }
        lsa += k; ea += k; n -= k;
    }
    s->pc = s->r[0].w[0] & LS_MASK & ~3u;
    return 1;
}

/* A list of 64 (SceneModel 0xbd4c): bit 0 of r82's first half says whether an entry is in use, r83 and r81 step through the
 * entries. The program shifts what it has seen on into r84 and goes on until that is empty as well, 64 steps after the last one
 * in use. Goes straight to the next entry in use, or to the last step. */
static void spn_next_bit(spu_t *s) {
    q_t *a = &s->r[82], *b = &s->r[84]; uint64_t u = (uint64_t)a->w[0] << 32 | a->w[1], v = (uint64_t)b->w[0] << 32 | b->w[1];
    if (!spu_native_on || (u & 1) || !(u | v)) return;
    int k = u ? __builtin_ctzll(u) : 63 - __builtin_clzll(v);
    if (!k) return;
    for (int i = 0; i < 2; i++) {
        q_t *q = i ? b : a; uint64_t h = i ? v : u, l = (uint64_t)q->w[2] << 32 | q->w[3];
        l = l >> k | h << (64 - k); h >>= k;   /* (k is 1 to 63) */
        q->w[0] = (uint32_t)(h >> 32); q->w[1] = (uint32_t)h; q->w[2] = (uint32_t)(l >> 32); q->w[3] = (uint32_t)l;
    }
    for (int i = 0; i < 4; i++) { s->r[83].w[i] += 8 * (uint32_t)k; s->r[81].w[i] += 8 * (uint32_t)k; }
}

/* The next smaller occlusion map (OcclusionCull 0x8578): each value is the largest of 2 x 2. r3 out, r4 in, r5 width, r6 height */
static inline __m128i spn_maxu16(__m128i a, __m128i b) { return _mm_blendv_epi8(b, a, cmpgtu16(a, b)); }
static int spn_halve_map(spu_t *s) {
    uint32_t out = s->r[3].w[0] & LS_MASK, in = s->r[4].w[0] & LS_MASK, w = s->r[5].w[0], h = s->r[6].w[0];
    if (!spu_native_on || (w & 15) || !w || w > 1024 || !h || (h & 1) || h > 1024 || ((out | in) & 15)) return 0;
    uint32_t nin = 2 * w * h, nout = nin / 4;
    if (in + nin > LS_SIZE || out + nout > LS_SIZE || (out < in + nin && in < out + nout)) return 0;
    const __m128i ev = _mm_setr_epi8(1, 0, 5, 4, 9, 8, 13, 12, -1, -1, -1, -1, -1, -1, -1, -1), od = _mm_setr_epi8(3, 2, 7, 6, 11, 10, 15, 14, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m128i sw = _mm_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, -1, -1, -1, -1, -1, -1, -1, -1);
    for (uint32_t y = 0; y < h; y += 2) {
        const uint8_t *a = s->ls + in + 2 * w * y, *b = a + 2 * w; uint8_t *o = s->ls + out + w * y / 2;
        for (uint32_t x = 0; x < w; x += 8) {
            __m128i p = _mm_loadu_si128((const __m128i *)(a + 2 * x)), q = _mm_loadu_si128((const __m128i *)(b + 2 * x));
            __m128i m = spn_maxu16(spn_maxu16(_mm_shuffle_epi8(p, ev), _mm_shuffle_epi8(p, od)), spn_maxu16(_mm_shuffle_epi8(q, ev), _mm_shuffle_epi8(q, od)));
            m = _mm_shuffle_epi8(m, sw); memcpy(o + x, &m, 8);
        }
    }
    s->pc = s->r[0].w[0] & LS_MASK & ~3u;
    return 1;
}

/* The full-size occlusion map from the drawn depth (OcclusionCull 0x86d0): 32 rows of 32 blocks of 64 bytes; the low halves of
 * a block's first four words, four times over. r33 in (r34 its start), r32 out. The last row is left to the program itself,
 * which leaves the registers as they were. */
static void spn_expand_map(spu_t *s) {
    uint32_t in = s->r[33].w[0], out = s->r[32].w[0], end = s->r[34].w[0] + 0xF800;
    if (!spu_native_on || ((in | out) & 15) || end < in || end - in > 0xF800 || ((end - in) & 0x7FF) || end + 0x800 > LS_SIZE) return;
    uint32_t rows = (end - in) / 0x800;
    if (out + rows * 0x400 > LS_SIZE || (out < end && in < out + rows * 0x400)) return;
    const __m128i lo = _mm_setr_epi8(2, 3, 6, 7, 10, 11, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1);
    for (uint32_t r = 0; r < rows; r++, in += 0x800, out += 0x400) {
        uint8_t *o = s->ls + out;
        for (int i = 0; i < 32; i++) { __m128i v = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(s->ls + in + 64 * i)), lo); memcpy(o + 8 * i, &v, 8); }
        memcpy(o + 256, o, 256); memcpy(o + 512, o, 512);
    }
    s->r[33] = splat(in); s->r[32].w[0] = out;
}

/* The box test (OcclusionCull 0x66e0): each entry's box (112 bytes: smallest corner, largest corner, 4 matrix rows) goes through
 * its matrix and the view's, and its 8 corners are tried against the planes. An entry outside one of them is marked and skipped
 * with its children (their number is at +14). Runs over such entries and over the switched-off ones, and leaves every other
 * entry, and always the last one, to the program. */
typedef struct { __m128i a, k; } spn_perm_t;
static inline spn_perm_t spn_perm(const q_t *ctl, const q_t *b) {   /* shufb(x, *b, *ctl & 31) for a fixed b */
    __m128i t70 = _mm_set1_epi8(0x70), c = _mm_xor_si128(_mm_and_si128(QV(ctl), _mm_set1_epi8(31)), _mm_set1_epi8(3));
    spn_perm_t p = {_mm_adds_epu8(c, t70), _mm_shuffle_epi8(QV(b), _mm_adds_epu8(_mm_xor_si128(c, _mm_set1_epi8(0x10)), t70))};
    return p;
}
static inline __m128i spn_perm1(const q_t *ctl) { return _mm_xor_si128(_mm_and_si128(QV(ctl), _mm_set1_epi8(15)), _mm_set1_epi8(3)); }   /* both operands the same */
#define SPN_PERM(x, p) _mm_castsi128_ps(_mm_or_si128(_mm_shuffle_epi8(_mm_castps_si128(x), (p).a), (p).k))
#define SPN_PERM1(x, m) _mm_castsi128_ps(_mm_shuffle_epi8(_mm_castps_si128(x), m))
#define SPN_LANE(v, i) _mm_shuffle_ps(v, v, (i) * 0x55)
static void spn_cull_boxes(spu_t *s) {
    if (!spu_native_on) return;
    const q_t *r = s->r; uint32_t sp = r[1].w[0];
    if (r[102].w[0] != sp + 576 || r[103].w[0] != sp + 560 || (sp & 15) || !rd32(s, sp + 0x16B40)) return;
    for (int i = 0; i < 4; i++) if (r[85].w[i] != 0x80000000u || r[88].w[i] != 0x40000000u) return;
    if (r[83].w[0] != 0x00010203u) return;
    uint32_t item = r[82].w[0], aux = r[84].w[0], idx = r[86].w[0]; const uint32_t n = r[93].w[0], off = r[108].w[0];
    if (item & 15) return;
    const int own = (r[92].w[0] & 255) == 0, nomark = (r[111].w[0] & (0u - r[100].w[0])) == 0;   /* where an entry's mark goes */
    const q_t c10 = ldq(s, sp + 0x16B10), cF0 = ldq(s, sp + 0x16AF0), c00 = ldq(s, sp + 0x16B00);
    const spn_perm_t w1 = spn_perm(&c10, &r[104]);
    const spn_perm_t A0 = spn_perm(&r[114], &r[91]), A1 = spn_perm(&r[115], &r[91]), A2 = spn_perm(&r[117], &r[91]), A3 = spn_perm(&r[116], &r[91]),
                     A4 = spn_perm(&r[119], &r[91]), A5 = spn_perm(&r[118], &r[91]), A6 = spn_perm(&r[120], &r[91]), A7 = spn_perm(&r[121], &r[91]);
    const __m128i S0 = spn_perm1(&r[122]), S1 = spn_perm1(&r[123]), S2 = spn_perm1(&r[125]), S3 = spn_perm1(&r[124]),
                  S4 = spn_perm1(&r[127]), S5 = spn_perm1(&r[126]), S6 = spn_perm1(&cF0), S7 = spn_perm1(&c00);
    const __m128 P0 = _mm_castsi128_ps(QV(&r[98])), P1 = _mm_castsi128_ps(QV(&r[97])), P2 = _mm_castsi128_ps(QV(&r[96])), P3 = _mm_castsi128_ps(QV(&r[95]));
    const __m128i mask = QV(&r[110]), exp = _mm_set1_epi32(0x7F800000), top = _mm_set1_epi32((int)0x80000000u), second = _mm_set1_epi32(0x40000000);
    const __m128i swap = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    for (int i = 0; i < 4; i++) if ((r[91].w[i] & 0x7F800000u) == 0x7F800000u) return;
    for (;;) {
        if (item + 112 > LS_SIZE) break;
        const uint8_t *p = s->ls + item;
        uint32_t kids = (uint32_t)p[14] << 8 | p[15], flags = (uint32_t)p[30] << 8 | p[31], next = idx + kids + 1, mark = 1;
        if (next >= n || next <= idx) break;   /* the last one */
        if (!(flags & off)) {
#define ROW(at) _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(p + (at))), swap))
#define THROUGH(v) _mm_add_ps(_mm_mul_ps(SPN_LANE(v, 3), P3), _mm_add_ps(_mm_mul_ps(SPN_LANE(v, 2), P2), _mm_add_ps(_mm_mul_ps(SPN_LANE(v, 1), P1), _mm_mul_ps(SPN_LANE(v, 0), P0))))
            __m128 m0 = ROW(32), m1 = ROW(48), m2 = ROW(64), m3 = ROW(80), lo = ROW(0), hi = ROW(16);
            m0 = THROUGH(m0); m1 = THROUGH(m1); m2 = THROUGH(m2); m3 = THROUGH(m3);
            lo = SPN_PERM(lo, w1); hi = SPN_PERM(hi, w1);
            __m128 ext = _mm_sub_ps(hi, lo);
            __m128 dx = _mm_mul_ps(SPN_LANE(ext, 0), m0), dy = _mm_mul_ps(SPN_LANE(ext, 1), m1), dz = _mm_mul_ps(SPN_LANE(ext, 2), m2);
            __m128 c0 = _mm_add_ps(_mm_mul_ps(SPN_LANE(lo, 3), m3), _mm_add_ps(_mm_mul_ps(SPN_LANE(lo, 2), m2), _mm_add_ps(_mm_mul_ps(SPN_LANE(lo, 1), m1), _mm_mul_ps(SPN_LANE(lo, 0), m0))));
            __m128 c1 = _mm_add_ps(c0, dx), c2 = _mm_add_ps(c0, _mm_add_ps(dx, dy)), c3 = _mm_add_ps(c0, dy);
            __m128 c4 = _mm_add_ps(c0, dz), c5 = _mm_add_ps(c1, dz), c6 = _mm_add_ps(c2, dz), c7 = _mm_add_ps(c3, dz);
            __m128i big = _mm_setzero_si128(), all = mask, any = _mm_setzero_si128();
#define CORNER(c, A, S) { __m128 a_ = SPN_PERM(c, A), s_ = SPN_PERM1(c, S); \
                big = _mm_max_epi32(big, _mm_and_si128(_mm_castps_si128(c), exp)); \
                __m128i o_ = _mm_or_si128(_mm_and_si128(_mm_castps_si128(_mm_cmpgt_ps(s_, a_)), top), \
                                          _mm_and_si128(_mm_castps_si128(_mm_cmpgt_ps(_mm_castsi128_ps(_mm_xor_si128(_mm_castps_si128(a_), top)), s_)), second)); \
                all = _mm_and_si128(all, o_); any = _mm_or_si128(any, o_); }
            CORNER(c0, A0, S0) CORNER(c1, A1, S1) CORNER(c2, A2, S2) CORNER(c3, A3, S3) CORNER(c4, A4, S4) CORNER(c5, A5, S5) CORNER(c6, A6, S6) CORNER(c7, A7, S7)
            if (_mm_testz_si128(all, all) || _mm_movemask_epi8(_mm_cmpeq_epi32(big, exp))) break;   /* not outside, or past the SPU's number range */
            uint32_t w[4]; any = _mm_and_si128(any, mask); memcpy(w, &any, 16);
            wr32(s, sp + 576, 2); wr32(s, sp + 560, w[2] | w[3]); mark = 2;
        }
        s->ls[(own ? nomark ? 0 : aux + r[94].w[0] : sp + 32 + 512) & LS_MASK] = (uint8_t)mark;
        item += 112 * (kids + 1); aux += 64 * (kids + 1); idx = next;
    }
    s->r[82].w[0] = item; s->r[84].w[0] = aux; s->r[86].w[0] = idx;
}

/* The entry points. With MNR_SPU_NATIVE=2 the interpreter first runs the same piece on a copy: up to the return for a whole
 * function, else until it is back at this address with the native version's loop counter. Then local store must be the same,
 * and the registers that count. */
enum { SPN_TRANSFER, SPN_HALVE, SPN_EXPAND, SPN_CULL, SPN_BIT };
static int spn_run(spu_t *s, int k) {
    switch (k) {
    case SPN_TRANSFER: return spn_transfer(s);
    case SPN_HALVE: return spn_halve_map(s);
    case SPN_EXPAND: spn_expand_map(s); return 0;
    case SPN_CULL: spn_cull_boxes(s); return 0;
    default: spn_next_bit(s); return 0;
    }
}
static __attribute__((noinline)) int spn_check(spu_t *s, int k) {
    static const char *const names[] = {"transfer", "halve map", "expand map", "cull boxes", "next bit"};
    static const uint8_t counter[] = {0, 0, 33, 86, 83};
    static volatile long calls[5], used[5], bad[5], items[5];
    static __thread spu_t *c; if (!c) c = malloc(sizeof *c);
    static __thread spu_t *was; if (!was) was = malloc(sizeof *was);
    memcpy(c, s, sizeof *s); memcpy(was, s, sizeof *s);
    uint32_t pc = s->pc = c->pc = (uint32_t[]){0xD1B8, 0x8578, 0x86D0, 0x66E0, 0xBD4C}[k];
    int whole = spn_run(s, k), r0 = counter[k]; uint64_t n = 0;
    long nc = PLAT_ATOMIC_INC(&calls[k]);
    if (whole || (r0 && s->r[r0].w[0] != c->r[r0].w[0])) {
        PLAT_ATOMIC_INC(&used[k]);
        do {
            if (!whole && c->pc == pc && n) PLAT_ATOMIC_INC(&items[k]);
            if (!step(c)) break;
        } while (++n < 20000000 && !(whole ? c->pc == s->pc : c->pc == pc && c->r[r0].w[0] == s->r[r0].w[0]));
        int diff = memcmp(s->ls, c->ls, LS_SIZE) != 0, reg = -1;
        if (whole) { for (int i = 80; i < 128; i++) if (memcmp(&s->r[i], &c->r[i], 16)) reg = i; if (memcmp(s->r, c->r, 32)) reg = 0; }
        else if (k == SPN_CULL) { if (s->r[82].w[0] != c->r[82].w[0] || s->r[84].w[0] != c->r[84].w[0]) reg = 82; }
        else if (k == SPN_EXPAND) { if (s->r[32].w[0] != c->r[32].w[0]) reg = 32; }
        else for (int i = 81; i < 85; i++) if (memcmp(&s->r[i], &c->r[i], 16)) reg = i;
        if (c->pc != s->pc) reg = 999;
        if (k == SPN_TRANSFER && diff) {   /* another thread may have written there between the two reads: again, up to 5 times */
            static __thread spu_t *d; if (!d) d = malloc(sizeof *d);
            for (int i = 0; i < 5 && diff; i++) {
                memcpy(d, was, sizeof *d); d->pc = pc; spn_transfer(d); memcpy(c, was, sizeof *c); c->pc = pc;
                for (n = 0; n < 20000000 && c->pc != d->pc && step(c); n++) {}
                diff = memcmp(d->ls, c->ls, LS_SIZE) != 0;
            }
            if (!diff) PLAT_ATOMIC_INC(&items[k]);
            else if (bad[k] < 40) {
                int o = 0, m = 0; while (o < LS_SIZE - 4 && d->ls[o] == c->ls[o]) o++;
                for (int i = 0; i < LS_SIZE; i++) m += d->ls[i] != c->ls[i];
                printf("[spu native] transfer cmd 0x%x ls 0x%x ea 0x%x size 0x%x lr 0x%x: %d bytes differ, first at ls 0x%x: %02x%02x%02x%02x, interpreter %02x%02x%02x%02x, before %02x%02x%02x%02x\n", was->r[7].w[0], was->r[3].w[0], was->r[4].w[1], was->r[5].w[0], was->r[0].w[0], m, o,
                       d->ls[o], d->ls[o + 1], d->ls[o + 2], d->ls[o + 3], c->ls[o], c->ls[o + 1], c->ls[o + 2], c->ls[o + 3], was->ls[o], was->ls[o + 1], was->ls[o + 2], was->ls[o + 3]);
            }
        }
        if ((diff || reg >= 0) && PLAT_ATOMIC_INC(&bad[k]) <= 10) printf("[spu native] %s: %s, register %d differ after %llu instructions\n", names[k], diff ? "local store" : "-", reg, (unsigned long long)n);
    }
    if (nc % (k == SPN_HALVE || k == SPN_EXPAND ? 1000 : 50000) == 0) printf("[spu native] %s: %ld calls, %ld did something (%ld steps skipped or transfers repeated), %ld differed\n", names[k], nc, used[k], items[k], bad[k]);
    return whole;
}
#define SPN_CALL(s, k) (__builtin_expect(spu_native_on == 2, 0) ? spn_check(s, k) : spn_run(s, k))
#endif
