/* Offline self-test of the GLSL emitter (rsx_glsl.c); not part of the game binary.
 *
 * Builds RSX vertex and fragment programs (every opcode the decoders know, all operand/modifier forms, flow control,
 * texture dimensions incl. shadow, depth/colour output modes, res-scaled WPOS, discard and demote), encodes them to
 * the microcode words rsx_shader.c decodes (checking the encode->decode round trip), emits GLSL and compiles it with
 * shaderc (Vulkan 1.2). Exit code 0 = every translatable program compiled. Failures: glsl_fail_<n>.txt in the CWD.
 * MNR_GLSL_TEST_OPT=1 also runs the SPIR-V optimizer; GLSL_SELFTEST_DUMP=<dir> keeps every source.
 *
 *   T=$(mktemp -d); : > $T/build_opts.h
 *   clang -O1 -g -w -fno-pie -I$T -Ire/recomp re/recomp/tools_glsl_selftest.c re/recomp/rsx_glsl.c re/recomp/rsx_glsltest.c \
 *         re/recomp/rsx_shader.c -lshaderc_shared -lm -o $T/glsl_selftest && (cd $T && ./glsl_selftest)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "rsx_glsl.h"
#include "rsx_gpu.h"

/* what the emitter and decoders link against */
uint8_t *guest_mem;
static int g_scaled;
int rsx_gpu_res_scaled(void) { return g_scaled; }
int rsx_glsl_try_compile(const char *src, int ps);   /* rsx_glsltest.c */

static int nprog, nok, nunsup, nfail, nrt_bad;
static char *buf;
static uint32_t rs = 0x1234567;
static uint32_t rnd(uint32_t n) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs % n; }

static void result(const char *name, int rc, int expect, const char *src, int ps) {
    nprog++;
    if (rc != expect) { nfail++; printf("FAIL %s: emitter returned %d, expected %d\n", name, rc, expect); return; }
    if (rc != 0) { nunsup++; return; }
    const char *dump = getenv("GLSL_SELFTEST_DUMP");   /* directory: also write every source as <n>.vert / <n>.frag */
    if (dump) { char fn[512]; snprintf(fn, sizeof fn, "%s/%05d.%s", dump, nprog, ps ? "frag" : "vert"); FILE *f = fopen(fn, "w"); if (f) { fputs(src, f); fclose(f); } }
    int c = rsx_glsl_try_compile(src, ps);
    if (c) { nfail++; printf("FAIL %s: shaderc rejected the %s shader\n", name, ps ? "fragment" : "vertex"); }
    else nok++;
}

/* ------------------------------------------------------------------ vertex program encoder (inverse of vp_decode) */
static uint32_t vsrc(const vp_src_t *s) {
    return s->type | s->index << 2 | (uint32_t)s->swz[3] << 8 | (uint32_t)s->swz[2] << 10 | (uint32_t)s->swz[1] << 12 | (uint32_t)s->swz[0] << 14 | (uint32_t)s->neg << 16;
}
static void vp_enc(const vp_insn_t *I, uint32_t w[4]) {
    uint32_t s0 = vsrc(&I->src[0]), s1 = vsrc(&I->src[1]), s2 = vsrc(&I->src[2]);
    w[0] = I->addr_swz | (uint32_t)I->cond_swz[3] << 2 | (uint32_t)I->cond_swz[2] << 4 | (uint32_t)I->cond_swz[1] << 6 | (uint32_t)I->cond_swz[0] << 8
         | (uint32_t)I->cond << 10 | (uint32_t)I->cond_test << 13 | (uint32_t)(I->cond_update & 1) << 14 | (uint32_t)I->vec_tmp << 15
         | (uint32_t)I->src[0].abs << 21 | (uint32_t)I->src[1].abs << 22 | (uint32_t)I->src[2].abs << 23 | (uint32_t)I->addr_reg << 24
         | (uint32_t)I->cond_reg << 25 | (uint32_t)I->saturate << 26 | (uint32_t)I->vec_result << 30;
    w[1] = (s0 >> 9) | (uint32_t)I->input_index << 8 | (uint32_t)I->const_index << 12 | (uint32_t)I->vec_op << 22 | (uint32_t)I->sca_op << 27;
    w[2] = (s2 >> 11) | s1 << 6 | (s0 & 0x1FF) << 23;
    w[3] = I->end | (uint32_t)I->index_const << 1 | (uint32_t)I->out_reg << 2 | (uint32_t)I->sca_tmp << 7 | (uint32_t)I->vec_mask << 13
         | (uint32_t)I->sca_mask << 17 | (s2 & 0x7FF) << 21;
}
static void vp_rand(vp_insn_t *I, int vec_op, int sca_op) {
    memset(I, 0, sizeof *I);
    I->vec_op = vec_op; I->sca_op = sca_op;
    for (int k = 0; k < 3; k++) {
        vp_src_t *s = &I->src[k];
        s->type = rnd(4); s->index = rnd(64); s->neg = rnd(2); s->abs = rnd(2);
        for (int j = 0; j < 4; j++) s->swz[j] = rnd(4);
    }
    I->const_index = rnd(1024); if (rnd(2)) I->const_index = rnd(468);
    I->input_index = rnd(16); I->index_const = rnd(2); I->addr_reg = rnd(2); I->addr_swz = rnd(4);
    I->vec_tmp = rnd(5) ? rnd(48) : 0x3F; I->sca_tmp = rnd(5) ? rnd(48) : 0x3F;
    I->out_reg = rnd(4) ? rnd(32) : 0x1F; I->vec_result = rnd(2); I->vec_mask = rnd(16); I->sca_mask = rnd(16);
    I->saturate = rnd(2); I->cond_test = rnd(2); I->cond = rnd(8); I->cond_update = rnd(2); I->cond_reg = rnd(2);
    for (int j = 0; j < 4; j++) I->cond_swz[j] = rnd(4);
}
static const int vec_ops[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 31};
static const int sca_ops_ok[] = {0, 1, 2, 3, 4, 5, 6, 7, 13, 14, 15, 16};
static const int sca_ops_unsup[] = {8, 9, 10, 11, 12, 17, 18, 19, 20, 31};

static uint32_t vpw[512][4];
static void vp_run(const char *name, vp_insn_t *ins, int n, int expect) {
    ins[n - 1].end = 1;
    memset(vpw, 0, sizeof vpw);
    for (int i = 0; i < n; i++) {
        vp_enc(&ins[i], vpw[i]);
        vp_insn_t d; vp_decode(vpw[i], &d);
        vp_insn_t e = ins[i]; e.tex_num = e.src[1].index & 3;   /* (tex_num overlaps src1's index bits) */
        if (memcmp(&d, &e, sizeof d)) { nrt_bad++; printf("ROUNDTRIP %s insn %d\n", name, i); }
    }
    uint32_t used = 0;
    int rc = rsx_glsl_vp((const uint32_t (*)[4])vpw, 0, buf, 1 << 20, &used);
    result(name, rc, expect, buf, 0);
}

/* ------------------------------------------------------------------ fragment program encoder (inverse of fp_decode) */
static uint32_t fsrc(const fp_src_t *s, int abs_bit) {
    return s->type | (uint32_t)s->index << 2 | (uint32_t)s->fp16 << 8 | (uint32_t)s->swz[0] << 9 | (uint32_t)s->swz[1] << 11 | (uint32_t)s->swz[2] << 13
         | (uint32_t)s->swz[3] << 15 | (uint32_t)s->neg << 17 | (s->abs ? 1u << abs_bit : 0);
}
static void put_word(uint8_t *p, uint32_t v) { v = v >> 16 | v << 16; p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static int fp_enc(const fp_insn_t *I, uint8_t *o) {   /* returns bytes */
    uint32_t d = I->end | (uint32_t)I->dst << 1 | (uint32_t)I->dst_fp16 << 7 | (uint32_t)I->set_cond << 8
        | (uint32_t)(I->mask >> 3 & 1) << 9 | (uint32_t)(I->mask >> 2 & 1) << 10 | (uint32_t)(I->mask >> 1 & 1) << 11 | (uint32_t)(I->mask & 1) << 12
        | (uint32_t)I->input << 13 | (uint32_t)I->tex << 17 | (uint32_t)I->bx2 << 21 | (uint32_t)I->prec << 22 | (uint32_t)(I->op & 0x3F) << 24
        | (uint32_t)I->no_dest << 30 | (uint32_t)I->saturate << 31;
    uint32_t s0 = fsrc(&I->src[0], 29) | (uint32_t)I->exec_lt << 18 | (uint32_t)I->exec_eq << 19 | (uint32_t)I->exec_gt << 20
        | (uint32_t)I->cond_swz[0] << 21 | (uint32_t)I->cond_swz[1] << 23 | (uint32_t)I->cond_swz[2] << 25 | (uint32_t)I->cond_swz[3] << 27
        | (uint32_t)I->cond_mod_reg << 30 | (uint32_t)I->cond_reg << 31;
    uint32_t s1, s2;
    if (I->op & 0x40) {   /* flow control: offsets and counters in the source words */
        s1 = ((uint32_t)I->else_off & 0x7FFFFFFF) | (uint32_t)I->rep_init << 2 | (uint32_t)I->rep_inc << 10 | (uint32_t)I->rep_count << 19 | 1u << 31;
        s2 = I->end_off;
    } else {
        s1 = fsrc(&I->src[1], 18) | (uint32_t)I->src[0].prec << 19 | (uint32_t)I->src[1].prec << 22 | (uint32_t)I->src[2].prec << 25 | (uint32_t)I->scale << 28;
        s2 = fsrc(&I->src[2], 18) | (uint32_t)I->persp << 31;
    }
    put_word(o, d); put_word(o + 4, s0); put_word(o + 8, s1); put_word(o + 12, s2);
    if (I->has_const && !(I->op & 0x40)) { for (int k = 0; k < 4; k++) { uint32_t v; memcpy(&v, &I->constant[k], 4); put_word(o + 16 + 4 * k, v); } return 32; }
    return 16;
}
static void fp_rand(fp_insn_t *I, int op) {
    memset(I, 0, sizeof *I);
    I->op = op; I->dst = rnd(64); I->dst_fp16 = rnd(2); I->mask = rnd(16); I->no_dest = !rnd(6); I->saturate = rnd(2); I->set_cond = !rnd(4);
    I->input = rnd(16); I->tex = rnd(16); I->bx2 = rnd(2); I->prec = rnd(4); I->scale = rnd(8);
    I->exec_lt = rnd(2); I->exec_eq = rnd(2); I->exec_gt = rnd(2); I->cond_reg = rnd(2); I->cond_mod_reg = rnd(2);
    for (int j = 0; j < 4; j++) I->cond_swz[j] = rnd(4);
    for (int k = 0; k < 3; k++) {
        fp_src_t *s = &I->src[k];
        s->type = rnd(4); s->index = rnd(64); s->fp16 = rnd(2); s->neg = rnd(2); s->abs = rnd(2); s->prec = rnd(8);
        for (int j = 0; j < 4; j++) s->swz[j] = rnd(4);
        if (s->type == 2) I->has_const = 1;
    }
    if (I->has_const) for (int k = 0; k < 4; k++) I->constant[k] = (float)rnd(1000) / 7.0f - 50.0f;
    I->persp = rnd(2);
}
static uint32_t fp_pos(const fp_insn_t *ins, int i) { uint32_t p = 0; for (int k = 0; k < i; k++) p += ins[k].has_const && !(ins[k].op & 0x40) ? 32 : 16; return p; }
static const uint8_t dims_2d[16] = {2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2};
static void fp_run(const char *name, fp_insn_t *ins, int n, uint32_t ctl, const uint8_t dims[16], int expect) {
    static uint8_t bytes[FP_MAX_INSNS * 32 + 64]; static fp_insn_t dec[FP_MAX_INSNS];
    ins[n - 1].end = 1;
    int sz = 0;
    for (int i = 0; i < n; i++) {
        if (ins[i].op & 0x40) {} else { ins[i].has_const = ins[i].src[0].type == 2 || ins[i].src[1].type == 2 || ins[i].src[2].type == 2; if (!ins[i].has_const) memset(ins[i].constant, 0, sizeof ins[i].constant); }
        sz += fp_enc(&ins[i], bytes + sz);
    }
    int nd = fp_decode_buf(bytes, sz, dec, FP_MAX_INSNS);
    if (nd != n) { nrt_bad++; printf("ROUNDTRIP %s: %d insns decoded, %d built\n", name, nd, n); return; }
    for (int i = 0; i < n; i++)
        if (!(ins[i].op & 0x40) && memcmp(&dec[i], &ins[i], sizeof dec[i])) { nrt_bad++; printf("ROUNDTRIP %s insn %d (op %02x)\n", name, i, ins[i].op); break; }
        else if ((ins[i].op & 0x40) && (dec[i].op != ins[i].op || dec[i].end_off != ins[i].end_off)) { nrt_bad++; printf("ROUNDTRIP %s flow insn %d\n", name, i); break; }
    int nc = -1;
    int rc = rsx_glsl_fp(dec, nd, ctl, dims, buf, 1 << 20, &nc);
    if (rc == 0) { int want = 0; for (int i = 0; i < nd; i++) want += dec[i].has_const; if (nc != want) { nfail++; printf("FAIL %s: nconst %d, expected %d\n", name, nc, want); } }
    result(name, rc, expect, buf, 1);
}
static const int fp_ops[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14,
    0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E,
    0x2F, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F};
static const uint8_t dim_choices[] = {0, 1, 2, 3, 6, 0x80, 0x82, 0x83, 0x86};

static void fp_flow_tests(void) {
    fp_insn_t p[16];
    char name[64];
    for (int variant = 0; variant < 6; variant++) {
        int n = 0;
        memset(p, 0, sizeof p);
        /* IFE (cond) [body] ELSE [body] ENDIF; MOV out */
        fp_rand(&p[n], 0x02); n++;
        fp_rand(&p[n], 0x42); p[n].else_off = 0; p[n].end_off = 0; int ife = n++;
        fp_rand(&p[n], 0x17); p[n].tex = 1; n++;
        int els = n; fp_rand(&p[n], 0x04); n++;
        fp_rand(&p[n], 0x12); n++;
        int endi = n; fp_rand(&p[n], 0x01); n++;
        if (variant & 1) els = endi;   /* no else */
        for (int i = 0; i < n; i++) if (!(p[i].op & 0x40)) p[i].has_const = p[i].src[0].type == 2 || p[i].src[1].type == 2 || p[i].src[2].type == 2;
        p[ife].else_off = fp_pos(p, els) / 4; p[ife].end_off = fp_pos(p, endi) / 4;
        if (variant >= 4) { p[ife].end_off = fp_pos(p, n) / 4 + 8; }   /* ends past the program */
        snprintf(name, sizeof name, "flow IFE %d", variant);
        fp_run(name, p, n, variant & 2 ? 0x40 : 0, dims_2d, 0);
    }
    for (int op = 0x43; op <= 0x44; op++) {   /* LOOP / REP with BRK and RET inside */
        int n = 0;
        memset(p, 0, sizeof p);
        fp_rand(&p[n], op); p[n].rep_count = 1 + rnd(8); p[n].rep_init = rnd(255); p[n].rep_inc = rnd(255); int lp = n++;
        fp_rand(&p[n], 0x03); n++;
        fp_rand(&p[n], 0x40); n++;   /* BRK */
        fp_rand(&p[n], 0x45); n++;   /* RET */
        int endl = n; fp_rand(&p[n], 0x01); n++;
        for (int i = 0; i < n; i++) if (!(p[i].op & 0x40)) p[i].has_const = p[i].src[0].type == 2 || p[i].src[1].type == 2 || p[i].src[2].type == 2;
        p[lp].end_off = fp_pos(p, endl) / 4;
        snprintf(name, sizeof name, "flow %s", op == 0x43 ? "LOOP" : "REP");
        fp_run(name, p, n, 0x40, dims_2d, 0);
    }
    {   /* nested: IFE inside LOOP inside IFE */
        int n = 0;
        memset(p, 0, sizeof p);
        fp_rand(&p[n], 0x42); int a = n++;
        fp_rand(&p[n], 0x43); p[n].rep_count = 3; int l = n++;
        fp_rand(&p[n], 0x42); int c = n++;
        fp_rand(&p[n], 0x18); p[n].tex = 2; n++;
        int c_else = n; fp_rand(&p[n], 0x02); n++;
        int c_end = n; fp_rand(&p[n], 0x40); n++;
        int l_end = n; fp_rand(&p[n], 0x03); n++;
        int a_end = n; fp_rand(&p[n], 0x01); n++;
        for (int i = 0; i < n; i++) if (!(p[i].op & 0x40)) p[i].has_const = p[i].src[0].type == 2 || p[i].src[1].type == 2 || p[i].src[2].type == 2;
        p[c].else_off = fp_pos(p, c_else) / 4; p[c].end_off = fp_pos(p, c_end) / 4;
        p[l].end_off = fp_pos(p, l_end) / 4; p[a].else_off = fp_pos(p, a_end) / 4; p[a].end_off = fp_pos(p, a_end) / 4;
        fp_run("flow nested", p, n, 0x4E, dims_2d, 0);
    }
    {   /* CAL: unsupported */
        int n = 0; memset(p, 0, sizeof p);
        fp_rand(&p[n], 0x41); n++; fp_rand(&p[n], 0x01); n++;
        fp_run("CAL", p, n, 0, dims_2d, -1);
    }
    {   /* 17 nested IFE: unsupported */
        fp_insn_t q[40]; int n = 0; memset(q, 0, sizeof q);
        for (int i = 0; i < 17; i++) { fp_rand(&q[n], 0x42); q[n].end_off = 100; n++; }
        fp_rand(&q[n], 0x01); n++;
        fp_run("IFE depth 17", q, n, 0, dims_2d, -1);
    }
}

/* ------------------------------------------------------------------ tests */
int main(void) {
    buf = malloc(1 << 20);
    static uint8_t gm[16]; guest_mem = gm;
    for (int demote = 0; demote < 2; demote++) {
        rsx_glsl_set_demote(demote);
        char name[96];
        vp_insn_t p[48];
        /* every vector op and every supported scalar op, three random operand/modifier variants each */
        for (unsigned a = 0; a < sizeof vec_ops / sizeof *vec_ops; a++)
            for (int v = 0; v < 6; v++) { vp_rand(&p[0], vec_ops[a], 0); snprintf(name, sizeof name, "vp vec_op %d v%d", vec_ops[a], v); vp_run(name, p, 1, 0); }
        for (unsigned a = 0; a < sizeof sca_ops_ok / sizeof *sca_ops_ok; a++)
            for (int v = 0; v < 6; v++) { vp_rand(&p[0], 0, sca_ops_ok[a]); snprintf(name, sizeof name, "vp sca_op %d v%d", sca_ops_ok[a], v); vp_run(name, p, 1, 0); }
        for (unsigned a = 0; a < sizeof sca_ops_unsup / sizeof *sca_ops_unsup; a++) {
            vp_rand(&p[0], 1, sca_ops_unsup[a]); snprintf(name, sizeof name, "vp sca_op %d (unsupported)", sca_ops_unsup[a]); vp_run(name, p, 1, -1);
        }
        for (int v = 0; v < 400; v++) {   /* vector + scalar in one instruction, programs of several */
            int n = 1 + rnd(40);
            for (int i = 0; i < n; i++) vp_rand(&p[i], vec_ops[rnd(sizeof vec_ops / sizeof *vec_ops)], sca_ops_ok[rnd(sizeof sca_ops_ok / sizeof *sca_ops_ok)]);
            snprintf(name, sizeof name, "vp random %d", v); vp_run(name, p, n, 0);
        }
        {   /* no input used, no instruction ending early: still a valid shader */
            vp_rand(&p[0], 1, 0); for (int k = 0; k < 3; k++) p[0].src[k].type = 1; vp_run("vp no inputs", p, 1, 0);
        }
        {   /* the output buffer too small */
            vp_rand(&p[0], 1, 0); p[0].end = 1; memset(vpw, 0, sizeof vpw); vp_enc(&p[0], vpw[0]);
            int rc = rsx_glsl_vp((const uint32_t (*)[4])vpw, 0, buf, 200, NULL); nprog++; if (rc != -2) { nfail++; printf("FAIL vp small buffer: %d\n", rc); } else nunsup++;
        }

        fp_insn_t f[48];
        for (unsigned a = 0; a < sizeof fp_ops / sizeof *fp_ops; a++)
            for (int v = 0; v < 6; v++) {
                fp_rand(&f[0], fp_ops[a]);
                uint8_t dims[16]; for (int u = 0; u < 16; u++) dims[u] = dim_choices[rnd(sizeof dim_choices)];
                snprintf(name, sizeof name, "fp op %02x v%d", fp_ops[a], v);
                fp_run(name, f, 1, rnd(2) ? 0x40 : 0x4E, dims, 0);
            }
        for (int in = 0; in < 16; in++)   /* every input register through MOV and a texture op */
            for (int op = 0; op < 2; op++) {
                fp_rand(&f[0], op ? 0x17 : 0x01); f[0].input = in; f[0].src[0].type = 1; f[0].src[1].type = 0; f[0].tex = in;
                snprintf(name, sizeof name, "fp input %d op %d", in, op); fp_run(name, f, 1, 0x40, dims_2d, 0);
            }
        for (int d = 0; d < (int)sizeof dim_choices; d++)   /* each texture op on each dimension, projected / lod / bias */
            for (int op = 0; op < 5; op++) {
                static const int tops[5] = {0x17, 0x18, 0x19, 0x2F, 0x31};
                uint8_t dims[16]; memset(dims, dim_choices[d], 16);
                int n = 0;
                fp_rand(&f[n], tops[op]); f[n].tex = d; n++;
                fp_rand(&f[n], tops[(op + 1) % 5]); f[n].tex = 15; n++;
                snprintf(name, sizeof name, "fp tex op %02x dims %02x", tops[op], dim_choices[d]); fp_run(name, f, n, 0, dims, 0);
            }
        for (int v = 0; v < 600; v++) {
            int n = 1 + rnd(40);
            static fp_insn_t big[48];
            uint8_t dims[16]; for (int u = 0; u < 16; u++) dims[u] = dim_choices[rnd(sizeof dim_choices)];
            for (int i = 0; i < n; i++) fp_rand(&big[i], fp_ops[rnd(sizeof fp_ops / sizeof *fp_ops)]);
            static const uint32_t ctls[] = {0, 0x40, 0x0E, 0x4E, 0x02, 0x44, 0x2000};
            snprintf(name, sizeof name, "fp random %d", v); fp_run(name, big, n, ctls[rnd(sizeof ctls / sizeof *ctls)], dims, 0);
        }
        {   /* a long program (the avatar outline shader runs past 512 instructions) */
            static fp_insn_t big[FP_MAX_INSNS]; int n = 1500;
            for (int i = 0; i < n; i++) fp_rand(&big[i], fp_ops[rnd(sizeof fp_ops / sizeof *fp_ops)]);
            fp_run("fp 1500 insns", big, n, 0x40, dims_2d, 0);
        }
        fp_flow_tests();
        {   /* res-scaled WPOS: only programs reading WPOS get the scale */
            fp_insn_t w[2]; memset(w, 0, sizeof w);
            fp_rand(&w[0], 0x01); w[0].input = 0; w[0].src[0].type = 1; fp_rand(&w[1], 0x01); w[1].src[0].type = 0;
            for (int sc = 0; sc < 2; sc++) {
                g_scaled = sc;
                fp_run(sc ? "fp wpos scaled" : "fp wpos", w, 2, 0x40, dims_2d, 0);
                int has = strstr(buf, " * wps.xy") != NULL;
                nprog++; if (has != sc) { nfail++; printf("FAIL wpos scale: scaled %d, source has it %d\n", sc, has); } else nok++;
            }
            fp_insn_t u[1]; memset(u, 0, sizeof u); fp_rand(&u[0], 0x01); u[0].src[0].type = 0;   /* (a program that does not read WPOS) */
            g_scaled = 1; fp_run("fp no wpos scaled", u, 1, 0x40, dims_2d, 0);
            nprog++; if (strstr(buf, " * wps.xy")) { nfail++; printf("FAIL wpos scale: unused WPOS got the scale\n"); } else nok++;
            g_scaled = 0;
        }
        {   /* the output buffer too small */
            fp_insn_t u[1]; memset(u, 0, sizeof u); fp_rand(&u[0], 0x01); u[0].end = 1;
            int rc = rsx_glsl_fp(u, 1, 0, dims_2d, buf, 300, NULL); nprog++; if (rc != -2) { nfail++; printf("FAIL fp small buffer: %d\n", rc); } else nunsup++;
        }
        printf("demote %d done: %d programs so far\n", demote, nprog);
    }
    printf("glsl selftest: %d programs: %d compiled ok, %d expected-unsupported/overflow, %d FAILED, %d round-trip mismatches\n", nprog, nok, nunsup, nfail, nrt_bad);
    return nfail || nrt_bad ? 1 : 0;
}
