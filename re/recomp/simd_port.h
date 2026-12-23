/* simd_port.h: the SSE intrinsics the runtime uses (vmx.h, spu_core.h, native.c), written with clang's generic vector
 * types for CPUs that aren't x86 (ARM64: Linux handhelds, Apple Silicon). Clang compiles them to NEON there.
 * simd.h picks this file only when the target isn't x86, so the x86 build keeps the real intrinsics.
 *
 * Each function follows Intel's definition exactly, including the corner cases the code relies on: shifts by more
 * than the element width give 0 (or the sign, for arithmetic shifts), _mm_shuffle_epi8 zeroes a byte whose index has
 * its top bit set, the "not greater" float compares are true for NaN. tools_simd_test.c checks every function against
 * the real intrinsics on an x86 PC (MNR_SIMD_PORT_PREFIX builds this file with renamed functions next to them).
 * Only the intrinsics the runtime uses are here; add new ones (and a test) when the runtime uses more. */
#ifndef MNR_SIMD_PORT_H
#define MNR_SIMD_PORT_H
#include <stdint.h>
#include <string.h>
#include <math.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#ifdef MNR_SIMD_PORT_PREFIX   /* the test build: our versions next to the real ones */
#define SP(name) port##name
#else
#define SP(name) name
#define MNR_SIMD_PORT 1   /* (vmx.h, spu_core.h: the ARM build takes the SSSE3/FMA paths, which NEON has natively) */
typedef float __m128 __attribute__((vector_size(16), aligned(16)));
typedef double __m128d __attribute__((vector_size(16), aligned(16)));
typedef long long __m128i __attribute__((vector_size(16), aligned(16)));
#define _MM_SHUFFLE(z, y, x, w) (((z) << 6) | ((y) << 4) | ((x) << 2) | (w))
#endif
#define SPI static inline __attribute__((always_inline, unused))

typedef int8_t sp_i8 __attribute__((vector_size(16)));
typedef uint8_t sp_u8 __attribute__((vector_size(16)));
typedef int16_t sp_i16 __attribute__((vector_size(16)));
typedef uint16_t sp_u16 __attribute__((vector_size(16)));
typedef int32_t sp_i32 __attribute__((vector_size(16)));
typedef uint32_t sp_u32 __attribute__((vector_size(16)));
typedef int64_t sp_i64 __attribute__((vector_size(16)));
typedef float sp_f32 __attribute__((vector_size(16)));
typedef double sp_f64 __attribute__((vector_size(16)));
typedef float sp_f32x2 __attribute__((vector_size(8)));
typedef double sp_f64x2 __attribute__((vector_size(16)));

/* vector casts between same-size vector types are bit casts */
#define SP_I(x) ((__m128i)(x))
#define SP_F(x) ((__m128)(x))

/* ---- set, load, store */
SPI __m128i SP(_mm_setzero_si128)(void) { return (__m128i){0, 0}; }
SPI __m128 SP(_mm_setzero_ps)(void) { return (__m128){0, 0, 0, 0}; }
SPI __m128 SP(_mm_set1_ps)(float a) { return (__m128){a, a, a, a}; }
SPI __m128i SP(_mm_set1_epi8)(char a) { int8_t b = (int8_t)a; return SP_I(((sp_i8){b, b, b, b, b, b, b, b, b, b, b, b, b, b, b, b})); }
SPI __m128i SP(_mm_set1_epi16)(short a) { return SP_I(((sp_i16){a, a, a, a, a, a, a, a})); }
SPI __m128i SP(_mm_set1_epi32)(int a) { return SP_I(((sp_i32){a, a, a, a})); }
SPI __m128i SP(_mm_setr_epi32)(int a, int b, int c, int d) { return SP_I(((sp_i32){a, b, c, d})); }
SPI __m128i SP(_mm_setr_epi8)(char b0, char b1, char b2, char b3, char b4, char b5, char b6, char b7,
                              char b8, char b9, char b10, char b11, char b12, char b13, char b14, char b15) {
    return SP_I(((sp_i8){b0, b1, b2, b3, b4, b5, b6, b7, b8, b9, b10, b11, b12, b13, b14, b15}));
}
SPI __m128i SP(_mm_cvtsi32_si128)(int a) { return SP_I(((sp_i32){a, 0, 0, 0})); }
SPI __m128 SP(_mm_min_ps)(__m128 a, __m128 b) { sp_i32 m = (sp_f32)a < (sp_f32)b; return SP_F((m & (sp_i32)a) | (~m & (sp_i32)b)); }   /* (b when either is NaN) */
SPI __m128 SP(_mm_max_ps)(__m128 a, __m128 b) { sp_i32 m = (sp_f32)a > (sp_f32)b; return SP_F((m & (sp_i32)a) | (~m & (sp_i32)b)); }
SPI __m128 SP(_mm_sqrt_ps)(__m128 a) { sp_f32 x = (sp_f32)a; return SP_F(((sp_f32){sqrtf(x[0]), sqrtf(x[1]), sqrtf(x[2]), sqrtf(x[3])})); }
SPI __m128 SP(_mm_cvtepi32_ps)(__m128i a) { return SP_F(__builtin_convertvector((sp_i32)a, sp_f32)); }
SPI __m128i SP(_mm_cvttps_epi32)(__m128 a) {   /* out of range and NaN: 0x80000000 */
    sp_f32 x = (sp_f32)a; const sp_f32 lim = {2147483648.0f, 2147483648.0f, 2147483648.0f, 2147483648.0f}, z = {0, 0, 0, 0};
    const sp_i32 top = {(int)0x80000000u, (int)0x80000000u, (int)0x80000000u, (int)0x80000000u};
    sp_i32 ok = (x < lim) & (x >= -lim); x = (sp_f32)(((sp_i32)x & ok) | ((sp_i32)z & ~ok));
    return SP_I((__builtin_convertvector(x, sp_i32) & ok) | (top & ~ok));
}
SPI __m128i SP(_mm_adds_epu8)(__m128i a, __m128i b) { sp_u8 s = (sp_u8)a + (sp_u8)b; return SP_I(s | (sp_u8)(s < (sp_u8)a)); }
SPI __m128i SP(_mm_srli_epi16)(__m128i a, int n) { return (unsigned)n > 15 ? SP_I(((sp_i32){0, 0, 0, 0})) : SP_I((sp_u16)a >> (uint16_t)n); }
SPI __m128i SP(_mm_srai_epi16)(__m128i a, int n) { return SP_I((sp_i16)a >> (int16_t)((unsigned)n > 15 ? 15 : n)); }
SPI __m128i SP(_mm_loadu_si128)(const void *p) { __m128i r; memcpy(&r, p, 16); return r; }
SPI __m128i SP(_mm_loadl_epi64)(const void *p) { int64_t lo; memcpy(&lo, p, 8); return SP_I(((sp_i64){lo, 0})); }
SPI void SP(_mm_storeu_si128)(void *p, __m128i a) { memcpy(p, &a, 16); }
SPI float SP(_mm_cvtss_f32)(__m128 a) { return ((sp_f32)a)[0]; }

/* ---- casts */
SPI __m128 SP(_mm_castsi128_ps)(__m128i a) { return SP_F(a); }
SPI __m128i SP(_mm_castps_si128)(__m128 a) { return SP_I(a); }

/* ---- bitwise */
SPI __m128i SP(_mm_and_si128)(__m128i a, __m128i b) { return a & b; }
SPI __m128i SP(_mm_or_si128)(__m128i a, __m128i b) { return a | b; }
SPI __m128i SP(_mm_xor_si128)(__m128i a, __m128i b) { return a ^ b; }
SPI __m128i SP(_mm_andnot_si128)(__m128i a, __m128i b) { return ~a & b; }
SPI __m128 SP(_mm_and_ps)(__m128 a, __m128 b) { return SP_F(SP_I(a) & SP_I(b)); }
SPI __m128 SP(_mm_or_ps)(__m128 a, __m128 b) { return SP_F(SP_I(a) | SP_I(b)); }
SPI __m128 SP(_mm_xor_ps)(__m128 a, __m128 b) { return SP_F(SP_I(a) ^ SP_I(b)); }
SPI __m128 SP(_mm_andnot_ps)(__m128 a, __m128 b) { return SP_F(~SP_I(a) & SP_I(b)); }
SPI int SP(_mm_testz_si128)(__m128i a, __m128i b) { __m128i t = a & b; return (t[0] | t[1]) == 0; }

/* ---- integer arithmetic (unsigned element types: wrap-around, as the hardware) */
SPI __m128i SP(_mm_add_epi8)(__m128i a, __m128i b) { return SP_I((sp_u8)a + (sp_u8)b); }
SPI __m128i SP(_mm_add_epi16)(__m128i a, __m128i b) { return SP_I((sp_u16)a + (sp_u16)b); }
SPI __m128i SP(_mm_add_epi32)(__m128i a, __m128i b) { return SP_I((sp_u32)a + (sp_u32)b); }
SPI __m128i SP(_mm_sub_epi8)(__m128i a, __m128i b) { return SP_I((sp_u8)a - (sp_u8)b); }
SPI __m128i SP(_mm_sub_epi16)(__m128i a, __m128i b) { return SP_I((sp_u16)a - (sp_u16)b); }
SPI __m128i SP(_mm_sub_epi32)(__m128i a, __m128i b) { return SP_I((sp_u32)a - (sp_u32)b); }
SPI __m128i SP(_mm_mullo_epi32)(__m128i a, __m128i b) { return SP_I((sp_u32)a * (sp_u32)b); }
SPI __m128i SP(_mm_min_epi32)(__m128i a, __m128i b) { return SP_I(__builtin_elementwise_min((sp_i32)a, (sp_i32)b)); }
SPI __m128i SP(_mm_max_epi32)(__m128i a, __m128i b) { return SP_I(__builtin_elementwise_max((sp_i32)a, (sp_i32)b)); }
SPI __m128i SP(_mm_min_epu32)(__m128i a, __m128i b) { return SP_I(__builtin_elementwise_min((sp_u32)a, (sp_u32)b)); }

/* ---- integer compares: all-ones where true */
SPI __m128i SP(_mm_cmpeq_epi8)(__m128i a, __m128i b) { return SP_I((sp_i8)a == (sp_i8)b); }
SPI __m128i SP(_mm_cmpeq_epi16)(__m128i a, __m128i b) { return SP_I((sp_i16)a == (sp_i16)b); }
SPI __m128i SP(_mm_cmpeq_epi32)(__m128i a, __m128i b) { return SP_I((sp_i32)a == (sp_i32)b); }
SPI __m128i SP(_mm_cmpgt_epi8)(__m128i a, __m128i b) { return SP_I((sp_i8)a > (sp_i8)b); }
SPI __m128i SP(_mm_cmpgt_epi16)(__m128i a, __m128i b) { return SP_I((sp_i16)a > (sp_i16)b); }
SPI __m128i SP(_mm_cmpgt_epi32)(__m128i a, __m128i b) { return SP_I((sp_i32)a > (sp_i32)b); }
SPI __m128i SP(_mm_cmplt_epi8)(__m128i a, __m128i b) { return SP_I((sp_i8)a < (sp_i8)b); }

/* ---- shifts: counts past the element width give 0 (logical) or the sign (arithmetic) */
SPI __m128i SP(_mm_slli_epi16)(__m128i a, int n) { return (unsigned)n > 15 ? SP(_mm_setzero_si128)() : SP_I((sp_u16)a << (uint16_t)n); }
SPI __m128i SP(_mm_srli_epi32)(__m128i a, int n) { return (unsigned)n > 31 ? SP(_mm_setzero_si128)() : SP_I((sp_u32)a >> (uint32_t)n); }
SPI __m128i SP(_mm_sll_epi32)(__m128i a, __m128i n) { uint64_t k = (uint64_t)n[0]; return k > 31 ? SP(_mm_setzero_si128)() : SP_I((sp_u32)a << (uint32_t)k); }
SPI __m128i SP(_mm_sllv_epi32)(__m128i a, __m128i n) {
    sp_u32 x = (sp_u32)a, k = (sp_u32)n, r;
    for (int i = 0; i < 4; i++) r[i] = k[i] > 31 ? 0 : x[i] << k[i];
    return SP_I(r);
}
SPI __m128i SP(_mm_srlv_epi32)(__m128i a, __m128i n) {
    sp_u32 x = (sp_u32)a, k = (sp_u32)n, r;
    for (int i = 0; i < 4; i++) r[i] = k[i] > 31 ? 0 : x[i] >> k[i];
    return SP_I(r);
}
SPI __m128i SP(_mm_srav_epi32)(__m128i a, __m128i n) {
    sp_i32 x = (sp_i32)a, r; sp_u32 k = (sp_u32)n;
    for (int i = 0; i < 4; i++) r[i] = x[i] >> (k[i] > 31 ? 31 : k[i]);
    return SP_I(r);
}

/* ---- byte shuffles and blends */
SPI __m128i SP(_mm_shuffle_epi8)(__m128i a, __m128i b) {
#if defined(__aarch64__)
    return SP_I(vqtbl1q_u8((uint8x16_t)a, (uint8x16_t)((sp_u8)b & 0x8F)));   /* index >= 16 (top bit set) -> 0 */
#else
    sp_u8 x = (sp_u8)a, i = (sp_u8)b, r;
    for (int k = 0; k < 16; k++) r[k] = (i[k] & 0x80) ? 0 : x[i[k] & 15];
    return SP_I(r);
#endif
}
SPI __m128i SP(_mm_blendv_epi8)(__m128i a, __m128i b, __m128i m) {
    sp_i8 sel = (sp_i8)m >> 7;   /* each byte's top bit, spread */
    return (SP_I(sel) & b) | (~SP_I(sel) & a);
}
/* blend_epi16 / shuffle_ps take compile-time constants: macros, so the index lists are constants too */
#define SP_BL(imm, i) ((((imm) >> (i)) & 1) ? 8 + (i) : (i))
#define SP_blend_epi16(a, b, imm) SP_I(__builtin_shufflevector((sp_u16)(a), (sp_u16)(b), SP_BL(imm, 0), SP_BL(imm, 1), \
    SP_BL(imm, 2), SP_BL(imm, 3), SP_BL(imm, 4), SP_BL(imm, 5), SP_BL(imm, 6), SP_BL(imm, 7)))
#define SP_shuffle_ps(a, b, imm) SP_F(__builtin_shufflevector((sp_f32)(a), (sp_f32)(b), (imm) & 3, ((imm) >> 2) & 3, \
    4 + (((imm) >> 4) & 3), 4 + (((imm) >> 6) & 3)))
#ifdef MNR_SIMD_PORT_PREFIX
#define port_mm_blend_epi16 SP_blend_epi16
#define port_mm_shuffle_ps SP_shuffle_ps
#else
#define _mm_blend_epi16 SP_blend_epi16
#define _mm_shuffle_ps SP_shuffle_ps
#endif
SPI __m128i SP(_mm_unpacklo_epi32)(__m128i a, __m128i b) { return SP_I(__builtin_shufflevector((sp_u32)a, (sp_u32)b, 0, 4, 1, 5)); }
SPI __m128i SP(_mm_unpackhi_epi32)(__m128i a, __m128i b) { return SP_I(__builtin_shufflevector((sp_u32)a, (sp_u32)b, 2, 6, 3, 7)); }
SPI __m128 SP(_mm_movehl_ps)(__m128 a, __m128 b) { return __builtin_shufflevector((sp_f32)a, (sp_f32)b, 6, 7, 2, 3); }
SPI __m128 SP(_mm_movelh_ps)(__m128 a, __m128 b) { return __builtin_shufflevector((sp_f32)a, (sp_f32)b, 0, 1, 4, 5); }

/* ---- masks */
SPI int SP(_mm_movemask_ps)(__m128 a) {
    sp_u32 s = (sp_u32)SP_I(a) >> 31;
    return (int)(s[0] | s[1] << 1 | s[2] << 2 | s[3] << 3);
}
SPI int SP(_mm_movemask_epi8)(__m128i a) {
    sp_u8 s = (sp_u8)a >> 7; int r = 0;
    for (int i = 0; i < 16; i++) r |= s[i] << i;
    return r;
}

/* ---- float arithmetic and compares (all-ones where true; the "not" compares are true for NaN) */
SPI __m128 SP(_mm_add_ps)(__m128 a, __m128 b) { return a + b; }
SPI __m128 SP(_mm_sub_ps)(__m128 a, __m128 b) { return a - b; }
SPI __m128 SP(_mm_mul_ps)(__m128 a, __m128 b) { return a * b; }
SPI __m128 SP(_mm_div_ps)(__m128 a, __m128 b) { return a / b; }
SPI __m128 SP(_mm_fmadd_ps)(__m128 a, __m128 b, __m128 c) {
    sp_f32 r;
    for (int i = 0; i < 4; i++) r[i] = fmaf(a[i], b[i], c[i]);   /* one rounding: fused, as the instruction */
    return r;
}
SPI __m128d SP(_mm_add_pd)(__m128d a, __m128d b) { return a + b; }
SPI __m128d SP(_mm_mul_pd)(__m128d a, __m128d b) { return a * b; }
SPI __m128d SP(_mm_cvtps_pd)(__m128 a) { return __builtin_convertvector(__builtin_shufflevector((sp_f32)a, (sp_f32)a, 0, 1), sp_f64x2); }
SPI __m128 SP(_mm_cvtpd_ps)(__m128d a) {
    sp_f32x2 lo = __builtin_convertvector((sp_f64)a, sp_f32x2);
    return __builtin_shufflevector(lo, (sp_f32x2){0, 0}, 0, 1, 2, 3);
}
SPI __m128 SP(_mm_cmpeq_ps)(__m128 a, __m128 b) { return SP_F((sp_f32)a == (sp_f32)b); }
SPI __m128 SP(_mm_cmpgt_ps)(__m128 a, __m128 b) { return SP_F((sp_f32)a > (sp_f32)b); }
SPI __m128 SP(_mm_cmpge_ps)(__m128 a, __m128 b) { return SP_F((sp_f32)a >= (sp_f32)b); }
SPI __m128 SP(_mm_cmpngt_ps)(__m128 a, __m128 b) { return SP_F(~((sp_f32)a > (sp_f32)b)); }
SPI __m128 SP(_mm_cmpnge_ps)(__m128 a, __m128 b) { return SP_F(~((sp_f32)a >= (sp_f32)b)); }

#endif
