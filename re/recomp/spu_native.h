/* Native versions of the hottest loops of the scenery jobs' SPU programs (spu2c.py NATIVE says where each is called). They
 * give exactly the program's results in local store and guest memory: MNR_SPU_VERIFY=3 compares them with the interpreter.
 * MNR_SPU_NATIVE=0 runs the compiled program everywhere, =2 checks each call against the interpreter from the same state
 * (MNR_SPU_NATIVE_ONLY=<bits>: these pieces only, 1 << SPN_...; MNR_SPU_NATIVE_EVERY=<n>: one call in n. All of them take the game to 3 fps). Registers a function may change freely (r2 to r79) are left alone. */
#ifndef SPU_NATIVE_H
#define SPU_NATIVE_H
#include "plat.h"
#include "spu_core.h"
extern int spu_native_on, spu_native_only, spu_native_every;   /* spu.c */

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

/* The nearest point on a curve (TrackViewTask): the track is a list of points with tangents, 24 bytes each, and the program walks
 * along it in small steps, keeping the best three places. Both pieces do x, y and z together, in the program's order of
 * operations and with its limits on the results.
 * spn_curve: the point at t (0x4360: r3 the curve, r4 t, r5 where to). 0: not here (a t outside the curve, a single point). */
static inline __m128 spn_lim(__m128 f) { q_t q; f2w4(&q, f); return _mm_castsi128_ps(QV(&q)); }   /* a result */
static inline __m128 spn_arg(__m128i v) { q_t q; QS(&q, v); return qf4(&q); }                       /* an operand */
#define SPN_ADD(a, b) spn_lim(_mm_add_ps(a, b))
#define SPN_SUB(a, b) spn_lim(_mm_sub_ps(a, b))
#define SPN_MUL(a, b) spn_lim(_mm_mul_ps(a, b))
#define SPN_MA(a, b, c) spn_lim(_mm_add_ps(_mm_mul_ps(a, b), c))
static inline __m128i spn_row(const spu_t *s, uint32_t a) { return _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(s->ls + a)), _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)); }
static inline int spn_curve(const spu_t *s, uint32_t d, __m128 tv, uint32_t keep, __m128i *out) {   /* keep: 16 bytes the points must not be in */
    if ((d & 3) || d > LS_SIZE - 32 || (d < keep + 16 && d + 16 > keep)) return 0;
    if ((int16_t)(rd32(s, d + 4) >> 16) <= 1) return 0;
    const __m128 one = _mm_set1_ps(1.0f); const uint32_t pts = rd32(s, d + 8);
    __m128 n = SPN_SUB(spn_arg(_mm_cvtsi32_si128((int)rd32(s, d))), one);
    if (_mm_comilt_ss(tv, _mm_setzero_ps()) || _mm_comigt_ss(tv, n) || !_mm_comilt_ss(tv, _mm_set_ss(8388608.0f))) return 0;
    const uint32_t i = (uint32_t)_mm_cvttss_si32(tv), at = pts + 24 * i;
    if ((pts & 3) || pts >= LS_SIZE || at > LS_SIZE - 64 || (at < keep + 16 && at + 64 > keep)) return 0;
    __m128 f = _mm_sub_ss(tv, _mm_cvtsi32_ss(_mm_setzero_ps(), (int)i));
    if (_mm_comigt_ss(_mm_castsi128_ps(_mm_cvtsi32_si128(0x3A83126E)), f)) { *out = spn_row(s, at); return 1; }        /* on a point */
    if (_mm_comigt_ss(f, _mm_castsi128_ps(_mm_cvtsi32_si128(0x3F7FBE76)))) { *out = spn_row(s, at + 24); return 1; }
    f = _mm_shuffle_ps(f, f, 0);   /* (0 to 1: nothing below can pass the limits before the points come in) */
    const __m128 m2 = _mm_set1_ps(-2.0f), f2 = _mm_mul_ps(f, f), f3 = _mm_mul_ps(f, f2);
    const __m128 t0 = _mm_add_ps(_mm_mul_ps(f2, m2), _mm_add_ps(f, f3)), t1 = _mm_sub_ps(f3, f2);
    const __m128 p1 = _mm_add_ps(_mm_mul_ps(f3, m2), _mm_mul_ps(f2, _mm_set1_ps(3.0f)));
    const __m128 p0 = _mm_add_ps(_mm_add_ps(f3, f3), _mm_add_ps(_mm_mul_ps(f2, _mm_set1_ps(-3.0f)), one));
    const __m128 a = SPN_MA(p1, spn_arg(spn_row(s, at + 24)), SPN_MUL(t0, spn_arg(spn_row(s, at + 12))));
    const __m128 b = SPN_MA(p0, spn_arg(spn_row(s, at)), SPN_MUL(t1, spn_arg(spn_row(s, at + 36))));
    *out = _mm_castps_si128(SPN_ADD(a, b)); return 1;
}
static inline void spn_put3(spu_t *s, uint32_t a, __m128i v) { uint32_t w[4]; memcpy(w, &v, 16); wr32(s, a, w[0]); wr32(s, a + 4, w[1]); wr32(s, a + 8, w[2]); }
static int spn_curve_at(spu_t *s) {
    uint32_t to = s->r[5].w[0]; __m128i v;
    if (!spu_native_on || (to & 3) || to > LS_SIZE - 16 || !spn_curve(s, s->r[3].w[0], qf4(&s->r[4]), LS_SIZE, &v)) return 0;
    spn_put3(s, to, v); s->pc = s->r[0].w[0] & LS_MASK & ~3u;
    return 1;
}
/* The steps along one stretch (0x4bc0). Leaves a step that ends the stretch or finds a better place to the program. */
static void spn_curve_steps(spu_t *s) {
    if (!spu_native_on) return;
    q_t *r = s->r; const uint32_t sp = r[1].w[0], tgt = r[86].w[0], best = r[82].w[0]; const int nbest = (int)r[80].w[0];
    if ((sp & 15) || sp > LS_SIZE - 1024 || r[93].w[0] != sp + 48 || best != sp + 80 || (r[85].w[0] & 15) || r[85].w[0] < sp + 128 || r[85].w[0] > LS_SIZE - 16) return;
    if (nbest < 0 || nbest > 3 || (tgt & 3) || tgt > LS_SIZE - 32 || (tgt < sp + 128 && tgt + 32 > sp + 48)) return;
    const __m128 zero = _mm_setzero_ps(), one = _mm_set1_ps(1.0f), step = qf4(&r[83]), end = qf4(&r[91]), wt = qf4(&r[92]);
    q_t q0 = ldq(s, tgt), q1 = ldq(s, tgt + 4), q2 = ldq(s, tgt + 8), from = ldq(s, r[85].w[0]);
    q0 = qrot_bytes(q0, (int)(tgt & 15)); q1 = qrot_bytes(q1, (int)((tgt + 4) & 15)); q2 = qrot_bytes(q2, (int)((tgt + 8) & 15)); from = qrot_bytes(from, 8);
    const __m128 tx = qf4(&q0), ty = qf4(&q1), tz = qf4(&q2), start = qf4(&from);
    const __m128 flat = _mm_cmpeq_ps(wt, _mm_castsi128_ps(_mm_set1_epi32((int)0xBF9DF3B6)));   /* no weight on z */
    __m128i count = _mm_setzero_si128(); __m128 place[3], worst = _mm_castsi128_ps(_mm_set1_epi32((int)0xFF7FFFFFu)); int used[3];
    for (int k = 0; k < 3; k++) {
        const __m128 e = spn_arg(spn_row(s, best + 16 * (uint32_t)k)), neg = _mm_cmpgt_ps(zero, e);
        count = _mm_add_epi32(count, _mm_andnot_si128(_mm_castps_si128(neg), _mm_set1_epi32(1)));
        place[k] = e; used[k] = !(_mm_movemask_ps(neg) & 1); worst = _mm_max_ss(worst, _mm_shuffle_ps(e, e, 0x55));
    }
    __m128 at = qf4(&r[84]), near_ = qf4(&r[87]), base = qf4(&r[3]); __m128i where = QV(&r[88]), n80 = QV(&r[80]), v, pos = _mm_setzero_si128(); __m128 t81 = zero;
    const __m128i w3 = _mm_and_si128(spn_row(s, sp + 48), _mm_setr_epi32(0, 0, 0, -1)); int nb = nbest; uint32_t n = 0;
    for (;; n++) {
        const __m128 t = SPN_MA(step, at, base), next = SPN_ADD(at, one);
        if (!_mm_comigt_ss(end, next) || !spn_curve(s, r[90].w[0], t, sp + 48, &v)) break;
        v = _mm_or_si128(_mm_and_si128(v, _mm_setr_epi32(-1, -1, -1, 0)), w3);
        const __m128 p = spn_arg(v), dx = SPN_SUB(p, tx), dy = SPN_SUB(_mm_shuffle_ps(p, p, 0x39), ty), dz = SPN_SUB(_mm_shuffle_ps(p, p, 0x4E), tz);
        const __m128 zz = SPN_MUL(dz, dz), all = SPN_ADD(SPN_MA(dx, dx, SPN_MUL(dy, dy)), zz);
        const __m128 dist = _mm_blendv_ps(SPN_MA(zz, wt, all), all, flat), closer = _mm_cmpgt_ps(near_, dist);
        int by = 0;   /* next to a place it already has */
        for (int k = 0; k < nb && !by; k++) by = used[k] && _mm_comigt_ss(step, _mm_and_ps(SPN_SUB(place[k], t), _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))));
        if (!by) { if (_mm_comigt_ss(worst, dist)) break; n80 = count; nb = _mm_cvtsi128_si32(count); }
        near_ = _mm_blendv_ps(near_, dist, closer); where = _mm_blendv_epi8(where, _mm_castps_si128(t), _mm_castps_si128(closer));
        pos = v; t81 = t; at = next; base = start;
    }
    if (!n) return;
    spn_put3(s, sp + 48, pos);
    QS(&r[81], _mm_castps_si128(t81)); QS(&r[84], _mm_castps_si128(at)); QS(&r[87], _mm_castps_si128(near_)); QS(&r[88], where); QS(&r[80], n80);
    r[3] = from; for (int i = 0; i < 4; i++) r[89].w[i] += n;
}

/* The next rows of four (OcclusionCull 0x4b58): goes past the ones that are not reached yet. r80 and the row's limits (r1 + 80)
 * move on by r84 and r85 with every step, held at the largest and smallest number. */
static inline __m128i spn_adds(__m128i a, __m128i b) {
    const __m128i t = _mm_add_epi32(a, b), over = _mm_srai_epi32(_mm_and_si128(_mm_xor_si128(a, t), _mm_xor_si128(b, t)), 31);
    return _mm_blendv_epi8(t, _mm_xor_si128(_mm_srai_epi32(a, 31), _mm_set1_epi32(0x7FFFFFFF)), over);
}
static void spn_skip_rows(spu_t *s) {
    if (!spu_native_on) return;
    q_t *r = s->r; const uint32_t at = r[1].w[0] + 80, end = r[88].w[0]; uint32_t i = r[82].w[0], n = 0;
    for (int k = 0; k < 4; k++) if (r[9].w[k] != 0x7FFFFFFFu || r[10].w[k] != 0x80000000u) return;
    const __m128i far_ = QV(&r[15]), dx = QV(&r[84]), dy = QV(&r[85]), reach = QV(&r[87]);
    q_t m = ldq(s, at); __m128i x = QV(&r[80]), y = QV(&m);
    while (i + 4 > i && i + 4 < end) {
        const __m128i on = _mm_cmpgt_epi32(far_, _mm_add_epi32(y, reach));
        if (_mm_testz_si128(on, on)) break;
        x = spn_adds(x, dx); y = spn_adds(y, dy); i += 4; n++;
    }
    if (!n) return;
    QS(&m, y); stq(s, at, m); QS(&r[80], x);
    for (int k = 0; k < 4; k++) { r[82].w[k] += 4 * n; r[81].w[k] += 64 * n; }
}

/* Skinning (0x3740): r36 vertices of 16 bytes (a position in shorts, a packed normal and tangent), r35 their bones and weights
 * (8 bytes), r39 the matrices, r34 where to, r32 and r38 the vertex and how many there are. The program holds every result
 * within the largest float. Here that is looked at once a vertex: a number past it stays infinite or not a number in every sum
 * and product that follows, up to the three blended vectors. Such a vertex, and what comes after it, is left to the program. */
typedef struct { __m128i a, b, k; } spn_shuf_t;
static inline spn_shuf_t spn_shuf(const q_t *ctl) {   /* shufb with a fixed control, its constants included */
    const __m128i c = QV(ctl), i = _mm_xor_si128(_mm_and_si128(c, _mm_set1_epi8(15)), _mm_set1_epi8(3)), neg = _mm_cmpgt_epi8(_mm_setzero_si128(), c);
    const __m128i second = _mm_cmpeq_epi8(_mm_and_si128(c, _mm_set1_epi8(16)), _mm_set1_epi8(16)), top = _mm_and_si128(c, _mm_set1_epi8((char)0xE0));
    spn_shuf_t p = {_mm_or_si128(i, _mm_or_si128(neg, second)), _mm_or_si128(i, _mm_or_si128(neg, _mm_xor_si128(second, _mm_set1_epi8(-1)))),
                    _mm_or_si128(_mm_cmpeq_epi8(top, _mm_set1_epi8((char)0xC0)), _mm_and_si128(_mm_cmpeq_epi8(top, _mm_set1_epi8((char)0xE0)), _mm_set1_epi8((char)0x80)))};
    return p;
}
static inline spn_shuf_t spn_shuf_same(const q_t *ctl) { spn_shuf_t p = spn_shuf(ctl); p.a = _mm_min_epu8(p.a, p.b); return p; }   /* both operands the same */
static inline __m128i spn_sh2(__m128i a, __m128i b, const spn_shuf_t *p) { return _mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(a, p->a), _mm_shuffle_epi8(b, p->b)), p->k); }
static inline __m128i spn_sh1(__m128i a, const spn_shuf_t *p) { return _mm_or_si128(_mm_shuffle_epi8(a, p->a), p->k); }
static inline __m128 spn_shf(__m128 a, const spn_shuf_t *p) { return _mm_castsi128_ps(spn_sh1(_mm_castps_si128(a), p)); }
static inline __m128i spn_toint(__m128 f) { q_t q, o; QS(&q, _mm_castps_si128(f)); o = cflts4(&q, 0); return QV(&o); }
static void spn_skin(spu_t *s) {
    if (!spu_native_on) return;
    q_t *r = s->r; uint32_t i = r[32].w[0], out = r[34].w[0], bw = r[35].w[0], in = r[36].w[0]; const uint32_t n = r[38].w[0], first = i;
    if (i >= n || n > 4096 || ((out | in) & 15) || (bw & 7) || (r[39].w[0] & 15)) return;
    const uint32_t left = n - i;
    if (in > LS_SIZE || in + 16 * left > LS_SIZE || out < 0x4700 || out > LS_SIZE || out + 16 * left > LS_SIZE || bw > LS_SIZE || bw + 8 * left + 8 > LS_SIZE) return;
    static const q_t packed[4] = {{{0xFFFFF800u, 0xFFFFF800u, 0xFFFFFC00u, 0}}, {{-3u, -14u, -24u, 0}}, {{0, -11u, -22u, 0}}, {{0x08090A0Bu, 0x08090A0Bu, 0x08090A0Bu, 0x80808080u}}};
    if (memcmp(&r[54], packed, 48) || memcmp(&r[37], &packed[3], 16)) return;   /* normals: x, y and z in 11, 11 and 10 bits */
    int one[4];
    for (int k = 0; k < 4; k++) { const uint32_t sh = r[47].w[k] & 63; one[k] = sh < 32 ? (int)(1u << sh) : 0; if (r[39].w[k] != r[39].w[0]) return; }
    const q_t c0 = ldq(s, 0x44B0), c1 = ldq(s, 0x44C0), c2 = ldq(s, 0x44D0), c3 = ldq(s, 0x46C0), c4 = ldq(s, 0x46B0);
    const spn_shuf_t bone = spn_shuf_same(&c0), weight = spn_shuf_same(&c1), nrm = spn_shuf_same(&r[37]), tan_ = spn_shuf_same(&r[59]), posn = spn_shuf_same(&r[60]),
                     xyz1 = spn_shuf(&r[42]), w0 = spn_shuf_same(&r[51]), w1 = spn_shuf_same(&r[49]), w2 = spn_shuf_same(&r[50]), sx = spn_shuf_same(&r[41]), sy = spn_shuf_same(&r[40]),
                     packp = spn_shuf_same(&r[45]), packn = spn_shuf(&r[44]), packt = spn_shuf(&r[43]);
    const __m128i ups = _mm_setr_epi32(1 << 21, 1 << 10, 1, 0), ones = _mm_loadu_si128((const __m128i *)one);
    const __m128 kw = qf4(&c2), kp = qf4(&c3), kout = qf4(&c4), kn = qf4(&r[53]), kt = qf4(&r[58]), hi = qf4(&r[31]), lo = qf4(&r[33]), kn2 = qf4(&r[52]), kt2 = qf4(&r[46]);
    const __m128i wt = QV(&r[57]), wp = QV(&r[31]), nmask = QV(&r[48]), expo = _mm_set1_epi32(0x7F800000); const uint32_t mats = r[39].w[0];
    for (; i < n; i++, in += 16, bw += 8, out += 16) {
        const __m128i v = spn_row(s, in); __m128i b = spn_row(s, bw & ~15u); if (i & 1) b = _mm_shuffle_epi32(b, 0x4E);
        const __m128i nv = _mm_mullo_epi32(_mm_shuffle_epi32(v, 0xAA), ups), ni = _mm_blend_epi16(_mm_srai_epi32(nv, 21), _mm_srai_epi32(nv, 22), 0x30);
        const __m128 N = _mm_mul_ps(_mm_cvtepi32_ps(ni), kn);
        const __m128 T = spn_arg(spn_sh2(_mm_castps_si128(_mm_mul_ps(_mm_cvtepi32_ps(_mm_sub_epi32(spn_sh1(v, &tan_), _mm_set1_epi32(127))), kt)), wt, &xyz1));
        const __m128 P = spn_arg(spn_sh2(_mm_castps_si128(_mm_mul_ps(_mm_cvtepi32_ps(_mm_srai_epi32(_mm_slli_epi32(spn_sh1(v, &posn), 16), 16)), kp)), wp, &xyz1));
        const __m128 W = _mm_mul_ps(_mm_cvtepi32_ps(spn_sh1(b, &weight)), kw), w[3] = {spn_shf(W, &w0), spn_shf(W, &w1), spn_shf(W, &w2)};
        uint32_t id[4]; const __m128i ids = spn_sh1(b, &bone); memcpy(id, &ids, 16);
        const __m128 N1 = _mm_shuffle_ps(N, N, 0x39), T1 = _mm_shuffle_ps(T, T, 0x39), P1 = _mm_shuffle_ps(P, P, 0x39);
        __m128 bn = _mm_setzero_ps(), bt = bn, bp = bn; int ok = 1;
        for (int k = 0; k < 3; k++) {
            const uint32_t m = (mats + (id[k] << 6)) & LS_MASK; if (m > LS_SIZE - 64) { ok = 0; break; }
            const __m128 r0 = _mm_castsi128_ps(spn_row(s, m)), r1 = _mm_castsi128_ps(spn_row(s, m + 16)), r2 = _mm_castsi128_ps(spn_row(s, m + 32)), r3 = _mm_castsi128_ps(spn_row(s, m + 48));
#define SPN_TURN(d, V, V1) __m128 d = _mm_add_ps(_mm_mul_ps(V1, r1), _mm_mul_ps(V, r0)); d = _mm_add_ps(_mm_mul_ps(V, r2), _mm_shuffle_ps(d, d, 0x4E)); d = _mm_mul_ps(_mm_add_ps(_mm_mul_ps(V1, r3), d), w[k])
            SPN_TURN(n_, N, N1); SPN_TURN(t_, T, T1); SPN_TURN(p_, P, P1);
#undef SPN_TURN
            if (k) { bn = _mm_add_ps(n_, bn); bt = _mm_add_ps(t_, bt); bp = _mm_add_ps(p_, bp); } else { bn = n_; bt = t_; bp = p_; }
        }
        const __m128i bad = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(bn), expo), expo), _mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(bt), expo), expo)),
                                         _mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(bp), expo), expo));
        if (!ok || !_mm_testz_si128(bad, bad)) break;
#define SPN_UNIT(d, V) __m128 d; { const __m128 x_ = spn_shf(V, &sx), y_ = spn_shf(V, &sy), z_ = spn_shf(V, &nrm), l_ = SPN_MA(z_, z_, SPN_MA(y_, y_, SPN_MUL(x_, x_))); \
            d = SPN_MUL(spn_lim(_mm_div_ps(_mm_set1_ps(1.0f), _mm_sqrt_ps(l_))), V); \
            d = _mm_blendv_ps(lo, _mm_blendv_ps(d, hi, _mm_cmpgt_ps(d, hi)), _mm_cmpgt_ps(d, lo)); }
        SPN_UNIT(un, bn) SPN_UNIT(ut, bt)
#undef SPN_UNIT
        __m128i no = _mm_mullo_epi32(_mm_and_si128(nmask, spn_toint(SPN_MUL(un, kn2))), ones);
        no = _mm_or_si128(no, _mm_shuffle_epi32(no, 0x4E)); no = _mm_or_si128(no, _mm_shuffle_epi32(no, 0x39)); no = _mm_and_si128(no, _mm_setr_epi32(-1, 0, 0, 0));
        const __m128i po = spn_sh1(spn_toint(SPN_MUL(bp, kout)), &packp), to = _mm_add_epi32(spn_toint(SPN_MUL(ut, kt2)), _mm_set1_epi32(127));
        q_t o; QS(&o, spn_sh2(to, spn_sh2(no, po, &packn), &packt)); stq(s, out, o);
    }
    const uint32_t did = i - first;
    for (int k = 0; k < 4; k++) { r[32].w[k] += did; r[34].w[k] += 16 * did; r[35].w[k] += 8 * did; r[36].w[k] += 16 * did; }
}

/* The entry points. With MNR_SPU_NATIVE=2 the interpreter first runs the same piece on a copy: up to the return for a whole
 * function, else until it is back at this address with the native version's loop counter. Then local store must be the same,
 * and the registers that count. */
enum { SPN_TRANSFER, SPN_HALVE, SPN_EXPAND, SPN_CULL, SPN_BIT, SPN_CURVE, SPN_STEPS, SPN_ROWS, SPN_SKIN };
static int spn_run(spu_t *s, int k) {
    switch (k) {
    case SPN_TRANSFER: return spn_transfer(s);
    case SPN_HALVE: return spn_halve_map(s);
    case SPN_EXPAND: spn_expand_map(s); return 0;
    case SPN_CULL: spn_cull_boxes(s); return 0;
    case SPN_CURVE: return spn_curve_at(s);
    case SPN_STEPS: spn_curve_steps(s); return 0;
    case SPN_ROWS: spn_skip_rows(s); return 0;
    case SPN_SKIN: spn_skin(s); return 0;
    default: spn_next_bit(s); return 0;
    }
}
static __attribute__((noinline)) int spn_check(spu_t *s, int k) {
    static const char *const names[] = {"transfer", "halve map", "expand map", "cull boxes", "next bit", "curve point", "curve steps", "skip rows", "skinning"};
    static const uint8_t counter[] = {0, 0, 33, 86, 83, 0, 89, 82, 32};
    static volatile long calls[9], used[9], bad[9], items[9];
    static __thread uint32_t turn[9]; if (!(spu_native_only >> k & 1) || turn[k]++ % (uint32_t)spu_native_every) return spn_run(s, k);
    static __thread spu_t *c; if (!c) c = malloc(sizeof *c);
    static __thread spu_t *was; if (!was) was = malloc(sizeof *was);
    memcpy(c, s, sizeof *s); memcpy(was, s, sizeof *s);
    uint32_t pc = s->pc = c->pc = (uint32_t[]){0xD1B8, 0x8578, 0x86D0, 0x66E0, 0xBD4C, 0x4360, 0x4BC0, 0x4B58, 0x3740}[k];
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
        else if (k == SPN_SKIN) { for (int i = 32; i < 128; i++) if ((i > 79 || i == 32 || (i > 33 && i < 37)) && memcmp(&s->r[i], &c->r[i], 16)) reg = i; }
        else if (k == SPN_STEPS || k == SPN_ROWS) { for (int i = 80; i < 128; i++) if (memcmp(&s->r[i], &c->r[i], 16)) reg = i; if ((k == SPN_STEPS && memcmp(&s->r[3], &c->r[3], 16)) || memcmp(s->r, c->r, 32)) reg = 3; }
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
    if (nc % (k == SPN_HALVE || k == SPN_EXPAND || spu_native_every > 1 ? 1000 : 50000) == 0) printf("[spu native] %s: %ld calls, %ld did something (%ld steps skipped or transfers repeated), %ld differed\n", names[k], nc, used[k], items[k], bad[k]);
    return whole;
}
#define SPN_CALL(s, k) (__builtin_expect(spu_native_on == 2, 0) ? spn_check(s, k) : spn_run(s, k))
#endif
