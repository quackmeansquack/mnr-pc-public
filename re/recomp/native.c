/* Native versions of hot game kernels (hooks_v111.txt "native"): the render queue's geometry work, which the PS3 ran
 * on its SPUs and the recompiled PowerPC code ran at a fraction of the speed (half the CPU time of a race).
 * Each must give exactly the original's results: MNR_NATIVE_VERIFY=1 runs both on the same input and reports any
 * difference (the original is kept as f_<entry>_orig). MNR_NATIVE_OFF=1 uses the originals. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "plat.h"
#include "runtime.h"

void f_007c08f8_orig(ctx_t *restrict c);
void f_007c0aa8_orig(ctx_t *restrict c);

static int has_fma, has_avx2;   /* (has_avx2: and FMA) */
#if defined(__x86_64__)
#define NATIVE_AVX2 1
#define AVX2_FN __attribute__((target("avx2,fma")))
#endif
static int native_mode(void) {   /* 0 originals, 1 native, 2 verify */
    static int m = -1;
    if (m < 0) { has_fma = __builtin_cpu_supports("fma") && !getenv("MNR_NATIVE_NOFMA"); }
#ifdef NATIVE_AVX2
    if (m < 0) has_avx2 = has_fma && __builtin_cpu_supports("avx2") && !getenv("MNR_NATIVE_NOAVX2");
#endif
    if (m < 0) m = getenv("MNR_NATIVE_OFF") ? 0 : getenv("MNR_NATIVE_VERIFY") ? 2 : 1;
    return m;
}
static void verify_report(const char *what, long *calls, long *bad, int ok) {
    PLAT_ATOMIC_INC(calls);
    if (!ok && PLAT_ATOMIC_INC(bad) <= 20) printf("[native] %s: MISMATCH (call %ld)\n", what, *calls);
    if (*calls % 20000 == 0) printf("[native] %s: %ld calls checked, %ld mismatched\n", what, *calls, *bad);
}

static inline __m128 ldg(const uint8_t *p) { return _mm_castsi128_ps(vx_bsw(_mm_loadu_si128((const __m128i *)p))); }   /* 4 guest floats */
static inline void stg(uint8_t *p, __m128 v) { _mm_storeu_si128((__m128i *)p, vx_bsw(_mm_castps_si128(v))); }
#define SPLAT(v, i) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(i, i, i, i))

/* 0x7C08F8 (mat r4, points r5, count r6): each 4-float point p (in place, groups of four) becomes r = p.x*m0 +
 * p.y*m1 + p.z*m2 + p.w*m3 (vmaddfp chain), then the lanes the mask at 0xDFF9C0 selects are divided by r.w
 * (vrefp, then a multiply-add with 0), the others keep r */
/* vmaddfp is fused (one rounding); vx_fma emulates it with doubles, the same but in vanishingly rare ties, so the
 * FMA instruction is used where the CPU has it */
static void project_points(uint8_t *pts, uint32_t mat, uint32_t groups) {
    const __m128 m0 = ldg(gp(mat)), m1 = ldg(gp(mat + 16)), m2 = ldg(gp(mat + 32)), m3 = ldg(gp(mat + 48)), zero = _mm_setzero_ps();
    const __m128 mask = ldg(gp(0xDFF9C0u));
    for (uint32_t i = 0; i < groups * 4; i++, pts += 16) {
        __m128 p = ldg(pts);
        __m128 t = vx_fma(SPLAT(p, 0), m0, zero);
        t = vx_fma(SPLAT(p, 1), m1, t);
        t = vx_fma(SPLAT(p, 2), m2, t);
        __m128 r = vx_fma(SPLAT(p, 3), m3, t);
        __m128 inv = _mm_div_ps(_mm_set1_ps(1.0f), r); inv = SPLAT(inv, 3);
        __m128 s = vx_fma(r, inv, zero);
        stg(pts, _mm_or_ps(_mm_andnot_ps(mask, r), _mm_and_ps(s, mask)));
    }
}
__attribute__((target("fma"))) static void project_points_fma(uint8_t *pts, uint32_t mat, uint32_t groups) {
    const __m128 m0 = ldg(gp(mat)), m1 = ldg(gp(mat + 16)), m2 = ldg(gp(mat + 32)), m3 = ldg(gp(mat + 48)), zero = _mm_setzero_ps();
    const __m128 mask = ldg(gp(0xDFF9C0u));
    for (uint32_t i = 0; i < groups * 4; i++, pts += 16) {
        __m128 p = ldg(pts);
        __m128 t = _mm_fmadd_ps(SPLAT(p, 0), m0, zero);
        t = _mm_fmadd_ps(SPLAT(p, 1), m1, t);
        t = _mm_fmadd_ps(SPLAT(p, 2), m2, t);
        __m128 r = _mm_fmadd_ps(SPLAT(p, 3), m3, t);
        __m128 inv = _mm_div_ps(_mm_set1_ps(1.0f), r); inv = SPLAT(inv, 3);
        __m128 s = _mm_fmadd_ps(r, inv, zero);
        stg(pts, _mm_or_ps(_mm_andnot_ps(mask, r), _mm_and_ps(s, mask)));
    }
}
#ifdef NATIVE_AVX2
/* two points a step, and one division for the four w of a group (the same results: the same operations per lane) */
AVX2_FN static inline __m256i bsw256(__m256i v) { return _mm256_shuffle_epi8(v, _mm256_broadcastsi128_si256(_mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12))); }
AVX2_FN static inline __m256 bcast_ps(__m128 v) { return _mm256_insertf128_ps(_mm256_castps128_ps256(v), v, 1); }
#define SPLAT2(v, i) _mm256_shuffle_ps((v), (v), _MM_SHUFFLE(i, i, i, i))
AVX2_FN static void project_points_avx2(uint8_t *pts, uint32_t mat, uint32_t groups) {
    const __m256 m0 = bcast_ps(ldg(gp(mat))), m1 = bcast_ps(ldg(gp(mat + 16))), m2 = bcast_ps(ldg(gp(mat + 32))),
                 m3 = bcast_ps(ldg(gp(mat + 48))), mask = bcast_ps(ldg(gp(0xDFF9C0u))), zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f);
    for (uint32_t i = 0; i < groups; i++, pts += 64) {
        __m256 r[2];
        for (int k = 0; k < 2; k++) {
            __m256 p = _mm256_castsi256_ps(bsw256(_mm256_loadu_si256((const __m256i *)(pts + 32 * k))));
            __m256 t = _mm256_fmadd_ps(SPLAT2(p, 0), m0, zero);
            t = _mm256_fmadd_ps(SPLAT2(p, 1), m1, t);
            t = _mm256_fmadd_ps(SPLAT2(p, 2), m2, t);
            r[k] = _mm256_fmadd_ps(SPLAT2(p, 3), m3, t);
        }
        __m256 inv = _mm256_div_ps(one, _mm256_shuffle_ps(r[0], r[1], 0xFF));   /* w0 w0 w2 w2 | w1 w1 w3 w3 */
        for (int k = 0; k < 2; k++) {
            __m256 s = _mm256_fmadd_ps(r[k], k ? SPLAT2(inv, 2) : SPLAT2(inv, 0), zero);
            s = _mm256_or_ps(_mm256_andnot_ps(mask, r[k]), _mm256_and_ps(s, mask));
            _mm256_storeu_si256((__m256i *)(pts + 32 * k), bsw256(_mm256_castps_si256(s)));
        }
    }
}
#endif
static void project_points_any(uint8_t *pts, uint32_t mat, uint32_t groups) {
#ifdef NATIVE_AVX2
    if (has_avx2) { project_points_avx2(pts, mat, groups); return; }
#endif
    if (has_fma) project_points_fma(pts, mat, groups); else project_points(pts, mat, groups);
}
void native_project_points(ctx_t *c) {
    int m = native_mode();
    if (m == 0) { f_007c08f8_orig(c); return; }
    uint32_t mat = (uint32_t)c->r[4], pts = (uint32_t)c->r[5] & ~15u, groups = ((uint32_t)c->r[6] + 3) >> 2;
    if (m == 1) { if (groups) project_points_any(gp(pts), mat, groups); return; }
    static long calls, bad;
    uint8_t *mine = malloc((size_t)groups * 64 + 1);
    memcpy(mine, gp(pts), (size_t)groups * 64);
    if (groups) project_points_any(mine, mat, groups);
    f_007c08f8_orig(c);
    verify_report("project points 0x7C08F8", &calls, &bad, !memcmp(mine, gp(pts), (size_t)groups * 64));
    free(mine);
}

/* 0x7C0AA8 (flags r4, triangles r5, out r6, in r7, vertices r8) -> r3 kept: for each triangle (three u16 vertex
 * indices, 16-byte projected vertices) kept if any w <= 0; else dropped when all x > hi, all x < lo, all y > hi,
 * all y < lo, or when its signed area * scale (absolute unless flags & 1) is below the threshold. hi, lo, scale and
 * threshold come from the table at 0x7C0A98. Kept triangles' indices are written to out. */
#ifdef NATIVE_AVX2
/* two triangles a step; the area's last subtraction is fused, as the PS3's fmsubs (the version below rounds it twice) */
AVX2_FN static inline __m256 ldg2(uint32_t a, uint32_t b) { return _mm256_castsi256_ps(bsw256(_mm256_inserti128_si256(_mm256_castsi128_si256(_mm_loadu_si128((const __m128i *)gp(a))), _mm_loadu_si128((const __m128i *)gp(b)), 1))); }
AVX2_FN static uint32_t cull_triangles_avx2(uint32_t flags, uint32_t n, uint8_t *stage, uint32_t in, uint32_t verts) {
    const __m256 scale = _mm256_set1_ps(ld_f32(0x7C0A98u)), thresh = _mm256_set1_ps(ld_f32(0x7C0AA4u)), vhi = _mm256_set1_ps(ld_f32(0x7C0A9Cu)), vlo = _mm256_set1_ps(ld_f32(0x7C0AA0u)), z = _mm256_setzero_ps();
    const __m256 absm = _mm256_castsi256_ps(_mm256_set1_epi32(flags & 1 ? -1 : 0x7FFFFFFF));
    const uint8_t *ip = gp(in);
    uint32_t kept = 0;
    for (uint32_t t = 0; t < n; t += 2, ip += 12) {
        uint16_t raw[6]; int two = t + 1 < n;
        memcpy(raw, ip, 6); memcpy(raw + 3, two ? ip + 6 : ip, 6);   /* (an odd last one: the same triangle twice, one counted) */
        #define VX(k) (verts + (uint32_t)__builtin_bswap16(raw[k]) * 16)
        __m256 A = ldg2(VX(0), VX(3)), B = ldg2(VX(1), VX(4)), D = ldg2(VX(2), VX(5));
        #undef VX
        __m256 hi = _mm256_and_ps(_mm256_and_ps(_mm256_cmp_ps(A, vhi, _CMP_GT_OS), _mm256_cmp_ps(B, vhi, _CMP_GT_OS)), _mm256_cmp_ps(D, vhi, _CMP_GT_OS));
        __m256 lo = _mm256_and_ps(_mm256_and_ps(_mm256_cmp_ps(A, vlo, _CMP_NGE_US), _mm256_cmp_ps(B, vlo, _CMP_NGE_US)), _mm256_cmp_ps(D, vlo, _CMP_NGE_US));
        __m256 bad = _mm256_or_ps(_mm256_or_ps(_mm256_cmp_ps(A, z, _CMP_NGT_US), _mm256_cmp_ps(B, z, _CMP_NGT_US)), _mm256_cmp_ps(D, z, _CMP_NGT_US));
        __m256 e1 = _mm256_sub_ps(B, A), e2 = _mm256_sub_ps(D, A);
        __m256 e2s = _mm256_shuffle_ps(e2, e2, _MM_SHUFFLE(3, 2, 0, 1)), q = _mm256_mul_ps(e1, e2s);   /* lane 1: e1.y * e2.x */
        __m256 ar = _mm256_and_ps(_mm256_mul_ps(_mm256_fmsub_ps(e1, e2s, _mm256_shuffle_ps(q, q, _MM_SHUFFLE(1, 1, 1, 1))), scale), absm);
        int out_ = _mm256_movemask_ps(_mm256_or_ps(hi, lo)), wb = _mm256_movemask_ps(bad), sm = _mm256_movemask_ps(_mm256_cmp_ps(ar, thresh, _CMP_LT_OS));
        int k0 = (wb & 8) || !((out_ & 3) | (sm & 1)), k1 = two & ((wb & 128) || !((out_ & 0x30) | (sm & 16)));
        memcpy(stage + 6 * kept, raw, 6); kept += (uint32_t)k0;
        memcpy(stage + 6 * kept, raw + 3, 6); kept += (uint32_t)k1;
    }
    return kept;
}
#endif
static uint32_t cull_triangles(uint32_t flags, uint32_t n, uint8_t *out, uint32_t in, uint32_t verts) {
    /* each vertex is one vector load; the bound tests are vector compares combined as bit masks (no chain of branches);
     * kept triangles go to a staging buffer first, written unconditionally, then copied out (out gets exactly the
     * kept triangles, as from the original) */
    const double scale = ld_f32(0x7C0A98u), thresh = ld_f32(0x7C0AA4u);
    const float hi = ld_f32(0x7C0A9Cu), lo = ld_f32(0x7C0AA0u);
    const __m128 vhi = _mm_set1_ps(hi), vlo = _mm_set1_ps(lo), z = _mm_setzero_ps();
    static __thread uint8_t *stage; static __thread size_t cap;
    if ((size_t)n * 6 + 16 > cap) { cap = (size_t)n * 6 + 4096; free(stage); stage = malloc(cap); }
#ifdef NATIVE_AVX2
    if (has_avx2) { uint32_t k = cull_triangles_avx2(flags, n, stage, in, verts); memcpy(out, stage, (size_t)k * 6); return k; }
#endif
    const uint8_t *ip = gp(in);
    uint32_t kept = 0;
    for (uint32_t t = 0; t < n; t++, ip += 6) {
        uint16_t raw[3]; memcpy(raw, ip, 6);
        uint32_t i0 = __builtin_bswap16(raw[0]), i1 = __builtin_bswap16(raw[1]), i2 = __builtin_bswap16(raw[2]);
        __m128 A = ldg(gp(verts + i0 * 16)), B = ldg(gp(verts + i1 * 16)), D = ldg(gp(verts + i2 * 16));
        int whi = _mm_movemask_ps(_mm_cmpgt_ps(A, vhi)) & _mm_movemask_ps(_mm_cmpgt_ps(B, vhi)) & _mm_movemask_ps(_mm_cmpgt_ps(D, vhi));
        int wlo = _mm_movemask_ps(_mm_cmpnge_ps(A, vlo)) & _mm_movemask_ps(_mm_cmpnge_ps(B, vlo)) & _mm_movemask_ps(_mm_cmpnge_ps(D, vlo));
        int wbad = (_mm_movemask_ps(_mm_cmpngt_ps(A, z)) | _mm_movemask_ps(_mm_cmpngt_ps(B, z)) | _mm_movemask_ps(_mm_cmpngt_ps(D, z))) & 8;
        float ax = _mm_cvtss_f32(A), ay = _mm_cvtss_f32(_mm_shuffle_ps(A, A, 1));
        float bx = _mm_cvtss_f32(B), by = _mm_cvtss_f32(_mm_shuffle_ps(B, B, 1));
        float dx = _mm_cvtss_f32(D), dy = _mm_cvtss_f32(_mm_shuffle_ps(D, D, 1));
        /* the scalar area exactly as the original's double-precision registers (each result rounded to single) */
        double f3 = ax, f4 = ay, f5 = by, f6 = dx, f7 = bx, f8 = dy;
        f5 = (double)(float)(f5 - f4);
        f6 = (double)(float)(f6 - f3);
        f3 = (double)(float)(f7 - f3);
        f4 = (double)(float)(f8 - f4);
        f5 = (double)(float)(f6 * f5);
        f3 = (double)(float)(f3 * f4 - f5);
        f3 = (double)(float)(f3 * scale);
        if (!(flags & 1)) f3 = fabs(f3);
        /* as the original: kept if any w <= 0; else dropped when all x > hi, all x < lo, all y > hi or all y < lo,
         * or when the area is below the threshold */
        int keep = wbad || (!((whi | wlo) & 3) && !(f3 < thresh));
        memcpy(stage + 6 * kept, raw, 6);
        kept += keep;
    }
    memcpy(out, stage, (size_t)kept * 6);
    return kept;
}
void native_cull_triangles(ctx_t *c) {
    int m = native_mode();
    if (m == 0) { f_007c0aa8_orig(c); return; }
    uint32_t flags = (uint32_t)c->r[4], n = (uint32_t)c->r[5], out = (uint32_t)c->r[6], in = (uint32_t)c->r[7], verts = (uint32_t)c->r[8];
    if (m == 1) { c->r[3] = cull_triangles(flags, n, gp(out), in, verts); return; }
    static long calls, bad;
    uint8_t *mine = malloc((size_t)n * 6 + 1);
    uint32_t k = cull_triangles(flags, n, mine, in, verts);
    f_007c0aa8_orig(c);
    int ok = (uint32_t)c->r[3] == k && !memcmp(mine, gp(out), (size_t)k * 6);
    if (!ok && bad < 5) printf("[native] cull: native kept %u, original %u (of %u)\n", k, (uint32_t)c->r[3], n);
    verify_report("cull triangles 0x7C0AA8", &calls, &bad, ok);
    free(mine);
}

/* 0x7C0F1C (dst r4, src r5, bytes r6, format r7, stride r8): vertex positions to float4, in chunks of at most the
 * word at 0xE000A8 bytes, each of chunk / stride vertices. Format 2: three half floats (and 0x3C00, 1.0) become four
 * floats through the mask/shift/bias vectors at 0xDFF9F0..0xDFFA6F (sign, exponent, mantissa); otherwise three floats
 * are copied with w = 1.0. Each chunk starts at the previous chunk's start + its size; dst runs on. */
void f_007c0f1c_orig(ctx_t *restrict c);
static inline __m128i bsw32(__m128i v) { return _mm_shuffle_epi8(v, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)); }
static inline __m128i ldv(uint32_t a) { return bsw32(_mm_loadu_si128((const __m128i *)gp(a))); }   /* 4 guest words, host order */
#ifdef NATIVE_AVX2
/* convert_verts' loop over vertices the caller may read past, two a step -> how many were done. k: the shift counts and masks */
typedef struct { __m128i m1552, m1536, m1520, c1504, m1488, n1472, n1456, n1440; } cv_k_t;
AVX2_FN static uint32_t convert_verts_avx2(uint8_t *out, const uint8_t *s, uint32_t cnt, uint32_t fmt, const cv_k_t *k) {
    #define BC(x) _mm256_broadcastsi128_si256(x)
    #define PAIR(ld, a, b) _mm256_inserti128_si256(_mm256_castsi128_si256(ld((const __m128i *)(a))), ld((const __m128i *)(b)), 1)
    uint32_t i = 0;
    if (fmt == 2) {
        const __m256i m1552 = BC(k->m1552), m1536 = BC(k->m1536), m1520 = BC(k->m1520), bias = _mm256_add_epi32(BC(k->c1504), _mm256_set1_epi32(-15)), m1488 = BC(k->m1488);
        const __m256i hsh = BC(_mm_setr_epi8(1, 0, -1, -1, 3, 2, -1, -1, 5, 4, -1, -1, -1, -1, -1, -1)), hw = BC(_mm_setr_epi32(0, 0, 0, 15360));
        for (; i + 2 <= cnt; i += 2, s += 12, out += 32) {
            __m256i in = _mm256_or_si256(_mm256_shuffle_epi8(PAIR(_mm_loadl_epi64, s, s + 6), hsh), hw);
            __m256i e = _mm256_and_si256(_mm256_add_epi32(_mm256_srli_epi32(_mm256_and_si256(in, m1536), 10), bias), m1488);
            __m256i w = _mm256_or_si256(_mm256_or_si256(_mm256_sll_epi32(_mm256_and_si256(in, m1552), k->n1456), _mm256_sll_epi32(e, k->n1472)), _mm256_sll_epi32(_mm256_and_si256(in, m1520), k->n1440));
            _mm256_storeu_si256((__m256i *)out, bsw256(w));
        }
    } else {
        const __m256i one = _mm256_set1_epi32(0x3F800000), expo = _mm256_set1_epi32(0x7F800000), mant = _mm256_set1_epi32(0x7FFFFF), qbit = _mm256_set1_epi32(0x400000);
        for (; i + 2 <= cnt; i += 2, s += 24, out += 32) {
            __m256i w = _mm256_blend_epi32(bsw256(PAIR(_mm_loadu_si128, s, s + 12)), one, 0x88);
            __m256i nan = _mm256_andnot_si256(_mm256_cmpeq_epi32(_mm256_and_si256(w, mant), _mm256_setzero_si256()), _mm256_cmpeq_epi32(_mm256_and_si256(w, expo), expo));
            _mm256_storeu_si256((__m256i *)out, bsw256(_mm256_or_si256(w, _mm256_and_si256(nan, qbit))));
        }
    }
    #undef BC
    #undef PAIR
    return i;
}
#endif
static uint32_t convert_verts(uint8_t *out, uint32_t src, uint32_t bytes, uint32_t fmt, uint32_t stride) {   /* -> bytes written */
    /* half path, per lane as the vector code: e = ((h & m1536) >> 10) - 15 + c1504, w = (h & m1552) << s1456 |
     * (e & m1488) << s1472 | (h & m1520) << s1440. The shifts are per lane; when every lane of a shift is the same (the
     * game's table) it is one shift instruction, otherwise a multiply by 1 << s. A vertex is read with one 8- or
     * 16-byte load (all but the last vertex of the call, whose extra bytes might not be mapped) */
    const __m128i m1552 = ldv(0xDFF9F0u), m1536 = ldv(0xDFFA00u), m1520 = ldv(0xDFFA10u), c1504 = ldv(0xDFFA20u), m1488 = ldv(0xDFFA30u);
    const __m128i m31 = _mm_set1_epi32(31), m15 = _mm_set1_epi32(-15);
    __m128i p1472, p1456, p1440, n1472, n1456, n1440; int uniform;
    { uint32_t s1472[4], s1456[4], s1440[4], q[3][4];
      _mm_storeu_si128((__m128i *)s1472, _mm_and_si128(ldv(0xDFFA40u), m31)); _mm_storeu_si128((__m128i *)s1456, _mm_and_si128(ldv(0xDFFA50u), m31));
      _mm_storeu_si128((__m128i *)s1440, _mm_and_si128(ldv(0xDFFA60u), m31));
      for (int i = 0; i < 4; i++) { q[0][i] = 1u << s1472[i]; q[1][i] = 1u << s1456[i]; q[2][i] = 1u << s1440[i]; }
      p1472 = _mm_loadu_si128((__m128i *)q[0]); p1456 = _mm_loadu_si128((__m128i *)q[1]); p1440 = _mm_loadu_si128((__m128i *)q[2]);
      uniform = 1; for (int i = 1; i < 4; i++) uniform &= s1472[i] == s1472[0] && s1456[i] == s1456[0] && s1440[i] == s1440[0];
      n1472 = _mm_cvtsi32_si128((int)s1472[0]); n1456 = _mm_cvtsi32_si128((int)s1456[0]); n1440 = _mm_cvtsi32_si128((int)s1440[0]); }
    const __m128i expo = _mm_set1_epi32(0x7F800000), mant = _mm_set1_epi32(0x7FFFFF), qbit = _mm_set1_epi32(0x400000);
    const __m128i hsh = _mm_setr_epi8(1, 0, -1, -1, 3, 2, -1, -1, 5, 4, -1, -1, -1, -1, -1, -1), hw = _mm_setr_epi32(0, 0, 0, 15360);
    const __m128i one = _mm_setr_epi32(0, 0, 0, 0x3F800000);
    uint32_t chunk_max = ld_u32(0xE000A8u), o = 0;
    int32_t left = (int32_t)bytes;
    while (left != 0) {
        uint32_t n = (int64_t)left - (int64_t)chunk_max < 0 ? (uint32_t)left : chunk_max;
        uint32_t cnt = div_u32(n, stride);
        int last_chunk = (int64_t)left - (int64_t)n == 0;
        const uint8_t *s = gp(src);
        uint32_t k = 0;
#ifdef NATIVE_AVX2
        if (has_avx2 && (fmt != 2 || uniform) && cnt > 2) {   /* (all but the last vertex, see wide below) */
            const cv_k_t kk = {m1552, m1536, m1520, c1504, m1488, n1472, n1456, n1440};
            k = convert_verts_avx2(out + o, s, cnt - (uint32_t)last_chunk, fmt, &kk); o += 16 * k; s += (size_t)k * (fmt == 2 ? 6 : 12);
        }
#endif
        for (; k < cnt; k++, o += 16) {
            __m128i w;
            int wide = !(last_chunk && k + 1 == cnt);   /* not the call's last vertex: reading past it is safe */
            if (fmt == 2) {
                __m128i in;
                if (wide) in = _mm_or_si128(_mm_shuffle_epi8(_mm_loadl_epi64((const __m128i *)s), hsh), hw);
                else { uint16_t h[3]; memcpy(h, s, 6); in = _mm_setr_epi32(__builtin_bswap16(h[0]), __builtin_bswap16(h[1]), __builtin_bswap16(h[2]), 15360); }
                s += 6;
                __m128i e = _mm_add_epi32(_mm_add_epi32(_mm_srli_epi32(_mm_and_si128(in, m1536), 10), m15), c1504);
                if (uniform)
                    w = _mm_or_si128(_mm_or_si128(_mm_sll_epi32(_mm_and_si128(in, m1552), n1456), _mm_sll_epi32(_mm_and_si128(e, m1488), n1472)),
                                     _mm_sll_epi32(_mm_and_si128(in, m1520), n1440));
                else {
                    e = _mm_mullo_epi32(_mm_and_si128(e, m1488), p1472);
                    w = _mm_or_si128(_mm_or_si128(_mm_mullo_epi32(_mm_and_si128(in, m1552), p1456), e), _mm_mullo_epi32(_mm_and_si128(in, m1520), p1440));
                }
            } else {   /* through lfs/stfs: a signalling NaN comes back quiet */
                if (wide) w = _mm_blend_epi16(bsw32(_mm_loadu_si128((const __m128i *)s)), one, 0xC0);
                else { uint32_t f[4]; memcpy(f, s, 12); f[3] = 0x0000803Fu; w = bsw32(_mm_loadu_si128((const __m128i *)f)); }
                s += 12;
                __m128i nan = _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(w, mant), _mm_setzero_si128()), _mm_cmpeq_epi32(_mm_and_si128(w, expo), expo));
                w = _mm_or_si128(w, _mm_and_si128(nan, qbit));
            }
            _mm_storeu_si128((__m128i *)(out + o), bsw32(w));
        }
        left -= (int32_t)n;
        src += n;
    }
    return o;
}
void native_convert_verts(ctx_t *c) {
    int m = native_mode();
    if (m == 0) { f_007c0f1c_orig(c); return; }
    uint32_t dst = (uint32_t)c->r[4] & ~15u, src = (uint32_t)c->r[5], bytes = (uint32_t)c->r[6], fmt = (uint32_t)c->r[7], stride = (uint32_t)c->r[8];
    if (m == 1) { convert_verts(gp(dst), src, bytes, fmt, stride); return; }
    static long calls, bad;
    uint32_t total = 0; { int32_t left = (int32_t)bytes; uint32_t cm = ld_u32(0xE000A8u);
        while (left != 0) { uint32_t n = (int64_t)left - (int64_t)cm < 0 ? (uint32_t)left : cm; total += div_u32(n, stride) * 16; left -= (int32_t)n; } }
    uint8_t *mine = malloc(total + 16);
    convert_verts(mine, src, bytes, fmt, stride);
    f_007c0f1c_orig(c);
    int ok = !memcmp(mine, gp(dst), total);
    if (!ok && bad < 5) printf("[native] convert: fmt %u stride %u bytes %u -> %u output bytes differ\n", fmt, stride, bytes, total);
    verify_report("convert vertices 0x7C0F1C", &calls, &bad, ok);
    free(mine);
}

/* 0x97A290 (f1 x, r4 0 sin / 1 cos) -> f1: the SDK's sinf/cosf, a fifth of the main thread's work in races.
 * x outside the range at toc+9456..9464 is first reduced by another function, and an infinite x sets errno: both
 * (rare) run the original. Otherwise as the original, operation by operation: k = x * 2/pi rounded half away from
 * zero, r = x - k*pi/2 in two parts, then the sine or cosine polynomial by quadrant (k + r4) & 3. */
void f_0097a290_orig(ctx_t *restrict c);
void native_sincos(ctx_t *restrict c) {
    int m = native_mode();
    if (m == 0) { f_0097a290_orig(c); return; }
    uint32_t toc = (uint32_t)c->r[2];
    float xf = (float)c->f[1].d; uint32_t xb; memcpy(&xb, &xf, 4);
    uint32_t q4 = (uint32_t)c->r[4];
    double res;
    if ((xb & 0x7F800000u) == 0x7F800000u) { f_0097a290_orig(c); return; }   /* infinity (errno) or NaN */
    if (!(xb & 0x7FFFFFFFu)) res = q4 ? ld_f32(toc + 9448) : xf;            /* +-0: cos 1, sin x */
    else {
        double x = xf, lo, hi; uint64_t lb = ld_u64(toc + 9456), hb = ld_u64(toc + 9464);
        memcpy(&lo, &lb, 8); memcpy(&hi, &hb, 8);
        if (x < lo || x > hi) { f_0097a290_orig(c); return; }
        double t = (double)(float)(x * (double)ld_f32(toc + 9476)), half = ld_f32(toc + 9480);
        int32_t k = t > (double)ld_f32(toc + 9520) ? cvt_d2i32((double)(float)(t + half), 1) : cvt_d2i32((double)(float)(t - half), 1);
        double kf = (double)(float)(double)(int64_t)k;
        double r = (double)(float)(kf * (double)ld_f32(toc + 9484) + x);
        r = (double)(float)(kf * (double)ld_f32(toc + 9488) + r);
        double thr = ld_f32(ld_u32(toc + 9492));
        uint32_t q = ((uint32_t)k & 3) + q4;
        if (-thr < r && r < thr) res = (q & 1) ? (double)ld_f32(toc + 9448) : r;
        else {
            double r2 = (double)(float)(r * r);
            if (q & 1) {
                double p = (double)(float)(r2 * (double)ld_f32(toc + 9496) + (double)ld_f32(toc + 9500));
                p = (double)(float)(r2 * p - (double)ld_f32(toc + 9504));
                res = (double)(float)(r2 * p + (double)ld_f32(toc + 9448));
            } else {
                double r3 = (double)(float)(r * r2);
                double p = (double)(float)(r2 * (double)ld_f32(toc + 9508) + (double)ld_f32(toc + 9512));
                p = (double)(float)(r2 * p - (double)ld_f32(toc + 9516));
                res = (double)(float)(r3 * p + r);
            }
        }
        if (q & 2) res = -res;
    }
    if (m == 1) { st_f32((uint32_t)c->r[1] + 48, xf); c->f[1].d = res; return; }
    static long calls, bad;
    f_0097a290_orig(c);
    int ok = !memcmp(&res, &c->f[1].d, 8);
    if (!ok && bad < 5) printf("[native] sincos(%a, %u): native %a, original %a\n", (double)xf, q4, res, c->f[1].d);
    verify_report("sinf/cosf 0x97A290", &calls, &bad, ok);
}


/* The studios' "may this creation be remixed" checks (1 = yes): 0x703F88 (Track Studio), 0x7A8218 (Kart Studio),
 * 0x6EF134 (Mod Studio). For a creation by someone else they give the creator's choice, which the game keeps with the
 * creation and the launcher can't change; refused, the studio shows MOD_STUDIO_NO_PERMISSION_TO_REMIX. MNR_ALLOW_REMIX=1
 * (launcher setting): always yes, but only online on a server of our own (net_own_server): on the old community server, or offline,
 * the creators' choices stand, as in the real game. */
void f_00703f88_orig(ctx_t *restrict c);
void f_007a8218_orig(ctx_t *restrict c);
void f_006ef134_orig(ctx_t *restrict c);
int net_own_server(void);
static int allow_remix(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("MNR_ALLOW_REMIX");
        on = e && *e == '1' && !getenv("MNR_REMIX_OFF") && net_own_server();   /* (MNR_REMIX_OFF: tests) */
        if (e && *e == '1') printf("[native] remixing anyone's creations: %s\n", on ? "on (own server)" : "off (community server or offline: the creators' choices)");
    }
    return on;
}
void remix_check_track(ctx_t *restrict c) { if (allow_remix()) c->r[3] = 1; else f_00703f88_orig(c); }
void remix_check_kart(ctx_t *restrict c) { if (allow_remix()) c->r[3] = 1; else f_007a8218_orig(c); }
void remix_check_mod(ctx_t *restrict c) { if (allow_remix()) c->r[3] = 1; else f_006ef134_orig(c); }

/* 0x961058 memcpy(dst r3, src r4, n r5) -> r3 = dst (low 32 bits), and 0x96161c memmove (same arguments): the game's
 * libc copies, about 8% of the qTask workers' time. The originals copy forward or backward by the low address bits and
 * clear destination cache lines first; for ranges that don't overlap every order gives the same bytes. Overlapping
 * memcpy ranges (undefined in C) and huge sizes run the original. MNR_NATIVE_VERIFY=1 runs the original and checks
 * the bytes and the returned r3. */
void f_00961058_orig(ctx_t *restrict c);
void f_0096161c_orig(ctx_t *restrict c);
static void native_copy(ctx_t *restrict c, int move, void (*orig)(ctx_t *restrict), const char *what) {
    int m = native_mode();
    uint32_t d = (uint32_t)c->r[3], s = (uint32_t)c->r[4]; uint64_t n = c->r[5];
    int overlap = n && (uint64_t)d < (uint64_t)s + n && (uint64_t)s < (uint64_t)d + n;
    if (m == 0 || n > 0x10000000u || (overlap && !move)) { orig(c); return; }
    if (m == 1) { if (n) memmove(gp(d), gp(s), n); c->r[3] = d; return; }
    static long calls[2], bad[2];
    uint8_t *want = malloc(n + 1); memmove(want, gp(s), n);
    orig(c);
    int ok = (uint32_t)c->r[3] == d && c->r[3] >> 32 == 0 && !memcmp(gp(d), want, n);
    if (!ok && bad[move] < 5) printf("[native] %s(0x%08x, 0x%08x, %llu): original returned 0x%llx\n", what, d, s, (unsigned long long)n, (unsigned long long)c->r[3]);
    verify_report(what, &calls[move], &bad[move], ok);
    free(want);
}
void native_memcpy(ctx_t *restrict c) { native_copy(c, 0, f_00961058_orig, "memcpy 0x961058"); }
void native_memmove(ctx_t *restrict c) { native_copy(c, 1, f_0096161c_orig, "memmove 0x96161c"); }

/* 0x96BD98 memset(dst r3, value r4 (low byte), n r5) -> r3 unchanged: about 5% of the main thread in races */
void f_0096bd98_orig(ctx_t *restrict c);
void native_memset(ctx_t *restrict c) {
    int m = native_mode();
    uint32_t d = (uint32_t)c->r[3]; uint64_t n = c->r[5]; uint8_t v = (uint8_t)c->r[4];
    if (m == 0 || n > 0x10000000u || (uint64_t)d + n > 0x100000000ull) { f_0096bd98_orig(c); return; }
    if (m == 1) { memset(gp(d), v, n); return; }
    static long calls, bad;
    uint64_t r3 = c->r[3];
    f_0096bd98_orig(c);
    int ok = c->r[3] == r3; uint64_t i = 0;
    for (; ok && i < n; i++) ok = gp(d)[i] == v;
    if (!ok && bad < 8) printf("[native] memset(0x%08x, 0x%02x, %llu): r3 0x%llx -> 0x%llx, byte %llu is 0x%02x (another thread writing there?)\n",
                               d, v, (unsigned long long)n, (unsigned long long)r3, (unsigned long long)c->r[3], (unsigned long long)(i ? i - 1 : 0), i ? gp(d)[i - 1] : 0);
    verify_report("memset 0x96BD98", &calls, &bad, ok);
}
