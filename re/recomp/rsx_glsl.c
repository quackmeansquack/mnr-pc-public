/* Translation of RSX vertex and fragment programs to GLSL (#version 450, Vulkan) for the Vulkan backend (rsx_vk.c); the
 * counterpart of rsx_hlsl.c, with the same structure, opcode handling and fixes (read that file's header too). The backend
 * compiles the text with shaderc (target env Vulkan 1.1+) into SPIR-V.
 *
 * Interface the emitted shaders expect (all resources in descriptor set 0; constant-buffer layouts are rsx_gpu.h's):
 *   vertex   binding 0  UBO  VPC  { vec4 vc[468]; }                                   (std140)
 *            binding 1  UBO  DRAW { uvec4 afmt[16]; ivec4 abase[16]; vec4 aconst[16];  (std140, = rsx_gpu_draw_cb_t)
 *                                   vec4 vscale, voff, surf; uint ebase, vb_words, el_words; }
 *            binding 2  SSBO VB   { uint vb[]; }  readonly, std430: the raw (big-endian) vertex bytes, as 32-bit words in
 *                                                 memory order (a word's low byte is the lowest address); loads outside read 0
 *            binding 3  SSBO EL   { uint el[]; }  readonly, std430: the element indices; el[ebase + gl_VertexIndex]
 *            No vertex inputs. The draw is non-indexed, firstVertex 0, vertexCount = elements (HLSL: SV_VertexID).
 *            Outputs: gl_Position, layout(location = 0..12) out vec4 t0..t12 (HLSL TEXCOORD0..12).
 *   fragment binding 4  UBO  FPC  { vec4 fc[N]; }                                     (std140, N = inline constants, min 1)
 *            binding 5  UBO  FPD  { uvec4 remap[16]; vec4 alpha_ref; uvec4 alpha_func;  (std140, = rsx_gpu_fpd_cb_t, wps
 *                                   vec4 tex_size[16]; vec4 wps; }                     always declared)
 *            binding 16 + u  combined image sampler of texture unit u, declared only for units the program samples:
 *                            sampler2D, sampler3D (dims 3), samplerCube (dims 6), sampler2DShadow (dims & 0x80: the
 *                            sampler must be a comparison sampler, compareOp = the unit's RSX ZFUNC as in D3D)
 *            Inputs: layout(location = 0..12) in vec4 t0..t12, gl_FragCoord, gl_FrontFacing.
 *            Outputs: layout(location = 0..3) out vec4 c0..c3, gl_FragDepth when the program writes depth (ctl & 0x0E).
 *
 * Coordinates. gl_Position is exactly HLSL's SV_Position (D3D clip space: z 0..1, y up), so the backend draws with a
 * negative-height viewport (y = surface height, height = -surface height; VK_KHR_maintenance1) and no y flip is needed here.
 * Window space then has the same top-left origin and pixel centres as D3D: gl_FragCoord.xy = SV_Position.xy, .z the same.
 * SV_Position.w in D3D's pixel shader is the clip w, gl_FragCoord.w is 1/w, so the HLSL's `1.0 / pos.w` (the RSX WPOS.w) is
 * gl_FragCoord.w itself. Front-facing: gl_FrontFacing follows the pipeline's frontFace (the backend sets it from
 * rsxc_state_t.front_ccw, as in D3D, because the viewport flip is already part of that "y-down window space").
 *
 * HLSL -> GLSL decisions.
 * - Derivatives: ddx/ddy -> dFdx/dFdy. Vulkan derivatives are taken in framebuffer coordinates (x right, y DOWN), the flipped
 *   viewport only changes the clip->window mapping, so the sign of dFdy equals D3D's ddy (also screen-down): no negation.
 *   (coarse vs fine is up to the driver, as with ddx/ddy.)
 * - Float modulo: the emitters have none (only the uint "idx % fq" of the attribute frequency divider, where GLSL % on uint
 *   is the same). A float one would be x - y * trunc(x / y) (HLSL fmod), never mod().
 * - Rounding: round -> roundEven (HLSL round is half-to-even); f16tof32 -> unpackHalf2x16(v).x; asuint/asfloat ->
 *   floatBitsToUint/uintBitsToFloat; the uint/int casts of the vertex fetch keep their bit patterns.
 * - mad -> a * b + c (the driver may fuse, as D3D's mad). Booleans of SLT/SGE/... : vec4(lessThan(a, b)), etc.
 * - discard: "discard;" or, with rsx_glsl_set_demote(1), "demote;" (see rsx_glsl.h). The depth write, the alpha test and
 *   the outputs are in finish(), which RET calls before returning from main.
 * - ByteAddressBuffer / StructuredBuffer reads outside the buffer return 0 in D3D; here too (checked with .length()).
 * - Shadow: SampleCmpLevelZero -> textureLod(sampler2DShadow, vec3(uv, ref), 0.0), the result in all four channels. */
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>
#include "runtime.h"
#include "rsx_shader.h"
#include "rsx_glsl.h"
#include "rsx_gpu.h"

typedef struct { char *p; size_t cap, len; int overflow; } sb_t;
static void emit(sb_t *b, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(b->p + b->len, b->len < b->cap ? b->cap - b->len : 0, fmt, ap);
    va_end(ap);
    if (n < 0 || b->len + (size_t)n >= b->cap) { b->overflow = 1; b->len = b->cap ? b->cap - 1 : 0; }
    else b->len += (size_t)n;
}
static const char SW[] = "xyzw";
static int use_demote;
void rsx_glsl_set_demote(int on) { use_demote = on != 0; }
static const char *kill_stmt(void) { return use_demote ? "demote" : "discard"; }
static const char *ver_head(void) {
    return use_demote ? "#version 450\n#extension GL_EXT_demote_to_helper_invocation : require\n" : "#version 450\n";
}

/* ------------------------------------------------------------------ vertex programs */
static void vp_src(sb_t *b, const vp_insn_t *I, int n) {
    const vp_src_t *s = &I->src[n];
    char reg[64];
    if (s->type == 1) snprintf(reg, sizeof reg, "r[%u]", s->index % 48);
    else if (s->type == 2) snprintf(reg, sizeof reg, "v%u", I->input_index);
    else if (s->type == 3) {
        if (I->index_const) snprintf(reg, sizeof reg, "vc[clamp(a%u.%c + %u, 0, 467)]", I->addr_reg, SW[I->addr_swz], I->const_index);
        else snprintf(reg, sizeof reg, "vc[%u]", I->const_index < 468 ? I->const_index : 467);
    } else snprintf(reg, sizeof reg, "vec4(0.0)");
    emit(b, "%s%s(%s).%c%c%c%c%s", s->neg ? "-" : "", s->abs ? "abs(" : "", reg,
         SW[s->swz[0]], SW[s->swz[1]], SW[s->swz[2]], SW[s->swz[3]], s->abs ? ")" : "");
}
static const char *cc_cmp[8] = {"false", "<", "==", "<=", ">", "!=", ">=", "true"};
static void vp_cond(sb_t *b, const vp_insn_t *I, int k) {   /* condition for component k */
    if (I->cond == 0) { emit(b, "false"); return; }
    if (I->cond == 7) { emit(b, "true"); return; }
    emit(b, "(cc%u.%c %s 0.0)", I->cond_reg, SW[I->cond_swz[k]], cc_cmp[I->cond]);
}
static void vp_write(sb_t *b, const vp_insn_t *I, const char *dst, const char *val, int mask) {
    for (int k = 0; k < 4; k++) {
        if (!(mask >> (3 - k) & 1)) continue;
        if (I->cond_test) { emit(b, "  if ("); vp_cond(b, I, k); emit(b, ") "); } else emit(b, "  ");
        emit(b, "%s.%c = %s.%c;\n", dst, SW[k], val, SW[k]);
    }
}

static const char VP_HEAD[] =
"layout(std140, set = 0, binding = 0) uniform VPC { vec4 vc[468]; };\n"
"layout(std140, set = 0, binding = 1) uniform DRAW {\n"
"  uvec4 afmt[16];     /* type, size, stride, enabled */\n"
"  ivec4 abase[16];    /* x: byte offset of index 0 in vb */\n"
"  vec4 aconst[16];\n"
"  vec4 vscale, voff, surf;   /* RSX viewport; surf.xy = surface size */\n"
"  uint ebase;                /* first element of this draw in el */\n"
"  uint vb_words, el_words;    /* the bound sizes of vb and el (not .length(): MoltenVK can report 0 for it) */\n"
"};\n"
"layout(std430, set = 0, binding = 2) readonly buffer VB { uint vb[]; };\n"
"layout(std430, set = 0, binding = 3) readonly buffer EL { uint el[]; };\n"
"uint ld8(int a) { uint wi = uint(a) >> 2; if (wi >= vb_words) return 0u; return (vb[wi] >> uint((a & 3) * 8)) & 255u; }\n"
"uint ld16(int a) { return (ld8(a) << 8) | ld8(a + 1); }\n"
"uint ld32(int a) { return (ld8(a) << 24) | (ld8(a + 1) << 16) | (ld8(a + 2) << 8) | ld8(a + 3); }\n"
"int sx16(uint v) { return int(v << 16) >> 16; }\n"
"vec4 fetch(uint i, uint idx) {\n"
"  uvec4 f = afmt[i];\n"
"  if (f.w == 0u) return aconst[i];\n"
"  uint fq = uint(abase[i].y), vi = idx;\n"
"  if (fq > 1u) { if (abase[i].z != 0) vi = idx % fq; else vi = idx / fq; }\n"   /* frequency divider */
"  int a = abase[i].x + int(vi * f.z);\n"
"  vec4 v = vec4(0.0, 0.0, 0.0, 1.0);\n"
"  if (f.x == 6u) { uint w = ld32(a); v.x = float(int(w << 21) >> 21) / 1023.0; v.y = float(int(w << 10) >> 21) / 1023.0; v.z = float(int(w) >> 22) / 511.0; return v; }\n"
"  for (uint k = 0u; k < 4u; k++) if (k < f.y) {\n"
"    int ki = int(k);\n"
"    float x = 0.0;\n"
"    if (f.x == 1u) x = max(float(sx16(ld16(a + 2 * ki))) / 32767.0, -1.0);\n"
"    else if (f.x == 2u) x = uintBitsToFloat(ld32(a + 4 * ki));\n"
"    else if (f.x == 3u) x = unpackHalf2x16(ld16(a + 2 * ki)).x;\n"
"    else if (f.x == 4u) x = float(ld8(a + ki)) / 255.0;\n"
"    else if (f.x == 5u) x = float(sx16(ld16(a + 2 * ki)));\n"
"    else if (f.x == 7u) x = float(ld8(a + ki));\n"
"    v[k] = x;\n"
"  }\n"
"  return v;\n"
"}\n";

int rsx_glsl_vp(const uint32_t (*words)[4], uint32_t start, char *out, size_t cap, uint32_t *inputs_used) {
    sb_t b = {out, cap, 0, 0};
    vp_insn_t prog[512]; int n = 0;
    uint32_t used_in = 0;
    for (uint32_t pc = start; pc < 512 && n < 512; pc++) {
        vp_decode(words[pc], &prog[n]);
        vp_insn_t *I = &prog[n++];
        if (I->sca_op >= 8 && I->sca_op <= 12) return -1;   /* branches/calls: not translated yet */
        if (I->sca_op >= 17) return -1;
        for (int k = 0; k < 3; k++) if (I->src[k].type == 2) used_in |= 1u << I->input_index;
        if (I->end) break;
    }
    if (inputs_used) *inputs_used = used_in;
    emit(&b, "%s%s", ver_head(), VP_HEAD);
    for (int i = 0; i < 13; i++) emit(&b, "layout(location = %d) out vec4 t%d;\n", i, i);
    emit(&b, "void main() {\n  uint vid = uint(gl_VertexIndex);\n  uint idx = ebase + vid < el_words ? el[ebase + vid] : 0u;\n");
    for (int i = 0; i < 16; i++) if (used_in >> i & 1) emit(&b, "  vec4 v%d = fetch(%du, idx);\n", i, i);
    emit(&b, "  vec4 r[48]; for (int ri = 0; ri < 48; ri++) r[ri] = vec4(0.0);\n");
    emit(&b, "  vec4 o[32]; for (int oi = 0; oi < 32; oi++) o[oi] = vec4(0.0, 0.0, 0.0, 1.0);\n");
    emit(&b, "  ivec4 a0 = ivec4(0), a1 = ivec4(0); vec4 cc0 = vec4(0.0), cc1 = vec4(0.0); vec4 vt, st;\n");
    for (int i = 0; i < n; i++) {
        const vp_insn_t *I = &prog[i];
        int vec = I->vec_op != 0, sca = I->sca_op != 0;
        if (vec) {
            emit(&b, "  vt = ");
            #define S(k) vp_src(&b, I, k)
            switch (I->vec_op) {
            case 1: S(0); break;
            case 2: emit(&b, "("); S(0); emit(&b, ") * ("); S(1); emit(&b, ")"); break;
            case 3: emit(&b, "("); S(0); emit(&b, ") + ("); S(2); emit(&b, ")"); break;
            case 4: emit(&b, "("); S(0); emit(&b, ") * ("); S(1); emit(&b, ") + ("); S(2); emit(&b, ")"); break;
            case 5: emit(&b, "vec4(dot(("); S(0); emit(&b, ").xyz, ("); S(1); emit(&b, ").xyz))"); break;
            case 6: emit(&b, "vec4(dot(("); S(0); emit(&b, ").xyz, ("); S(1); emit(&b, ").xyz) + ("); S(1); emit(&b, ").w)"); break;
            case 7: emit(&b, "vec4(dot("); S(0); emit(&b, ", "); S(1); emit(&b, "))"); break;
            case 8: emit(&b, "vec4(1.0, ("); S(0); emit(&b, ").y * ("); S(1); emit(&b, ").y, ("); S(0); emit(&b, ").z, ("); S(1); emit(&b, ").w)"); break;
            case 9: emit(&b, "min("); S(0); emit(&b, ", "); S(1); emit(&b, ")"); break;
            case 10: emit(&b, "max("); S(0); emit(&b, ", "); S(1); emit(&b, ")"); break;
            case 11: emit(&b, "vec4(lessThan("); S(0); emit(&b, ", "); S(1); emit(&b, "))"); break;
            case 12: emit(&b, "vec4(greaterThanEqual("); S(0); emit(&b, ", "); S(1); emit(&b, "))"); break;
            case 13: emit(&b, "floor("); S(0); emit(&b, ")"); break;   /* ARL */
            case 14: emit(&b, "fract("); S(0); emit(&b, ")"); break;
            case 15: emit(&b, "floor("); S(0); emit(&b, ")"); break;
            case 16: emit(&b, "vec4(equal("); S(0); emit(&b, ", "); S(1); emit(&b, "))"); break;
            case 17: emit(&b, "vec4(0.0)"); break;
            case 18: emit(&b, "vec4(greaterThan("); S(0); emit(&b, ", "); S(1); emit(&b, "))"); break;
            case 19: emit(&b, "vec4(lessThanEqual("); S(0); emit(&b, ", "); S(1); emit(&b, "))"); break;
            case 20: emit(&b, "vec4(notEqual("); S(0); emit(&b, ", "); S(1); emit(&b, "))"); break;
            case 21: emit(&b, "vec4(1.0)"); break;
            case 22: emit(&b, "sign("); S(0); emit(&b, ")"); break;
            default: emit(&b, "vec4(0.0)"); break;
            }
            emit(&b, ";\n");
            if (I->saturate && I->vec_op != 13) emit(&b, "  vt = clamp(vt, 0.0, 1.0);\n");
        }
        if (sca) {
            emit(&b, "  { float s = ("); vp_src(&b, I, 2); emit(&b, ").x; st = ");
            switch (I->sca_op) {
            case 1: emit(&b, "vec4(s)"); break;
            case 2: emit(&b, "vec4(1.0 / s)"); break;
            case 3: emit(&b, "vec4(s > 0.0 ? clamp(1.0 / s, 5.42101e-20, 1.884467e19) : clamp(1.0 / s, -1.884467e19, -5.42101e-20))"); break;
            case 4: emit(&b, "vec4(inversesqrt(abs(s)))"); break;
            case 5: emit(&b, "vec4(exp2(floor(s)), s - floor(s), exp2(s), 1.0)"); break;
            case 6: emit(&b, "vec4(floor(log2(abs(s))), abs(s) / exp2(floor(log2(abs(s)))), log2(abs(s)), 1.0)"); break;
            case 7: { emit(&b, "vec4(1.0, 0.0, 0.0, 1.0); { vec4 l = "); vp_src(&b, I, 2);
                      emit(&b, "; st.y = max(l.x, 0.0); st.z = l.x > 0.0 ? pow(max(l.y, 0.0), clamp(l.w, -127.9961, 127.9961)) : 0.0; }"); break; }
            case 13: emit(&b, "vec4(log2(abs(s)))"); break;
            case 14: emit(&b, "vec4(exp2(s))"); break;
            case 15: emit(&b, "vec4(sin(s))"); break;
            case 16: emit(&b, "vec4(cos(s))"); break;
            default: emit(&b, "vec4(0.0)"); break;
            }
            emit(&b, "; }\n");
        }
        if (vec) {
            if (I->vec_op == 13) {   /* ARL writes the address register */
                char dst[8]; snprintf(dst, sizeof dst, "a%u", I->addr_reg);
                for (int k = 0; k < 4; k++) if (I->vec_mask >> (3 - k) & 1) emit(&b, "  %s.%c = int(vt.%c);\n", dst, SW[k], SW[k]);
            } else {
                char dst[16];
                if (I->vec_tmp != 0x3F) { snprintf(dst, sizeof dst, "r[%u]", I->vec_tmp % 48); vp_write(&b, I, dst, "vt", I->vec_mask); }
                if (I->vec_result && I->out_reg != 0x1F) { snprintf(dst, sizeof dst, "o[%u]", I->out_reg); vp_write(&b, I, dst, "vt", I->vec_mask); }
                if (I->cond_update) { snprintf(dst, sizeof dst, "cc%u", I->cond_reg); vp_write(&b, I, dst, "vt", I->vec_mask); }
            }
        }
        if (sca) {
            char dst[16];
            if (I->sca_tmp != 0x3F) { snprintf(dst, sizeof dst, "r[%u]", I->sca_tmp % 48); vp_write(&b, I, dst, "st", I->sca_mask); }
            if (!I->vec_result && I->out_reg != 0x1F) { snprintf(dst, sizeof dst, "o[%u]", I->out_reg); vp_write(&b, I, dst, "st", I->sca_mask); }
        }
        #undef S
    }
    emit(&b,
"  float w = o[0].w; vec3 ndc = o[0].xyz / w;\n"
"  float wx = ndc.x * vscale.x + voff.x, wy = ndc.y * vscale.y + voff.y, wz = ndc.z * vscale.z + voff.z;\n"
"  gl_Position = vec4((wx / surf.x * 2.0 - 1.0) * w, (1.0 - wy / surf.y * 2.0) * w, wz * w, w);\n");
    static const int map[13] = {1, 2, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};   /* COL0 COL1 FOG TEX0..9 */
    for (int i = 0; i < 13; i++) emit(&b, "  t%d = o[%d];\n", i, map[i]);
    emit(&b, "}\n");
    return b.overflow ? -2 : 0;
}
int rsx_glsl_vp_source(const uint32_t (*vp)[4], uint32_t start, char *out, size_t cap) { return rsx_glsl_vp(vp, start, out, cap, NULL); }

/* ------------------------------------------------------------------ fragment programs */
static const char *fp_in_name(int input) {   /* RSX fragment input -> GLSL expression */
    static const char *n[16] = {"wpos", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7", "t8", "t9", "t10", "t11", "t12", "ssa", "vec4(0.0)"};
    return n[input & 15];
}
static void fp_src(sb_t *b, const fp_insn_t *I, int n, int const_slot) {
    const fp_src_t *s = &I->src[n];
    char reg[40];
    if (s->type == 0) snprintf(reg, sizeof reg, "%s[%u]", s->fp16 ? "H" : "R", s->fp16 ? s->index % 96 : s->index % 48);
    else if (s->type == 1) snprintf(reg, sizeof reg, "%s", fp_in_name(I->input));
    else if (s->type == 2) snprintf(reg, sizeof reg, "fc[%d]", const_slot);
    else snprintf(reg, sizeof reg, "vec4(0.0)");
    /* precision modifiers and colour-input clamping as rsx_hlsl.c (RPCS3 GetSRC order: saturate, abs, the others, negate) */
    static int off = -1; if (off < 0) { const char *e = getenv("MNR_FP_PREC"); off = e && *e == '0'; }   /* (tests: the old translation) */
    int prec = off ? 0 : s->prec, colour = !off && s->type == 1 && (I->input == 1 || I->input == 2);
    if (colour || (s->type == 1 && I->input >= 14)) prec = 0;   /* (colour inputs saturated below; ssa and the like as read) */
    if (s->type == 0 && s->fp16 && prec == 1) prec = 0;         /* a half register is half already */
    char v[96], w[140];
    snprintf(v, sizeof v, "(%s).%c%c%c%c", reg, SW[s->swz[0]], SW[s->swz[1]], SW[s->swz[2]], SW[s->swz[3]]);
    if (colour || prec == 4) { snprintf(w, sizeof w, "clamp(%s, 0.0, 1.0)", v); strcpy(v, w); }
    if (s->abs) { snprintf(w, sizeof w, "abs(%s)", v); strcpy(v, w); }
    if (prec == 1) { snprintf(w, sizeof w, "clamp(%s, -65504.0, 65504.0)", v); strcpy(v, w); }
    else if (prec == 2) { snprintf(w, sizeof w, "clamp(%s, -2.0, 2.0)", v); strcpy(v, w); }
    else if (prec == 3) { snprintf(w, sizeof w, "clamp(%s, -1.0, 1.0)", v); strcpy(v, w); }
    emit(b, "%s%s", s->neg ? "-" : "", v);
}
static void fp_cond(sb_t *b, const fp_insn_t *I, int k) {
    if (I->exec_lt && I->exec_eq && I->exec_gt) { emit(b, "true"); return; }
    if (!I->exec_lt && !I->exec_eq && !I->exec_gt) { emit(b, "false"); return; }
    char c[24]; snprintf(c, sizeof c, "cc%u.%c", I->cond_reg, SW[I->cond_swz[k]]);
    emit(b, "(false");
    if (I->exec_lt) emit(b, " || %s < 0.0", c);
    if (I->exec_eq) emit(b, " || %s == 0.0", c);
    if (I->exec_gt) emit(b, " || %s > 0.0", c);
    emit(b, ")");
}

static const char FP_HELPERS[] =
"vec4 lit_rsx(vec4 l) { return vec4(1.0, max(l.x, 0.0), l.x > 0.0 ? pow(max(l.y, 0.0), clamp(l.w, -127.9961, 127.9961)) : 0.0, 1.0); }\n"
"vec4 refl_rsx(vec4 a, vec4 n) { float d = dot(a.xyz, n.xyz), nn = dot(n.xyz, n.xyz); return vec4(a.xyz - (nn != 0.0 ? 2.0 * d / nn : 0.0) * n.xyz, a.w); }\n"
"vec4 apply_remap(vec4 raw, uvec4 rm) {   /* raw: A,R,G,B; rm.x selectors, rm.y ops, rm.z 1 = raw is R,G,B,A */\n"
"  if (rm.w == 2u) { uint u = uint(roundEven(raw.x * 16777215.0)); raw = vec4(float((u >> 16) & 255u), float((u >> 8) & 255u), float(u & 255u), 0.0) / 255.0; }\n"   /* Z24S8 read as A8R8G8B8: the depth bytes (stencil not available) */
"  else if (rm.w != 0u) raw = raw.xxxx;\n"
"  else if (rm.z == 2u) raw = raw.xxxx;\n"   /* B8 render target (R8): the RSX returns the byte in every channel */
"  else if (rm.z != 0u) raw = raw.wxyz;\n"
"  vec4 res;\n"
"  for (uint c = 0u; c < 4u; c++) { uint op = (rm.y >> (2u * c)) & 3u, sel = (rm.x >> (2u * c)) & 3u; res[c] = op == 0u ? 0.0 : op == 1u ? 1.0 : raw[sel]; }\n"
"  return vec4(res[1], res[2], res[3], res[0]);\n"
"}\n";

int rsx_glsl_fp(const fp_insn_t *prog, int n, uint32_t ctl, const uint8_t tex_dims[16], char *out, size_t cap, int *nconst) {
    sb_t b = {out, cap, 0, 0};
    int nc = 0;
    uint32_t tex_used = 0;
    static __thread uint32_t pos[FP_MAX_INSNS];   /* byte position of each instruction (a constant takes another 16 bytes): flow-control offsets are in words */
    if (n > FP_MAX_INSNS) return -1;
    for (int i = 0, p = 0; i < n; i++) { pos[i] = (uint32_t)p; p += prog[i].has_const ? 32 : 16; }
    for (int i = 0; i < n; i++) {
        if (prog[i].op == 0x41) return -1;   /* CAL (subroutines): not translated */
        if (prog[i].has_const) nc++;
        uint8_t op = prog[i].op;
        if (op == 0x17 || op == 0x18 || op == 0x19 || op == 0x2F || op == 0x31) tex_used |= 1u << prog[i].tex;
    }
    if (nconst) *nconst = nc;
    emit(&b, "%s", ver_head());
    emit(&b,
"layout(std140, set = 0, binding = 4) uniform FPC { vec4 fc[%d]; };\n"
"layout(std140, set = 0, binding = 5) uniform FPD { uvec4 remap[16]; vec4 alpha_ref; uvec4 alpha_func; vec4 tex_size[16]; vec4 wps; };\n",
         nc > 0 ? nc : 1);
    emit(&b, "%s", FP_HELPERS);
    for (int t = 0; t < 16; t++)
        if (tex_used >> t & 1) {
            const char *ty = tex_dims[t] & 0x80 ? "sampler2DShadow" : tex_dims[t] == 3 ? "sampler3D" : tex_dims[t] == 6 ? "samplerCube" : "sampler2D";
            emit(&b, "layout(set = 0, binding = %d) uniform %s tex%d;\n", 16 + t, ty, t);
        }
    for (int i = 0; i < 13; i++) emit(&b, "layout(location = %d) in vec4 t%d;\n", i, i);
    for (int i = 0; i < 4; i++) emit(&b, "layout(location = %d) out vec4 c%d;\n", i, i);
    int depth_out = (ctl & 0x0E) != 0;
    /* outputs, depth and the RSX alpha test: in a function so RET can end the program early */
    emit(&b, "void finish(vec4 R0, vec4 R1, vec4 R2, vec4 R3, vec4 R4, vec4 H0, vec4 H4, vec4 H6, vec4 H8) {\n");
    if (ctl & 0x40) emit(&b, "  c0 = R0; c1 = R2; c2 = R3; c3 = R4;\n");
    else emit(&b, "  c0 = H0; c1 = H4; c2 = H6; c3 = H8;\n");
    if (depth_out) emit(&b, "  gl_FragDepth = clamp(R1.z, 0.0, 1.0);\n");
    emit(&b, "  { float a = c0.w, ref = alpha_ref.x; uint f = alpha_func.x; bool apass = true;\n"
             "    if (alpha_func.y != 0u) { apass = f == 0u ? false : f == 1u ? a < ref : f == 2u ? a == ref : f == 3u ? a <= ref : f == 4u ? a > ref : f == 5u ? a != ref : f == 6u ? a >= ref : true; }\n"
             "    if (!apass) %s; }\n", kill_stmt());
    { static int flat = -1; if (flat < 0) flat = getenv("MNR_D3D_FLAT") != NULL;   /* debug: every fragment a flat colour */
      if (flat) emit(&b, "  if (alpha_func.z != 0u) c0 = vec4(fract(float(alpha_func.w) * vec3(0.6180339, 0.3710211, 0.1373)), 1.0);\n"); }
    emit(&b, "}\n");
    emit(&b, "void main() {\n  vec4 wpos = vec4(gl_FragCoord.xy");
    size_t wps_slot = b.len;   /* " * wps.xy" goes here for programs that read WPOS in a scaled scene (the others stay as they are) */
    emit(&b, "         , gl_FragCoord.z, gl_FragCoord.w);\n  vec4 ssa = vec4(gl_FrontFacing ? 1.0 : -1.0, 0.0, 0.0, 0.0);\n");
    emit(&b, "  vec4 R[48]; vec4 H[96]; for (int i = 0; i < 48; i++) R[i] = vec4(0.0); for (int j = 0; j < 96; j++) H[j] = vec4(0.0);\n");
    emit(&b, "  vec4 cc0 = vec4(0.0), cc1 = vec4(0.0), t;\n");
    size_t body = b.len;
    int slot = 0;
    static const char *scales[8] = {"1.0", "2.0", "4.0", "8.0", "1.0", "0.5", "0.25", "0.125"};
    /* flow control (IFE / LOOP / REP / BRK / RET): blocks close at their end offset, IFE switches at its else offset */
    struct { uint32_t else_pos, end_pos; } open[16]; int nopen = 0, nloops = 0;
    for (int i = 0; i < n; i++) {
        const fp_insn_t *I = &prog[i];
        while (nopen > 0 && open[nopen - 1].end_pos <= pos[i]) { emit(&b, "  }\n"); nopen--; }
        if (nopen > 0 && open[nopen - 1].else_pos == pos[i] && open[nopen - 1].else_pos < open[nopen - 1].end_pos) {
            emit(&b, "  } else {\n"); open[nopen - 1].else_pos = 0xFFFFFFFF; }
        if (I->op & 0x40) {
            switch (I->op) {
            case 0x42:   /* IFE */
                if (nopen == 16) return -1;
                emit(&b, "  if ("); fp_cond(&b, I, 0); emit(&b, ") {\n");
                open[nopen].else_pos = (uint32_t)I->else_off * 4; open[nopen].end_pos = (uint32_t)I->end_off * 4; nopen++;
                break;
            case 0x43: case 0x44:   /* LOOP / REP: rep_count iterations (the loop counter register is not emulated) */
                if (nopen == 16) return -1;
                emit(&b, "  for (int lc%d = 0; lc%d < %u; lc%d++) {\n", nloops, nloops, (unsigned)I->rep_count, nloops); nloops++;
                open[nopen].else_pos = 0xFFFFFFFF; open[nopen].end_pos = (uint32_t)I->end_off * 4; nopen++;
                break;
            case 0x40:   /* BRK */
                emit(&b, "  if ("); fp_cond(&b, I, 0); emit(&b, ") break;\n");
                break;
            case 0x45:   /* RET: from main, the program ends with the outputs as they are */
                emit(&b, "  if ("); fp_cond(&b, I, 0); emit(&b, ") { finish(R[0], R[1], R[2], R[3], R[4], H[0], H[4], H[6], H[8]); return; }\n");
                break;
            default: return -1;
            }
            continue;
        }
        int cs = I->has_const ? slot++ : 0;
        #define S(k) fp_src(&b, I, k, cs)
        int write = 1;
        const char *bx2pre = I->bx2 ? "(2.0 * (" : "(", *bx2post = I->bx2 ? ") - 1.0)" : ")";
        #define S0 do { emit(&b, "%s", bx2pre); S(0); emit(&b, "%s", bx2post); } while (0)
        emit(&b, "  t = ");
        switch (I->op) {
        case 0x00: emit(&b, "vec4(0.0)"); write = 0; break;
        case 0x01: S0; break;
        case 0x02: S0; emit(&b, " * ("); S(1); emit(&b, ")"); break;
        case 0x03: S0; emit(&b, " + ("); S(1); emit(&b, ")"); break;
        case 0x04: S0; emit(&b, " * ("); S(1); emit(&b, ") + ("); S(2); emit(&b, ")"); break;
        case 0x05: emit(&b, "vec4(dot(("); S0; emit(&b, ").xyz, ("); S(1); emit(&b, ").xyz))"); break;
        case 0x06: emit(&b, "vec4(dot("); S0; emit(&b, ", "); S(1); emit(&b, "))"); break;
        case 0x07: emit(&b, "vec4(1.0, ("); S0; emit(&b, ").y * ("); S(1); emit(&b, ").y, ("); S0; emit(&b, ").z, ("); S(1); emit(&b, ").w)"); break;
        case 0x08: emit(&b, "min("); S0; emit(&b, ", "); S(1); emit(&b, ")"); break;
        case 0x09: emit(&b, "max("); S0; emit(&b, ", "); S(1); emit(&b, ")"); break;
        case 0x0A: emit(&b, "vec4(lessThan("); S0; emit(&b, ", "); S(1); emit(&b, "))"); break;
        case 0x0B: emit(&b, "vec4(greaterThanEqual("); S0; emit(&b, ", "); S(1); emit(&b, "))"); break;
        case 0x0C: emit(&b, "vec4(lessThanEqual("); S0; emit(&b, ", "); S(1); emit(&b, "))"); break;
        case 0x0D: emit(&b, "vec4(greaterThan("); S0; emit(&b, ", "); S(1); emit(&b, "))"); break;
        case 0x0E: emit(&b, "vec4(notEqual("); S0; emit(&b, ", "); S(1); emit(&b, "))"); break;
        case 0x0F: emit(&b, "vec4(equal("); S0; emit(&b, ", "); S(1); emit(&b, "))"); break;
        case 0x10: emit(&b, "fract("); S0; emit(&b, ")"); break;
        case 0x11: emit(&b, "floor("); S0; emit(&b, ")"); break;
        case 0x12: emit(&b, "vec4(0.0);\n  if (");   /* KIL */
            for (int k = 0; k < 4; k++) { if (k) emit(&b, " || "); fp_cond(&b, I, k); }
            { static int flat = -1; if (flat < 0) flat = getenv("MNR_D3D_FLAT") != NULL; if (flat) emit(&b, ") {}"); else emit(&b, ") %s", kill_stmt()); }
            write = 0; break;
        case 0x15: emit(&b, "dFdx("); S0; emit(&b, ")"); break;   /* (dFdy: Vulkan's y is down like D3D's: no sign flip) */
        case 0x16: emit(&b, "dFdy("); S0; emit(&b, ")"); break;
        case 0x17: case 0x18: case 0x19: case 0x2F: case 0x31: {
            int u = I->tex;
            if (tex_dims[u] & 0x80) {   /* shadow compare: r (projected for TXP) against the depth texel, 0/1 in every channel */
                emit(&b, "apply_remap(vec4(textureLod(tex%d, vec3((", u);
                if (I->op == 0x18) { S0; emit(&b, ").xy / ("); S0; emit(&b, ").w * tex_size[%d].xy, (", u); S0; emit(&b, ").z / ("); S0; emit(&b, ").w), 0.0))"); }
                else { S0; emit(&b, ").xy * tex_size[%d].xy, (", u); S0; emit(&b, ").z), 0.0))"); }
                emit(&b, ", remap[%d])", u);
                break;
            }
            const char *coord = tex_dims[u] == 3 || tex_dims[u] == 6 ? "xyz" : "xy";   /* (the declared sampler's dimension) */
            emit(&b, "apply_remap(");
            /* 2D: coordinates are scaled by tex_size[u].xy (a render-target surface bigger than the texture, AA
             * storage, unnormalized coordinates; 1 otherwise) */
            char sc[48] = "";
            if (coord[2] == 0) snprintf(sc, sizeof sc, " * tex_size[%d].xy", u);
            if (I->op == 0x18) { emit(&b, "texture(tex%d, (", u); S0; emit(&b, ").%s / (", coord); S0; emit(&b, ").w%s)", sc); }
            else if (I->op == 0x2F) { emit(&b, "textureLod(tex%d, (", u); S0; emit(&b, ").%s%s, (", coord, sc); S(1); emit(&b, ").x)"); }
            else if (I->op == 0x31) { emit(&b, "texture(tex%d, (", u); S0; emit(&b, ").%s%s, clamp((", coord, sc); S0; emit(&b, ").w, -15.0, 15.0))"); }
            else { emit(&b, "texture(tex%d, (", u); S0; emit(&b, ").%s%s)", coord, sc); }
            emit(&b, ", remap[%d])", u);
            break;
        }
        case 0x1A: emit(&b, "vec4(1.0 / ("); S0; emit(&b, ").x)"); break;
        case 0x1B: emit(&b, "vec4(inversesqrt(abs(("); S0; emit(&b, ").x)))"); break;
        case 0x1C: emit(&b, "vec4(exp2(("); S0; emit(&b, ").x))"); break;
        /* LG2 of a negative value: -inf, not log2 of its magnitude (see rsx_hlsl.c: the water shader's foam) */
        case 0x1D: emit(&b, "vec4(log2(max(("); S0; emit(&b, ").x, 0.0)))"); break;
        case 0x1E: emit(&b, "lit_rsx("); S0; emit(&b, ")"); break;
        case 0x1F: emit(&b, "mix("); S(2); emit(&b, ", "); S(1); emit(&b, ", "); S0; emit(&b, ")"); break;
        case 0x20: emit(&b, "vec4(1.0)"); break;
        case 0x21: emit(&b, "vec4(0.0)"); break;
        case 0x22: emit(&b, "vec4(cos(("); S0; emit(&b, ").x))"); break;
        case 0x23: emit(&b, "vec4(sin(("); S0; emit(&b, ").x))"); break;
        case 0x26: emit(&b, "vec4(pow(("); S0; emit(&b, ").x, ("); S(1); emit(&b, ").x))"); break;
        case 0x2E: emit(&b, "vec4(dot(("); S0; emit(&b, ").xy, ("); S(1); emit(&b, ").xy) + ("); S(2); emit(&b, ").z)"); break;
        case 0x36: emit(&b, "refl_rsx("); S0; emit(&b, ", "); S(1); emit(&b, ")"); break;
        case 0x38: emit(&b, "vec4(dot(("); S0; emit(&b, ").xy, ("); S(1); emit(&b, ").xy))"); break;
        case 0x39: emit(&b, "vec4(normalize(("); S0; emit(&b, ").xyz), ("); S0; emit(&b, ").w)"); break;
        case 0x3A: S0; emit(&b, " / ("); S(1); emit(&b, ").x"); break;
        case 0x3B: S0; emit(&b, " / sqrt(("); S(1); emit(&b, ").x)"); break;
        case 0x3D: case 0x3E: emit(&b, "vec4(0.0)"); write = 0; break;
        default: S0; break;   /* PK/UP and other rare ops: pass-through, like the software renderer */
        }
        emit(&b, ";\n");
        #undef S0
        #undef S
        if (!write) continue;
        if (I->scale) emit(&b, "  t *= %s;\n", scales[I->scale]);
        if (I->saturate) emit(&b, "  t = clamp(t, 0.0, 1.0);\n");
        else if (I->prec >= 2) emit(&b, "  t = clamp(t, -2.0, 2.0);\n");
        char dst[16];
        if (I->dst_fp16) snprintf(dst, sizeof dst, "H[%u]", I->dst % 96); else snprintf(dst, sizeof dst, "R[%u]", I->dst % 48);
        for (int k = 0; k < 4; k++) {
            if (!(I->mask >> (3 - k) & 1)) continue;
            emit(&b, "  if ("); fp_cond(&b, I, k); emit(&b, ") {");
            if (I->set_cond) emit(&b, " cc%u.%c = t.%c;", I->cond_mod_reg, SW[k], SW[k]);
            if (!I->no_dest) emit(&b, " %s.%c = t.%c;", dst, SW[k], SW[k]);
            emit(&b, " }\n");
        }
    }
    while (nopen > 0) { emit(&b, "  }\n"); nopen--; }
    emit(&b, "  finish(R[0], R[1], R[2], R[3], R[4], H[0], H[4], H[6], H[8]);\n}\n");
    if (b.overflow) return -2;
    /* a scene drawn larger than the game's size (MNR_RESOLUTION): programs that read the screen position get it in the
     * game's pixels (wps, in FPD after tex_size) */
    if (rsx_gpu_res_scaled() && strstr(out + body, "wpos")) memcpy(out + wps_slot, " * wps.xy", 9);
    return 0;
}
