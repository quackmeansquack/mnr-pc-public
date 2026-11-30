#ifndef _WIN32
/* MNR_GLSL_TEST=1: while the software renderer draws, translate every distinct vertex/fragment program to GLSL
 * (rsx_glsl.c) and compile it with shaderc to Vulkan 1.2 SPIR-V, the counterpart of rsx_hlsltest.c. Failures are counted and
 * their source and error written to glsl_fail_<n>.txt in the working directory; a summary line is printed every 10 new
 * programs. MNR_GLSL_DEMOTE=1 emits demote instead of discard, MNR_GLSL_TEST_OPT=1 also runs the SPIR-V optimizer.
 * rsx_glsl_try_compile is shared with the offline self-test (tools_glsl_selftest.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <shaderc/shaderc.h>
#include "runtime.h"
#include "rsx_glsl.h"

static shaderc_compiler_t compiler;
static shaderc_compile_options_t opts;
static uint64_t seen[65536]; static int nseen;
static int ok_vs, ok_ps, fail_vs, fail_ps, unsup_vs, unsup_ps, nfail_files;

static uint64_t hash64(const void *p, size_t n, uint64_t h) {
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
static int already(uint64_t h) {
    for (int i = 0; i < nseen; i++) if (seen[i] == h) return 1;
    if (nseen < 65536) seen[nseen++] = h;
    return 0;
}
/* 0 compiled, 1 failed (source + errors in glsl_fail_<n>.txt), -1 no shaderc. ps: fragment else vertex. */
int rsx_glsl_try_compile(const char *src, int ps) {
    if (!compiler) {
        compiler = shaderc_compiler_initialize();
        opts = shaderc_compile_options_initialize();
        if (!compiler || !opts) { compiler = NULL; return -1; }
        shaderc_compile_options_set_target_env(opts, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
        const char *e = getenv("MNR_GLSL_TEST_OPT");
        shaderc_compile_options_set_optimization_level(opts, e && *e == '1' ? shaderc_optimization_level_performance : shaderc_optimization_level_zero);
    }
    shaderc_compilation_result_t r = shaderc_compile_into_spv(compiler, src, strlen(src), ps ? shaderc_fragment_shader : shaderc_vertex_shader,
                                                             ps ? "rsx.frag" : "rsx.vert", "main", opts);
    int fail = shaderc_result_get_compilation_status(r) != shaderc_compilation_status_success;
    if (fail) {
        char name[64]; snprintf(name, sizeof name, "glsl_fail_%d.txt", nfail_files++);
        FILE *f = fopen(name, "w");
        if (f) { fprintf(f, "%s\n/* ---- errors ----\n%s\n*/\n", src, shaderc_result_get_error_message(r)); fclose(f); }
    }
    shaderc_result_release(r);
    return fail;
}

void rsx_glsl_test(const uint32_t (*vp)[4], uint32_t vp_start, const fp_insn_t *fp, int nfp, uint32_t ctl, const uint8_t dims[16]) {
    static char *buf;
    if (!buf) {
        buf = malloc(1 << 20);
        const char *e = getenv("MNR_GLSL_DEMOTE"); if (e && *e == '1') rsx_glsl_set_demote(1);
    }
    uint64_t hv = hash64(&vp_start, 4, hash64(vp[vp_start], 4 * 4 * (512 - vp_start), 1469598103934665603ull) ^ 1);
    if (!already(hv)) {
        uint32_t used;
        int r = rsx_glsl_vp(vp, vp_start, buf, 1 << 20, &used);
        if (r == -1) unsup_vs++;
        else if (r == 0) { if (rsx_glsl_try_compile(buf, 0)) fail_vs++; else ok_vs++; }
        else fail_vs++;   /* buffer full */
    }
    uint64_t hf = 1469598103934665603ull ^ 2;
    for (int i = 0; i < nfp; i++) { fp_insn_t t = fp[i]; memset(t.constant, 0, sizeof t.constant); hf = hash64(&t, sizeof t, hf); }
    hf = hash64(&ctl, 4, hash64(dims, 16, hf));
    if (!already(hf)) {
        int nc;
        int r = rsx_glsl_fp(fp, nfp, ctl, dims, buf, 1 << 20, &nc);
        if (r == -1) unsup_ps++;
        else if (r == 0) { if (rsx_glsl_try_compile(buf, 1)) fail_ps++; else ok_ps++; }
        else fail_ps++;
    }
    static int last = -1;
    int total = ok_vs + ok_ps + fail_vs + fail_ps + unsup_vs + unsup_ps;
    if (last < 0 || total / 10 != last / 10) {   /* (and at the first draw) */
        last = total;
        printf("[glsl] VS ok %d fail %d unsupported %d | PS ok %d fail %d unsupported %d\n", ok_vs, fail_vs, unsup_vs, ok_ps, fail_ps, unsup_ps);
    }
}
#endif /* !_WIN32 */
