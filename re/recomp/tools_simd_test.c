/* tools_simd_test.c: checks simd_port.h (the portable SSE used on ARM) against the real SSE intrinsics, on an x86 PC.
 * Every function the runtime uses runs on random inputs mixed with edge cases (NaN, infinities, -0, denormals,
 * shift counts past the element width, top-bit shuffle indices), and the results must match bit for bit.
 *   clang -O1 -msse4.2 -mavx2 -mfma tools_simd_test.c -o simd_test -lm && ./simd_test
 * (the portable code itself doesn't need those flags: they're for the real intrinsics it's compared with) */
#include <immintrin.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define MNR_SIMD_PORT_PREFIX
#include "simd_port.h"

static uint64_t rs = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
static const uint32_t special[] = {0x7FC00000, 0xFFC00000, 0x7F800001, 0x7F800000, 0xFF800000, 0x80000000, 0x00000000,
                                   0x00000001, 0x807FFFFF, 0x3F800000, 0xBF800000, 0x4F000000, 0xCF000000, 0x7F7FFFFF};
static uint32_t word(void) {   /* a float bit pattern or integer word: half random, half edge cases */
    uint32_t r = rnd();
    if ((r & 3) == 0) return special[rnd() % (sizeof special / 4)];
    if ((r & 3) == 1) return rnd() % 40;   /* small numbers: shift counts, indices */
    return rnd();
}
static __m128i vi(void) { uint32_t w[4]; for (int i = 0; i < 4; i++) w[i] = word(); __m128i v; memcpy(&v, w, 16); return v; }
static __m128 vf(void) { __m128i v = vi(); __m128 f; memcpy(&f, &v, 16); return f; }
static __m128d vd(void) {
    double d[2]; for (int i = 0; i < 2; i++) { float f; uint32_t w = word(); memcpy(&f, &w, 4); d[i] = (rnd() & 1) ? (double)f : (double)f * 1e30; }
    __m128d v; memcpy(&v, d, 16); return v;
}
static int fails, checks;
static void cmp(const char *name, const void *a, const void *b, size_t n) {
    checks++;
    if (memcmp(a, b, n)) { if (fails++ < 20) { printf("MISMATCH %s:", name); for (size_t i = 0; i < n; i++) printf(" %02x/%02x", ((const uint8_t *)a)[i], ((const uint8_t *)b)[i]); printf("\n"); } }
}
#define N 20000
#define T_II(f) for (int k = 0; k < N; k++) { __m128i a = vi(), b = vi(), r = f(a, b), p = port##f(a, b); cmp(#f, &r, &p, 16); }
#define T_I3(f) for (int k = 0; k < N; k++) { __m128i a = vi(), b = vi(), m = vi(), r = f(a, b, m), p = port##f(a, b, m); cmp(#f, &r, &p, 16); }
#define T_FF(f) for (int k = 0; k < N; k++) { __m128 a = vf(), b = vf(), r = f(a, b), p = port##f(a, b); cmp(#f, &r, &p, 16); }
#define T_F3(f) for (int k = 0; k < N; k++) { __m128 a = vf(), b = vf(), c = vf(), r = f(a, b, c), p = port##f(a, b, c); cmp(#f, &r, &p, 16); }
#define T_DD(f) for (int k = 0; k < N; k++) { __m128d a = vd(), b = vd(), r = f(a, b), p = port##f(a, b); cmp(#f, &r, &p, 16); }

int main(void) {
    T_II(_mm_and_si128) T_II(_mm_or_si128) T_II(_mm_xor_si128) T_II(_mm_andnot_si128)
    T_II(_mm_add_epi8) T_II(_mm_adds_epu8) T_II(_mm_add_epi16) T_II(_mm_add_epi32) T_II(_mm_sub_epi8) T_II(_mm_sub_epi16) T_II(_mm_sub_epi32)
    T_II(_mm_mullo_epi32) T_II(_mm_min_epi32) T_II(_mm_max_epi32) T_II(_mm_min_epu32)
    T_II(_mm_cmpeq_epi8) T_II(_mm_cmpeq_epi16) T_II(_mm_cmpeq_epi32) T_II(_mm_cmpgt_epi8) T_II(_mm_cmpgt_epi16)
    T_II(_mm_cmpgt_epi32) T_II(_mm_cmplt_epi8)
    T_II(_mm_shuffle_epi8) T_II(_mm_unpacklo_epi32) T_II(_mm_unpackhi_epi32)
    T_II(_mm_sll_epi32) T_II(_mm_sllv_epi32) T_II(_mm_srlv_epi32) T_II(_mm_srav_epi32)
    T_I3(_mm_blendv_epi8)
    T_FF(_mm_and_ps) T_FF(_mm_or_ps) T_FF(_mm_xor_ps) T_FF(_mm_andnot_ps)
    T_FF(_mm_add_ps) T_FF(_mm_sub_ps) T_FF(_mm_mul_ps) T_FF(_mm_div_ps) T_FF(_mm_movehl_ps) T_FF(_mm_movelh_ps)
    T_FF(_mm_cmpeq_ps) T_FF(_mm_cmpgt_ps) T_FF(_mm_cmpge_ps) T_FF(_mm_cmpngt_ps) T_FF(_mm_cmpnge_ps)
    T_FF(_mm_min_ps) T_FF(_mm_max_ps)
    T_F3(_mm_fmadd_ps)
    T_DD(_mm_add_pd) T_DD(_mm_mul_pd)
    for (int k = 0; k < N; k++) {
        __m128i a = vi(), b = vi(); __m128 f = vf(); __m128d d = vd();
        int r1 = _mm_testz_si128(a, b), p1 = port_mm_testz_si128(a, b); cmp("_mm_testz_si128", &r1, &p1, 4);
        __m128i z = _mm_and_si128(a, _mm_set1_epi32(0x0F0F0F0F));   /* (testz is true more often) */
        r1 = _mm_testz_si128(z, _mm_set1_epi32((int)0xF0F0F0F0)); p1 = port_mm_testz_si128(z, _mm_set1_epi32((int)0xF0F0F0F0)); cmp("_mm_testz_si128 (0)", &r1, &p1, 4);
        r1 = _mm_movemask_epi8(a); p1 = port_mm_movemask_epi8(a); cmp("_mm_movemask_epi8", &r1, &p1, 4);
        r1 = _mm_movemask_ps(f); p1 = port_mm_movemask_ps(f); cmp("_mm_movemask_ps", &r1, &p1, 4);
        float s1 = _mm_cvtss_f32(f), s2 = port_mm_cvtss_f32(f); cmp("_mm_cvtss_f32", &s1, &s2, 4);
        __m128d rd = _mm_cvtps_pd(f), pd = port_mm_cvtps_pd(f); cmp("_mm_cvtps_pd", &rd, &pd, 16);
        __m128 rf = _mm_cvtpd_ps(d), pf = port_mm_cvtpd_ps(d); cmp("_mm_cvtpd_ps", &rf, &pf, 16);
        __m128 c1 = _mm_castsi128_ps(a), c2 = port_mm_castsi128_ps(a); cmp("_mm_castsi128_ps", &c1, &c2, 16);
        __m128i c3 = _mm_castps_si128(f), c4 = port_mm_castps_si128(f); cmp("_mm_castps_si128", &c3, &c4, 16);
        int n = (int)(rnd() % 40);
        __m128i r = _mm_slli_epi16(a, n), p = port_mm_slli_epi16(a, n); cmp("_mm_slli_epi16", &r, &p, 16);
        r = _mm_srli_epi16(a, n); p = port_mm_srli_epi16(a, n); cmp("_mm_srli_epi16", &r, &p, 16);
        r = _mm_srai_epi16(a, n); p = port_mm_srai_epi16(a, n); cmp("_mm_srai_epi16", &r, &p, 16);
        r = _mm_cvttps_epi32(f); p = port_mm_cvttps_epi32(f); cmp("_mm_cvttps_epi32", &r, &p, 16);
        rf = _mm_cvtepi32_ps(a); pf = port_mm_cvtepi32_ps(a); cmp("_mm_cvtepi32_ps", &rf, &pf, 16);
        rf = _mm_sqrt_ps(_mm_and_ps(f, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF)))); pf = port_mm_sqrt_ps(_mm_and_ps(f, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF)))); cmp("_mm_sqrt_ps", &rf, &pf, 16);
        r = _mm_srli_epi32(a, n); p = port_mm_srli_epi32(a, n); cmp("_mm_srli_epi32", &r, &p, 16);
        uint32_t w = word(); short h = (short)rnd(); char ch = (char)rnd();
        r = _mm_set1_epi8(ch); p = port_mm_set1_epi8(ch); cmp("_mm_set1_epi8", &r, &p, 16);
        r = _mm_set1_epi16(h); p = port_mm_set1_epi16(h); cmp("_mm_set1_epi16", &r, &p, 16);
        r = _mm_set1_epi32((int)w); p = port_mm_set1_epi32((int)w); cmp("_mm_set1_epi32", &r, &p, 16);
        r = _mm_cvtsi32_si128((int)w); p = port_mm_cvtsi32_si128((int)w); cmp("_mm_cvtsi32_si128", &r, &p, 16);
        r = _mm_setr_epi32((int)w, 2, -3, (int)rnd()); p = port_mm_setr_epi32((int)w, 2, -3, (int)(rs >> 16)); (void)r; (void)p;
        r = _mm_setr_epi32(1, (int)w, -3, 4); p = port_mm_setr_epi32(1, (int)w, -3, 4); cmp("_mm_setr_epi32", &r, &p, 16);
        r = _mm_setr_epi8(ch, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, -14, (char)w); p = port_mm_setr_epi8(ch, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, -14, (char)w); cmp("_mm_setr_epi8", &r, &p, 16);
        float fl; memcpy(&fl, &w, 4);
        __m128 q1 = _mm_set1_ps(fl), q2 = port_mm_set1_ps(fl); cmp("_mm_set1_ps", &q1, &q2, 16);
        uint8_t buf[24]; for (int i = 0; i < 24; i++) buf[i] = (uint8_t)rnd();
        r = _mm_loadu_si128((const __m128i *)(buf + 3)); p = port_mm_loadu_si128(buf + 3); cmp("_mm_loadu_si128", &r, &p, 16);
        r = _mm_loadl_epi64((const __m128i *)(buf + 5)); p = port_mm_loadl_epi64(buf + 5); cmp("_mm_loadl_epi64", &r, &p, 16);
        uint8_t o1[17] = {0}, o2[17] = {0}; _mm_storeu_si128((__m128i *)(o1 + 1), a); port_mm_storeu_si128(o2 + 1, a); cmp("_mm_storeu_si128", o1, o2, 17);
        r = _mm_blend_epi16(a, b, 0xC0); p = port_mm_blend_epi16(a, b, 0xC0); cmp("_mm_blend_epi16 C0", &r, &p, 16);
        r = _mm_blend_epi16(a, b, 0x35); p = port_mm_blend_epi16(a, b, 0x35); cmp("_mm_blend_epi16 35", &r, &p, 16);
        __m128 g = vf();
        q1 = _mm_shuffle_ps(f, g, 0x1B); q2 = port_mm_shuffle_ps(f, g, 0x1B); cmp("_mm_shuffle_ps 1B", &q1, &q2, 16);
        q1 = _mm_shuffle_ps(f, f, _MM_SHUFFLE(2, 2, 2, 2)); q2 = port_mm_shuffle_ps(f, f, _MM_SHUFFLE(2, 2, 2, 2)); cmp("_mm_shuffle_ps splat", &q1, &q2, 16);
        q1 = _mm_shuffle_ps(f, g, 1); q2 = port_mm_shuffle_ps(f, g, 1); cmp("_mm_shuffle_ps 1", &q1, &q2, 16);
    }
    __m128i z1 = _mm_setzero_si128(), z2 = port_mm_setzero_si128(); cmp("_mm_setzero_si128", &z1, &z2, 16);
    __m128 z3 = _mm_setzero_ps(), z4 = port_mm_setzero_ps(); cmp("_mm_setzero_ps", &z3, &z4, 16);
    printf("%d checks, %d mismatches\n", checks, fails);
    return fails != 0;
}
