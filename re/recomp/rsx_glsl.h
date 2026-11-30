/* RSX program -> GLSL (Vulkan, #version 450) translation (rsx_glsl.c), the counterpart of rsx_hlsl.h. The descriptor/varying
 * interface the emitted shaders expect is documented at the top of rsx_glsl.c. Return 0 on success, -1 unsupported, -2 buffer full. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "rsx_shader.h"

int rsx_glsl_vp(const uint32_t (*words)[4], uint32_t start, char *out, size_t cap, uint32_t *inputs_used);
int rsx_glsl_fp(const fp_insn_t *prog, int n, uint32_t ctl, const uint8_t tex_dims[16], char *out, size_t cap, int *nconst);
/* the same as rsxc_sh_backend_t.vp_source / fp_source take them (fp: rsx_glsl_fp itself) */
int rsx_glsl_vp_source(const uint32_t (*vp)[4], uint32_t start, char *out, size_t cap);
/* fragment KIL / alpha-test discard as "demote;" (GL_EXT_demote_to_helper_invocation: the killed pixel stays a helper, so the
 * derivatives and implicit-LOD samples of its quad stay defined, as in D3D) instead of "discard;". Needs the device feature
 * shaderDemoteToHelperInvocation (Vulkan 1.3); the backend calls this once with 1 when it has it. Default 0. */
void rsx_glsl_set_demote(int on);
