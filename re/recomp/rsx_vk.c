/* Linux only; Windows: rsx_d3d.c */
#ifndef _WIN32
/* Vulkan backend for the RSX (rsx_gpu.h), the Linux counterpart of rsx_d3d.c, which is its behavioural spec: the same
 * surface cache (RSX colour/depth surfaces as GPU images keyed by guest address, loaded from guest memory when new or
 * CPU-written, written back at syncs, range flushes and when read as textures or vertices, oldest-drawn first), the
 * same texture cache with its safety net, the same draw path. Programs are translated to GLSL (rsx_glsl.c) and compiled
 * to SPIR-V on the shader cache's workers (rsx_gpu_common.c); vertex shaders fetch the raw big-endian vertex bytes from
 * a storage buffer, so pipelines have no vertex input state. Device, memory, submission, rings, swap chain: rsx_vk_dev.c.
 *
 * Differences from the D3D backend: every image stays in VK_IMAGE_LAYOUT_GENERAL (one global barrier between passes
 * that wrote and whatever follows); render passes (dynamic rendering) last until the targets change or a transfer is
 * needed; texture uploads and write-backs happen before the draw's render pass begins. The lazy write-back's fault
 * handler is a signal handler (it hands the work to the RSX thread, below), so the RSX thread writes protected surfaces
 * back before it touches their pages itself (lazy_touch) instead of faulting; surfaces written back eagerly at a sync
 * are batched into one GPU round trip; depth surfaces are read back by a compute shader (rb_record); pipelines the
 * pipeline cache doesn't have are created on worker threads (pipe_get); the colour-grading LUT is copied into its 3D
 * texture on the GPU by image copies plus a swizzled view rather than a compute shader (tex3d_gpu). MNR_RESOLUTION /
 * MNR_RES_SCALE as in D3D: the main scene's 1280x720 / 2560x720 targets get larger images (pw x ph), viewports, scissors
 * and clears are scaled, fragment programs reading WPOS get wps, loads are stretched (surf_update) and write-backs
 * resampled to the game's size (rsxc_surf_write). Presentation, FXAA and the text-entry and HUD overlays:
 * rsx_vk_present.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <execinfo.h>
#include "plat.h"
#include "runtime.h"
#include "host.h"
#include "rsx.h"
#include "rsx_shader.h"
#include "rsx_glsl.h"
#include "rsx_tex.h"
#include "rsx_gpu.h"
#include "rsx_vk.h"
#define REG(m) rsx_reg(0, (m))
static inline float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static int ready;
static char *src_buf;
static vkring_t vring;   /* vertex bytes (binding 2, the whole buffer) */
static vkring_t sring;   /* constants, element indices (the index buffer), upload staging */
static VkDeviceSize ubo_al;
static int gpu_ok(void) { return ready && !vk_lost; }

/* ------------------------------------------------------------------ shaders (rsxc_sh backend: GLSL -> SPIR-V modules) */
typedef rsxc_shader_t shader_t;   /* vs / ps: VkShaderModule */
static int vks_vp_source(const uint32_t (*vp)[4], uint32_t start, char *out, size_t cap) { return rsx_glsl_vp_source(vp, start, out, cap); }
static int vks_cached(const char *src, int ps) { return vk_spirv_cached(src, ps); }
static int vks_compile(const char *src, int ps) { size_t n; int built = 0; uint32_t *c = vk_spirv(src, ps, &n, 0, &built); free(c); return c && built; }
static int vks_build(shader_t *s, const char *src, int ps) {   /* (worker threads: vkCreateShaderModule is free-threaded) */
    size_t n; uint32_t *c = vk_spirv(src, ps, &n, 0, NULL);
    if (!c) return 0;
    VkShaderModule m = vk_module(c, n); free(c);
    if (!m) return 0;
    if (ps) s->ps = (void *)m; else s->vs = (void *)m;
    return 1;
}
static const rsxc_sh_backend_t vk_sh = {"vk", vks_vp_source, rsx_glsl_fp, vks_cached, vks_compile, vks_build};
void rsx_gpu_sh_offline(void) {   /* (the shaders depend on what the driver can do: a device, without a window) */
    if (vk_create(NULL, 1)) return;
    rsx_glsl_set_demote(vk.demote); rsxc_sh_register(&vk_sh);
}
static VkShaderModule build_here(shader_t *s, int ps) {   /* compile in the draw (async off or in the disk cache) */
    if (!vks_build(s, src_buf, ps)) { s->bad = 1; return VK_NULL_HANDLE; }
    return (VkShaderModule)(ps ? s->ps : s->vs);
}
static VkShaderModule get_vs(void) {
    static uint32_t last_gen = 0xFFFFFFFF, last_start; static VkShaderModule last_vs;
    uint32_t start = REG(0x1EA0) & 511, end = start;
    if (rsx_vp_gen_pub == last_gen && start == last_start && last_vs) return last_vs;
    last_gen = rsx_vp_gen_pub; last_start = start; last_vs = VK_NULL_HANDLE;
    while (end < 511 && !(rsx_vp[end][3] & 1)) end++;
    shader_t *s = rsxc_shader_slot(rsxc_vp_key(start, end));
    if (!s) return VK_NULL_HANDLE;
    if (!rsxc_sh_ready(s)) { last_gen = 0xFFFFFFFF; rsxc_sh_skip = 1; return VK_NULL_HANDLE; }
    if (s->bad) return VK_NULL_HANDLE;
    if (s->vs) return last_vs = (VkShaderModule)s->vs;
    if (rsx_glsl_vp_source((const uint32_t (*)[4])rsx_vp, start, src_buf, 1 << 20)) { s->bad = 1; return VK_NULL_HANDLE; }
    rsxc_sh_list_vp(start, end);
    if (rsxc_sh_submit(s, 0, src_buf)) { last_gen = 0xFFFFFFFF; if (!rsxc_sh_ready(s)) { rsxc_sh_skip = 1; return VK_NULL_HANDLE; } return s->bad ? VK_NULL_HANDLE : (last_vs = (VkShaderModule)s->vs); }
    return last_vs = build_here(s, 0);
}
static VkShaderModule get_ps(uint32_t fp_addr, const fp_insn_t *prog, int n, uint32_t ctl, const uint8_t dims[16], int *nconst) {
    shader_t *s = rsxc_shader_slot(rsxc_fp_key(fp_addr, prog, n, ctl, dims));
    if (!s) return VK_NULL_HANDLE;
    if (!rsxc_sh_ready(s)) { rsxc_sh_skip = 1; return VK_NULL_HANDLE; }
    if (s->bad) return VK_NULL_HANDLE;
    if (s->ps) { *nconst = s->nconst; return (VkShaderModule)s->ps; }
    if (rsx_glsl_fp(prog, n, ctl, dims, src_buf, 1 << 20, &s->nconst)) { s->bad = 1; return VK_NULL_HANDLE; }
    rsxc_sh_list_fp(fp_addr, prog, n, ctl, dims);
    *nconst = s->nconst;
    if (rsxc_sh_submit(s, 1, src_buf)) { if (!rsxc_sh_ready(s)) { rsxc_sh_skip = 1; return VK_NULL_HANDLE; } return s->bad ? VK_NULL_HANDLE : (VkShaderModule)s->ps; }
    return build_here(s, 1);
}

/* ------------------------------------------------------------------ staging (uploads into images) */
typedef struct { uint8_t *p; VkBuffer buf; VkDeviceSize off; } stage_t;
static uint64_t st_stage_bytes;
static int stage(uint32_t n, stage_t *st) {   /* n bytes to copy from: the ring, or a temporary buffer for big ones */
    st_stage_bytes += n;
    VkDeviceSize off;
    uint8_t *p = vkr_alloc(&sring, n, 16, &off);
    if (p) { st->p = p; st->buf = sring.b.buf; st->off = off; return 1; }
    vkbuf_t tb;
    if (!vkb_create(&tb, n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)) return 0;
    st->p = tb.mem.map; st->buf = tb.buf; st->off = 0;
    vkb_destroy(&tb);   /* (freed once this command buffer is done) */
    return 1;
}
uint8_t *vk_stage(uint32_t n, VkBuffer *buf, VkDeviceSize *off) {   /* (rsx_vk.h: rsx_vk_present.c's uploads) */
    stage_t st;
    if (!stage(n, &st)) return NULL;
    *buf = st.buf; *off = st.off;
    return st.p;
}
static uint64_t img_tag(const vkimg_t *im, int kind) { return (uint64_t)im->w << 48 | (uint64_t)im->h << 32 | (uint64_t)im->fmt << 8 | (uint64_t)kind | (im->aspect != VK_IMAGE_ASPECT_COLOR_BIT); }
static void copy_in(const vkimg_t *im, const stage_t *st, const VkBufferImageCopy *r, uint32_t n) {
    vk_xfer();
    vk_span_begin(img_tag(im, VK_TAG_COPY_IN));
    vkCmdCopyBufferToImage(vk_cb, st->buf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, r);
    vk_span_end();
    vk_wrote();
}

/* ------------------------------------------------------------------ surfaces */
typedef struct {
    uint32_t addr, rsx_fmt, depth, w, h, pitch, aa_x, aa_y, swizzled;   /* w, h in samples */
    vkimg_t im; int rgba8;
    uint64_t guest_gen;   /* guest page generation already reflected in the image */
    int gpu_dirty;        /* rendered since the last write-back */
    uint32_t dirty_h;     /* rows drawn since the last write-back (rsx_d3d.c surf_t) */
    uint64_t last_use;
    uint32_t draw_seq;    /* bumped for every draw into it */
    uint64_t drawn_at;    /* draw_clock when last rendered to: overlapping surfaces are written back oldest first */
    long drawn_scan;
    uint64_t dirty_gen;   /* its memory's generation at its first draw each frame (surf_drawn) */
    long drawn_flip;
    vkimg_t fb;           /* copy for draws that sample their own target */
    uint32_t pw, ph;      /* image size: w, h, or larger for the main scene at a higher resolution (MNR_RESOLUTION, res_scale) */
    uint64_t uid;         /* identity for the render-pass key (pointers get reused) */
    uint32_t ver;         /* contents version: + 1 on every change (the sync's batched read-back checks it) */
    int rb_ok; uint32_t rb_ver; VkDeviceSize rb_off;   /* read back in the current sync batch */
    int prot;             /* its guest pages are no-access until something touches them (lazy write-back) */
    rsxc_edges_t edges;   /* its own bytes on the pages it shares with other data */
    int read_back;        /* something read its own bytes in memory (lazy_service_page) */
    int lazy_hits;        /* consecutive syncs after which the CPU touched it: written back eagerly then */
} surf_t;
#define NSURF 128
static surf_t surfs[NSURF]; static uint32_t surf_epoch = 1;   /* surf_epoch: counts the surfaces made (surf_find) */
/* Which surfaces may be gpu_dirty (a bit is set with the flag, and dropped when a look finds the flag gone): every draw and
 * texture asks, and walking all of surfs for the few there are was 5% of the RSX thread. */
static uint64_t sd_mask[(NSURF + 63) / 64];
#define SURF_SET_DIRTY(s) do { (s)->gpu_dirty = 1; sd_mask[((s) - surfs) >> 6] |= 1ull << (((s) - surfs) & 63); } while (0)
static int surf_dirty_list(surf_t **out) {   /* in slot order */
    int n = 0;
    for (int w = 0; w < (NSURF + 63) / 64; w++) for (uint64_t m = sd_mask[w]; m; m &= m - 1) {
        surf_t *s = &surfs[w * 64 + __builtin_ctzll(m)];
        if (s->im.img && s->gpu_dirty) out[n++] = s; else sd_mask[w] &= ~(m & -m);
    }
    return n;
}
static uint64_t use_clock, draw_clock, uid_clock;
static int wb_sort(surf_t **v, int n) {
    for (int i = 1; i < n; i++) { surf_t *x = v[i]; int j = i - 1; while (j >= 0 && v[j]->drawn_at > x->drawn_at) { v[j + 1] = v[j]; j--; } v[j + 1] = x; }
    return n;
}
static VkFormat color_vk(uint32_t f) {
    switch (rsxc_color_format(f)) {
    case RSXC_FMT_R8: return VK_FORMAT_R8_UNORM;
    case RSXC_FMT_RG8: return VK_FORMAT_R8G8_UNORM;
    case RSXC_FMT_RGBA16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case RSXC_FMT_RGBA32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case RSXC_FMT_R32F: return VK_FORMAT_R32_SFLOAT;
    default: return VK_FORMAT_R8G8B8A8_UNORM;
    }
}
static uint32_t surf_bytes(const surf_t *s) { return rsxc_surf_bytes(s->depth, s->rsx_fmt, s->w, s->h, s->pitch, s->swizzled); }
static uint32_t surf_dirty_rows(const surf_t *s) { return !rsxc_dirty_rows_on() || s->swizzled || !s->dirty_h || s->dirty_h > s->h ? s->h : s->dirty_h; }
static uint32_t surf_dirty_bytes(const surf_t *s) { return s->swizzled ? surf_bytes(s) : s->pitch * surf_dirty_rows(s); }
static rsxc_surf_desc_t surf_desc(const surf_t *s) { rsxc_surf_desc_t d = {s->addr, s->rsx_fmt, s->depth, s->w, s->h, s->pitch, s->swizzled}; return d; }
static uint32_t host_bpp(const surf_t *s) {   /* bytes per texel of the image as copied to / from a buffer (depth: packed D24S8 / u16) */
    if (s->depth) return s->rsx_fmt == 1 ? 2 : 4;
    switch (s->im.fmt) { case VK_FORMAT_R8_UNORM: return 1; case VK_FORMAT_R8G8_UNORM: return 2; case VK_FORMAT_R16G16B16A16_SFLOAT: return 8;
                         case VK_FORMAT_R32G32B32A32_SFLOAT: return 16; default: return 4; }
}

/* image rows y0..y1, columns 0..w of host texels (rsxc_surf_read's layout, w texels a row) into the image */
static int surf_load_why;
static void surf_copy_rows(surf_t *s, uint32_t w, uint32_t y0, uint32_t y1, const void *buf, uint32_t bpp) {
    uint32_t rows = y1 - y0, n = w * rows;
    VkBufferImageCopy r[2] = {{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, (int32_t)y0, 0}, {w, rows, 1}}};
    int nr = 1; stage_t st;
    if (!s->depth || s->rsx_fmt == 1) {   /* colour, Z16: as is */
        if (!stage(n * bpp, &st)) return;
        memcpy(st.p, buf, (size_t)n * bpp);
        r[0].bufferOffset = st.off;
        if (s->depth) r[0].imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    } else {   /* Z24S8: depth (24 bits, or a float on D32S8) and stencil bytes are copied separately */
        uint32_t sa = (n * 4 + 15) & ~15u;
        if (!stage(sa + n, &st)) return;
        const uint32_t *v = buf; uint8_t *sb = st.p + sa;
        if (s->im.fmt == VK_FORMAT_D24_UNORM_S8_UINT) for (uint32_t i = 0; i < n; i++) { uint32_t x = v[i]; memcpy(st.p + 4 * i, &x, 4); sb[i] = (uint8_t)(x >> 24); }
        else for (uint32_t i = 0; i < n; i++) { float f = (float)(v[i] & 0xFFFFFF) / 16777215.0f; memcpy(st.p + 4 * i, &f, 4); sb[i] = (uint8_t)(v[i] >> 24); }
        r[0].bufferOffset = st.off; r[0].imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        r[1] = r[0]; r[1].bufferOffset = st.off + sa; r[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT; nr = 2;
    }
    copy_in(&s->im, &st, r, (uint32_t)nr);
}
/* A surface drawn larger than the game's size (MNR_RESOLUTION) loaded from guest memory: colour rows are stretched
 * smoothly on the GPU (copied into a game-size image, then blitted with linear filtering; nearest made 1.5x uneven and
 * blocky, rsx_d3d.c surf_upscale_gpu). The rows just outside the loaded ones get copies of the edge rows, so the
 * filter doesn't reach into stale ones. */
static int surf_upscale_gpu(surf_t *s, uint32_t y0, uint32_t y1, const void *buf, uint32_t bpp) {
    static vkimg_t tmp[4]; static int next;
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if (y1 <= y0 || !vk_format_has(s->im.fmt, need)) return 0;
    int k = 0; while (k < 4 && !(tmp[k].img && tmp[k].w == s->w && tmp[k].h == s->h && tmp[k].fmt == s->im.fmt)) k++;
    if (k == 4) {
        k = next++ & 3;
        vki_destroy(&tmp[k]);
        if (!vki_create(&tmp[k], s->im.fmt, s->w, s->h, 1, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return 0;
    }
    uint32_t rows = y1 - y0, rb = s->w * bpp;
    stage_t st;
    if (!stage(rows * rb, &st)) return 0;
    memcpy(st.p, buf, (size_t)rows * rb);
    VkBufferImageCopy r[3] = {{st.off, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, (int32_t)y0, 0}, {s->w, rows, 1}}};
    uint32_t nr = 1;
    if (y0 > 0) { r[nr] = r[0]; r[nr].imageOffset.y = (int32_t)y0 - 1; r[nr].imageExtent.height = 1; nr++; }
    if (y1 < s->h) { r[nr] = r[0]; r[nr].bufferOffset = st.off + (VkDeviceSize)(rows - 1) * rb; r[nr].imageOffset.y = (int32_t)y1; r[nr].imageExtent.height = 1; nr++; }
    copy_in(&tmp[k], &st, r, nr);
    uint32_t py0 = (uint32_t)((uint64_t)y0 * s->ph / s->h), py1 = y1 == s->h ? s->ph : (uint32_t)((uint64_t)y1 * s->ph / s->h);
    if (py1 <= py0) return 1;
    vk_xfer();
    VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, (int32_t)y0, 0}, {(int32_t)s->w, (int32_t)y1, 1}},
                      {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, (int32_t)py0, 0}, {(int32_t)s->pw, (int32_t)py1, 1}}};
    vkCmdBlitImage(vk_cb, tmp[k].img, VK_IMAGE_LAYOUT_GENERAL, s->im.img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
    vk_wrote();
    return 1;
}
/* rows y0..y1 of the game-size image in buf (rsxc_surf_read's layout) into the image (stretched when the image is
 * larger: smoothly on the GPU for colour, nearest for depth and anything the GPU path can't take; rsx_d3d.c) */
static void surf_update(surf_t *s, uint32_t y0, uint32_t y1, const void *buf, uint32_t bpp) {
    s->ver++;
    if (s->pw == s->w && s->ph == s->h) { surf_copy_rows(s, s->w, y0, y1, buf, bpp); return; }
    if (!s->depth && surf_upscale_gpu(s, y0, y1, buf, bpp)) return;
    uint32_t py0 = (uint32_t)((uint64_t)y0 * s->ph / s->h), py1 = (uint32_t)(((uint64_t)y1 * s->ph + s->h - 1) / s->h);
    if (py1 > s->ph) py1 = s->ph;
    if (py1 <= py0) return;
    uint8_t *o = malloc((size_t)s->pw * (py1 - py0) * bpp); uint32_t *xs = malloc(4 * s->pw);
    if (!o || !xs) { free(o); free(xs); return; }
    for (uint32_t x = 0; x < s->pw; x++) xs[x] = (uint32_t)((uint64_t)x * s->w / s->pw) * bpp;
    for (uint32_t py = py0; py < py1; py++) {
        uint32_t y = (uint32_t)((uint64_t)py * s->h / s->ph); if (y < y0) y = y0; if (y >= y1) y = y1 - 1;
        const uint8_t *r = (const uint8_t *)buf + (size_t)(y - y0) * s->w * bpp; uint8_t *p = o + (size_t)(py - py0) * s->pw * bpp;
        if (bpp == 4) for (uint32_t x = 0; x < s->pw; x++) memcpy(p + 4 * x, r + xs[x], 4);
        else for (uint32_t x = 0; x < s->pw; x++) memcpy(p + bpp * x, r + xs[x], bpp);
    }
    surf_copy_rows(s, s->pw, py0, py1, o, bpp);
    free(o); free(xs);
}
static void surf_unprotect(surf_t *s); static uint64_t surf_gen(surf_t *s, uint32_t lo, uint32_t size, int now);
static int lazy_touch(uint32_t addr, uint32_t size);
static void surf_load_rows(surf_t *s, uint32_t y0, uint32_t y1) {
    surf_unprotect(s);
    lazy_touch(s->addr, surf_bytes(s));   /* (protected surfaces sharing its pages) */
    s->guest_gen = rsx_range_gen_now(s->addr, surf_bytes(s));   /* (before the read: a later write is seen as newer) */
    uint32_t n = s->w * (y1 - y0);
    rsx_gpu_ld_count[surf_load_why]++; rsx_gpu_ld_pixels += n;
    if (ENVFLAG("MNR_D3D_WBLOG")) printf("[vk] flip %ld load(%s) 0x%08x %ux%u fmt %u%s\n", rsx_flips, surf_load_why == 0 ? "new" : surf_load_why == 1 ? "cpu" : "range", s->addr, s->w, s->h, s->rsx_fmt, s->depth ? " depth" : "");
    rsxc_surf_desc_t d = surf_desc(s); uint32_t bpp;
    void *buf = rsxc_surf_read(&d, y0, y1, s->rgba8, &bpp);
    surf_update(s, y0, y1, buf, bpp);
    free(buf);
    rsxc_edges_take(&s->edges, s->addr, surf_bytes(s));
}
static void surf_load(surf_t *s) { surf_load_rows(s, 0, s->h); }

/* ---- write-back: copy to a host buffer, wait, convert into guest memory */
static int wb_why;   /* the cause of the next write-back (rsx_gpu_wb_why) */
/* Depth surfaces are read back by a compute shader that packs each texel into one 32-bit word (Z24S8: depth | stencil
 * << 24, Z16: the 16-bit value) instead of copying the depth and stencil aspects to a buffer: on the RTX 4090
 * vkCmdCopyImageToBuffer of a 256x256 D24S8 image's two aspects took 1.5 ms of GPU time (the opening race read one back
 * every frame). The result was bit-identical to the copies (Z24S8, ~900 write-backs of the opening race compared).
 * MNR_VK_DEPTH_COPY=1: the copy path. */
static VkPipeline dpack_pipe[2]; static VkPipelineLayout dpack_pl; static VkSampler dpack_smp;
static int dpack_on(const surf_t *s) {
    return s->depth && dpack_pipe[s->rsx_fmt == 1] && (s->rsx_fmt == 1 || s->im.sview) && !ENVFLAG("MNR_VK_DEPTH_COPY");
}
static VkDeviceSize rb_bytes(const surf_t *s) {
    VkDeviceSize n = (VkDeviceSize)s->pw * s->ph;   /* (the image's texels: rsxc_surf_write resamples a larger one) */
    if (dpack_on(s)) return n * 4;
    return s->depth && s->rsx_fmt != 1 ? ((n * 4 + 15) & ~(VkDeviceSize)15) + n : n * host_bpp(s);
}
static void rb_record(const surf_t *s, VkBuffer buf, VkDeviceSize off) {   /* (after vk_xfer) */
    if (dpack_on(s)) {
        int z16 = s->rsx_fmt == 1;
        VkDescriptorImageInfo di[2] = {{dpack_smp, s->im.view, VK_IMAGE_LAYOUT_GENERAL}, {dpack_smp, s->im.sview, VK_IMAGE_LAYOUT_GENERAL}};
        VkDescriptorBufferInfo bi = {buf, off, (VkDeviceSize)s->pw * s->ph * 4};
        VkWriteDescriptorSet w[3] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &di[0], NULL, NULL},
                                     {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi, NULL},
                                     {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &di[1], NULL, NULL}};
        vkCmdBindPipeline(vk_cb, VK_PIPELINE_BIND_POINT_COMPUTE, dpack_pipe[z16]);
        vk.PushDescriptorSet(vk_cb, VK_PIPELINE_BIND_POINT_COMPUTE, dpack_pl, 0, z16 ? 2 : 3, w);
        uint32_t pc[2] = {s->pw, s->ph};
        vkCmdPushConstants(vk_cb, dpack_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
        vkCmdDispatch(vk_cb, (s->pw + 7) / 8, (s->ph + 7) / 8, 1);
        return;
    }
    VkBufferImageCopy r[2] = {{off, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {s->pw, s->ph, 1}}};
    int nr = 1;
    if (s->depth) {
        r[0].imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        if (s->rsx_fmt != 1) { r[1] = r[0]; r[1].bufferOffset = off + (((VkDeviceSize)s->pw * s->ph * 4 + 15) & ~(VkDeviceSize)15); r[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT; nr = 2; }
    }
    vkCmdCopyImageToBuffer(vk_cb, s->im.img, VK_IMAGE_LAYOUT_GENERAL, buf, (uint32_t)nr, r);
}
static void rb_host_barrier(void) {   /* the read-back's writes, visible to the CPU once the fence signals */
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(vk_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}
static const void *rb_result(const surf_t *s, const uint8_t *p, void **tofree) {   /* the copy as rsxc_surf_write wants it */
    *tofree = NULL;
    if (!s->depth) return p;
    uint32_t n = s->pw * s->ph;
    if (dpack_on(s)) {
        if (s->rsx_fmt != 1) return p;   /* (Z24S8 words already) */
        uint16_t *o = malloc((size_t)n * 2); if (!o) return NULL;
        for (uint32_t i = 0; i < n; i++) { uint32_t v; memcpy(&v, p + 4 * i, 4); o[i] = (uint16_t)v; }
        *tofree = o; return o;
    }
    if (s->rsx_fmt == 1) return p;
    uint32_t *o = malloc((size_t)n * 4);
    if (!o) return NULL;
    const uint8_t *sb = p + (((size_t)n * 4 + 15) & ~(size_t)15);
    if (s->im.fmt == VK_FORMAT_D24_UNORM_S8_UINT) for (uint32_t i = 0; i < n; i++) { uint32_t d; memcpy(&d, p + 4 * i, 4); o[i] = (d & 0xFFFFFF) | (uint32_t)sb[i] << 24; }
    else for (uint32_t i = 0; i < n; i++) { float f; memcpy(&f, p + 4 * i, 4); f = f < 0 ? 0 : f > 1 ? 1 : f; o[i] = (uint32_t)(f * 16777215.0f + 0.5f) | (uint32_t)sb[i] << 24; }
    *tofree = o;
    return o;
}
static const char *const dpack_src[2] = {"#define N 24\n", "#define Z16\n#define N 16\n"};
static const char dpack_body[] =
    "layout(local_size_x = 8, local_size_y = 8) in;\n"
    "layout(set = 0, binding = 0) uniform sampler2D dep;\n"
    "#ifndef Z16\nlayout(set = 0, binding = 1) uniform usampler2D sten;\n#endif\n"
    "layout(set = 0, binding = 2, std430) writeonly buffer O { uint o[]; };\n"
    "layout(push_constant) uniform PC { uint w, h; } pc;\n"
    "void main() {\n"
    "  uvec2 p = gl_GlobalInvocationID.xy;\n"
    "  if (p.x >= pc.w || p.y >= pc.h) return;\n"
    "  float d = clamp(texelFetch(dep, ivec2(p), 0).r, 0.0, 1.0);\n"
    /* round(d * (2^n - 1)) exactly in float: d * 2^n is exact, d * 2^n - d = floor + (fraction - d), the second part small */
    "  float hi = d * float(1u << N), ih = floor(hi);\n"
    "  uint v = uint(min(int(ih) + int(floor(hi - ih - d + 0.5)), int((1u << N) - 1u)));\n"
    "#ifdef Z16\n  o[p.y * pc.w + p.x] = v;\n"
    "#else\n  o[p.y * pc.w + p.x] = v | (texelFetch(sten, ivec2(p), 0).r << 24);\n#endif\n"
    "}\n";
static VkSampler sampler_get(const VkSamplerCreateInfo *ci);
static void dpack_init(void) {
    VkDescriptorSetLayoutBinding lb[3] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                          {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                          {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, 3, lb};
    VkDescriptorSetLayout dsl;
    if (vkCreateDescriptorSetLayout(vk.dev, &dl, NULL, &dsl) != VK_SUCCESS) return;
    VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl, 1, &pcr};
    if (vkCreatePipelineLayout(vk.dev, &pl, NULL, &dpack_pl) != VK_SUCCESS) return;
    VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; sci.maxAnisotropy = 1;
    dpack_smp = sampler_get(&sci);
    for (int z16 = 0; z16 < 2; z16++) {
        char src[2048]; snprintf(src, sizeof src, "#version 450\n%s%s", dpack_src[z16], dpack_body);
        size_t n; uint32_t *c = vk_spirv(src, 2, &n, 0, NULL);
        if (!c) continue;
        VkShaderModule m = vk_module(c, n); free(c);
        if (!m) continue;
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", NULL}, dpack_pl, VK_NULL_HANDLE, 0};
        if (vkCreateComputePipelines(vk.dev, vk.pcache, 1, &ci, NULL, &dpack_pipe[z16]) != VK_SUCCESS) dpack_pipe[z16] = VK_NULL_HANDLE;
        vkDestroyShaderModule(vk.dev, m, NULL);
    }
    if (!dpack_pipe[0] || !dpack_pipe[1]) printf("[vk] depth write-back shader unavailable: copying the aspects\n");
}
/* ---- lazy write-back (MNR_D3D_LAZY, default on, as in rsx_d3d.c). At a sync the CPU may read what the GPU rendered,
 * but it almost never does for most small targets; reading each back every frame stalls on the GPU. Their guest pages
 * are made no-access instead, and the first access writes the surface back. The fault handler is a signal handler on
 * Linux, so it does no work itself: another thread posts the page in rsx_gpu_lazy_req and sleeps on a futex until the
 * RSX thread (rsx_gpu_lazy_service, between commands and while it waits) has written the surface back and unprotected
 * the page (3 s at most, then the page is simply unprotected). The RSX thread can't wait for itself: before its own
 * reads and writes of guest memory it writes back the protected surfaces on those pages (lazy_touch), so it doesn't
 * fault. Should it still fault (an access not covered), the handler only unprotects the page (the access sees memory
 * as it was) and the surface is written back at its next draw, clear, blit or sync (lazy_fixup; logged, and with
 * MNR_LAZY_LOG=1 with the call stack). */
static void surf_writeback(surf_t *s);
static uint8_t *prot_page;                        /* per guest page: 1 covered by a protected surface, 3 the RSX thread unprotected it */
static __thread int on_rsx_thread;
static volatile uint32_t lz_lock, lz_seq;         /* futex words: one request at a time; + 1 per request served */
static volatile uint32_t rsx_faults; static uint32_t rsx_faults_seen;
static volatile uint32_t lazy_addr, lazy_size;
/* MNR_LAZY_LOG=1 (debug, as rsx_d3d.c's): the RSX thread's own faults with their call stacks, printed at the fixup */
#define RF_LOG 16
static struct { uint32_t addr; int write, nbt; void *pc, *bt[10]; } rf_log[RF_LOG];
static volatile uint32_t rf_n; static int rf_log_on;
/* The unit of protection is the host page (lz_sh: 12 for 4 KB; 14 on Apple Silicon Macs and some ARM Linux kernels,
 * 16 KB), and prot_page is indexed by it: mprotect can only protect whole host pages, so a 16 KB page holds other bytes
 * besides a small surface's, and a fault anywhere in it writes back every protected surface on it before unprotecting.
 * (Indexed by 4 KB guest page, the neighbours were protected but unlisted, and the RSX thread crashed on one.) */
static uint32_t lz_sh = 12;
static int lazy_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("MNR_D3D_LAZY"); size_t ps = plat_page_size();
        {   const char *f = getenv("MNR_LAZY_PAGE"); size_t fp = f ? (size_t)strtoul(f, NULL, 10) : 0; if (fp > ps) ps = fp; }   /* debug: test a bigger unit on 4 KB pages */
        on = !(e && *e == '0') && ps >= 4096 && ps <= 65536 && !(ps & (ps - 1));
        while (((size_t)1 << lz_sh) < ps) lz_sh++; }
    return on;
}
#define LZ_PAGE ((uint32_t)1 << lz_sh)
static void surf_pages(const surf_t *s, uint32_t *p0, uint32_t *p1) { *p0 = s->addr >> lz_sh; *p1 = (uint32_t)(((uint64_t)s->addr + surf_bytes(s) + LZ_PAGE - 1) >> lz_sh); }
static void surf_protect(surf_t *s) {
    if (s->prot || !prot_page) return;
    uint32_t p0, p1; surf_pages(s, &p0, &p1);
    for (uint32_t p = p0; p < p1; p++) prot_page[p] = 1;   /* before the pages fault, so the handler knows them */
    PLAT_FENCE();
    s->prot = 1;
    plat_mem_protect(gp(p0 << lz_sh), (size_t)(p1 - p0) << lz_sh, PLAT_PROT_NONE);
}
/* Pages a protected surface covered made accessible again. On Linux plat_mem_protect(RW) reports the pages as written
 * (plat_posix.c: protect(RW) marks them dirty, unlike VirtualProtect on Windows), so every surface over them would look
 * CPU-written at its next use and be reloaded from memory: the 256x256 colour + Z24S8 pair the opening race draws every
 * frame (sharing a page) went unprotect -> reload -> written back -> unprotect ... each frame, a full GPU wait and a depth
 * read-back per frame. Surfaces in step with these pages before stay in step: their generation is re-read right after.
 * (While the pages were no-access nothing could write them; a thread whose first access lands between the mprotect and
 * the re-read would have its write taken for ours, a window of microseconds.) */
static void unprotect_pages(uint32_t p0, uint32_t p1) {
    uint64_t a0 = (uint64_t)p0 << lz_sh, a1 = (uint64_t)p1 << lz_sh;
    surf_t *in[NSURF]; int n = 0;
    for (int i = 0; i < NSURF; i++) {
        surf_t *o = &surfs[i];
        if (o->im.img && o->addr < a1 && a0 < (uint64_t)o->addr + surf_bytes(o) && rsx_range_gen_now(o->addr, surf_bytes(o)) <= o->guest_gen) in[n++] = o;
    }
    plat_mem_protect(gp((uint32_t)a0), (size_t)(p1 - p0) << lz_sh, PLAT_PROT_RW);
    for (int i = 0; i < n; i++) in[i]->guest_gen = rsx_range_gen_now(in[i]->addr, surf_bytes(in[i]));
}
static void surf_unprotect(surf_t *s) {
    if (!s->prot) return;
    s->prot = 0;
    uint32_t p0, p1; surf_pages(s, &p0, &p1);
    {   /* protected surfaces sharing these pages: bring them up to date first */
        surf_t *v[NSURF]; int n = 0;
        for (int i = 0; i < NSURF; i++) {
            surf_t *o = &surfs[i]; uint32_t q0, q1;
            if (!o->im.img || !o->prot) continue;
            surf_pages(o, &q0, &q1);
            if (q0 < p1 && p0 < q1) v[n++] = o;
        }
        for (int i = 0, k = wb_sort(v, n); i < k; i++) { wb_why = 1; surf_writeback(v[i]); }
    }
    unprotect_pages(p0, p1);
    PLAT_FENCE();
    for (uint32_t p = p0; p < p1; p++) prot_page[p] = 0;
}
/* at: the address touched. When it belongs to none of the surfaces on the page, only the page is opened and the surfaces
 * stay on the GPU (rsx_d3d.c lazy_service_page has the why; with 16 KB pages neighbours are the rule). */
static void lazy_open(uint32_t page) { if (prot_page[page]) { unprotect_pages(page, page + 1); prot_page[page] = 0; } }
static void lazy_open_4k(uint32_t page) { if (prot_page) lazy_open(page >> (lz_sh - 12)); }   /* (a 4 KB guest page) */
static uint64_t surf_gen(surf_t *s, uint32_t lo, uint32_t size, int now) { return rsxc_edges_gen(&s->edges, lo, size, now, lazy_open_4k); }   /* writes to the surface's own bytes */
static void lazy_service_page(uint32_t page, uint32_t at) {
    surf_t *v[NSURF]; int n = 0, inside = 0;
    for (int i = 0; i < NSURF; i++) {
        surf_t *o = &surfs[i]; uint32_t q0, q1;
        if (!o->im.img || !o->prot) continue;
        surf_pages(o, &q0, &q1);
        if (q0 > page || page >= q1) continue;
        v[n++] = o;
        if (at >= o->addr && at < o->addr + surf_bytes(o)) o->read_back = 1;
        if (o->read_back || o->addr < 0xC0000000u) inside = 1;
    }
    if (inside) for (int i = 0, k = wb_sort(v, n); i < k; i++) { v[i]->lazy_hits++; wb_why = 2; surf_writeback(v[i]); }
    lazy_open(page);
}
/* Before the RSX thread itself reads or writes guest memory (texture and surface loads, vertex data, the display buffer,
 * the CPU side of blits and transfers): protected surfaces on those pages are written back first, so its access never
 * faults. rsx_d3d.c writes them back in the fault handler itself; here the handler is a signal handler on the faulting
 * thread, which can't record commands or wait for the GPU (it may have interrupted the very code doing that), so it
 * would only unprotect and the access would read the bytes as they were (lazy_fixup writes the surface back after).
 * How many surfaces it wrote back. MNR_VK_NO_PRETOUCH=1 (debug) leaves it to the fault handler. */
static int lazy_touch(uint32_t addr, uint32_t size) {
    if (!prot_page || !size || ENVFLAG("MNR_VK_NO_PRETOUCH")) return 0;
    uint32_t p0 = addr >> lz_sh, p1 = (uint32_t)(((uint64_t)addr + size + LZ_PAGE - 1) >> lz_sh), p;
    for (p = p0; p < p1 && !prot_page[p]; p++) {}
    if (p == p1) return 0;
    surf_t *v[NSURF]; int n = 0;
    for (int i = 0; i < NSURF; i++) {
        surf_t *o = &surfs[i]; uint32_t q0, q1;
        if (!o->im.img || !o->prot) continue;
        surf_pages(o, &q0, &q1);
        if (q0 >= p1 || p0 >= q1) continue;
        if (addr < (uint64_t)o->addr + surf_bytes(o) && o->addr < (uint64_t)addr + size) o->read_back = 1;
        if (o->read_back || o->addr < 0xC0000000u) v[n++] = o;
    }
    for (int i = 0, k = wb_sort(v, n); i < k; i++) { v[i]->lazy_hits++; wb_why = 2; surf_writeback(v[i]); }
    for (p = p0; p < p1; p++) if (prot_page[p]) { lazy_open(p); n++; }   /* (pages whose surfaces only border on the range) */
    return n;
}
/* pages the RSX thread unprotected in the fault handler: their surfaces are written back now (before anything compares
 * write generations, which the unprotect bumped) */
static void lazy_fixup(void) {
    if (rsx_faults == rsx_faults_seen) return;
    rsx_faults_seen = rsx_faults;
    static int nl; if (nl++ < 5) printf("[vk] the RSX thread read a protected surface page\n");
    for (uint32_t i = 0; i < rf_n; i++) {   /* MNR_LAZY_LOG: where (addr2line -e mnr <pcs>) and whether it read the surface's own bytes */
        const char *in = "page only";
        for (int k = 0; k < NSURF; k++) { surf_t *o = &surfs[k]; if (o->im.img && o->prot && rf_log[i].addr - o->addr < surf_bytes(o)) { in = o->gpu_dirty && rf_log[i].addr - o->addr < surf_dirty_bytes(o) ? "STALE surface bytes" : "surface bytes not drawn"; break; } }
        printf("[lazy] flip %ld RSX thread %s 0x%08x (%s) at", rsx_flips, rf_log[i].write ? "wrote" : "read", rf_log[i].addr, in);
        for (int k = 0; k < rf_log[i].nbt; k++) printf(" 0x%llx", (unsigned long long)plat_pc_to_exe_addr(rf_log[i].bt[k]));
        printf("\n");
    }
    rf_n = 0;
    for (int i = 0; i < NSURF; i++) {
        surf_t *o = &surfs[i]; uint32_t q0, q1;
        if (!o->im.img || !o->prot) continue;
        surf_pages(o, &q0, &q1);
        for (uint32_t p = q0; p < q1; p++) if (prot_page[p] == 3) { wb_why = 2; surf_writeback(o); break; }
    }
    for (uint32_t p = 0, np = 1u << (32 - lz_sh); p < np; p++) if (prot_page[p] == 3) prot_page[p] = 0;
}
static int lazy_fault(plat_fault_t *f) {   /* signal handler: futex waits, atomics and plat_mem_protect only */
    if (f->kind != PLAT_FAULT_ACCESS || !prot_page) return PLAT_FAULT_CONTINUE_SEARCH;
    uint8_t *a = (uint8_t *)f->addr;
    if (a < guest_mem || a >= guest_mem + 0x100000000ull) return PLAT_FAULT_CONTINUE_SEARCH;
    uint32_t page = (uint32_t)((a - guest_mem) >> lz_sh);
    if (!prot_page[page]) {   /* unprotected meanwhile: retry, unless the same access keeps faulting (not ours) */
        static __thread void *last_pc; static __thread int again;
        if (f->pc == last_pc && ++again > 1000) { again = 0; return PLAT_FAULT_CONTINUE_SEARCH; }
        if (f->pc != last_pc) { last_pc = f->pc; again = 0; }
        plat_yield();
        return PLAT_FAULT_HANDLED;
    }
    if (on_rsx_thread) {   /* our own code reading guest memory: let it read; the surface is written back after */
        if (rf_log_on) { uint32_t i = rf_n; if (i < RF_LOG) { rf_log[i].addr = (uint32_t)(a - guest_mem); rf_log[i].write = f->is_write; rf_log[i].pc = f->pc;
            rf_log[i].nbt = backtrace(rf_log[i].bt, 10); rf_n = i + 1; } }
        plat_mem_protect(gp(page << lz_sh), LZ_PAGE, PLAT_PROT_RW);
        prot_page[page] = 3; PLAT_ATOMIC_INC(&rsx_faults);
        return PLAT_FAULT_HANDLED;
    }
    while (PLAT_ATOMIC_CMPXCHG(&lz_lock, 1, 0) != 0) plat_wait32(&lz_lock, 1, 20);
    if (prot_page[page] == 1) {
        uint32_t seq = PLAT_ATOMIC_LOAD(&lz_seq);
        lazy_addr = (uint32_t)(a - guest_mem); PLAT_FENCE();
        rsx_gpu_lazy_req = (long)page + 1; rsx_cp_wake();
        int64_t t0 = plat_ticks(), lim = plat_ticks_freq() * 3;
        while (PLAT_ATOMIC_LOAD(&lz_seq) == seq && plat_ticks() - t0 < lim) plat_wait32(&lz_seq, seq, 50);
        if (PLAT_ATOMIC_LOAD(&lz_seq) == seq) {   /* not served (the RSX thread is waiting for us?): read memory as it is */
            rsx_gpu_lazy_req = 0;
            if (prot_page[page] == 1) { plat_mem_protect(gp(page << lz_sh), LZ_PAGE, PLAT_PROT_RW); prot_page[page] = 0; }
        }
    }
    PLAT_ATOMIC_STORE(&lz_lock, 0); plat_wake32_one(&lz_lock);
    return PLAT_FAULT_HANDLED;
}

static void surf_writeback(surf_t *s);
static void surf_writeback_body(surf_t *s) {
    uint32_t rows = surf_dirty_rows(s);
    /* rows below those drawn since the last sync that the game has written meanwhile: not written back (rsx_d3d.c) */
    if (!s->swizzled && s->dirty_h && s->dirty_h < s->h && rows > s->dirty_h &&
        surf_gen(s, s->addr + s->pitch * s->dirty_h, s->pitch * (s->h - s->dirty_h), 1) > s->guest_gen) rows = s->dirty_h;
    s->gpu_dirty = 0; s->dirty_h = 0;
    /* surfaces sharing a 4 KB page with this one (but not its bytes) would see our write as a CPU modification */
    uint32_t a0 = s->addr, a1 = s->addr + (s->swizzled ? surf_bytes(s) : s->pitch * rows), pg0 = a0 & ~4095u, pg1 = (a1 + 4095) & ~4095u;
    surf_t *keep[NSURF]; int nkeep = 0;
    for (int i = 0; i < NSURF; i++) {
        surf_t *o = &surfs[i];
        if (o == s || !o->im.img) continue;
        uint32_t b0 = o->addr, b1 = o->addr + surf_bytes(o);
        if (b0 < pg1 && pg0 < b1 && !(b0 < a1 && a0 < b1) && surf_gen(o, b0, b1 - b0, 1) <= o->guest_gen) keep[nkeep++] = o;
    }
    const uint8_t *p = NULL;
    if (s->rb_ok && s->rb_ver == s->ver) { VkBuffer b; p = vk_readback_buf(1, 0, &b) + s->rb_off; }
    else {
        VkBuffer b; uint8_t *base = vk_readback_buf(0, rb_bytes(s), &b);
        if (!base) return;
        vk_xfer(); vk_span_begin(img_tag(&s->im, VK_TAG_WB)); rb_record(s, b, 0); vk_span_end(); rb_host_barrier(); vk_wrote();
        vk_submit(1); vk_readback_invalidate(0);
        p = base;
    }
    s->rb_ok = 0;
    void *tofree; const void *data = rb_result(s, p, &tofree);
    if (data) {
        rsxc_surf_desc_t sd = surf_desc(s);
        rsxc_surf_write(&sd, rows, data, (size_t)s->pw * host_bpp(s), s->pw, s->ph, s->rgba8);
    }
    free(tofree);
    s->guest_gen = rsx_range_gen_now(s->addr, surf_bytes(s));   /* our own writes are not CPU modifications */
    rsxc_edges_take(&s->edges, s->addr, surf_bytes(s));
    for (int i = 0; i < nkeep; i++) keep[i]->guest_gen = rsx_range_gen_now(keep[i]->addr, surf_bytes(keep[i]));
}
/* Memory the CPU (or a newer write-back) rewrote after this surface's last draw is newer than the surface, and is kept when
 * the surface is written to memory: surf_keep saves those pages before it, surf_put_back returns them after. (rsx_d3d.c) */
typedef struct { uint8_t *mask, *data; uint32_t p0, np, bytes, addr; } surf_keep_t;
static surf_keep_t surf_keep(surf_t *s) {
    uint64_t after = s->dirty_gen, thr = after > s->guest_gen ? after : s->guest_gen;
    surf_keep_t k = {.bytes = surf_bytes(s), .addr = s->addr, .p0 = s->addr >> 12};
    k.np = (uint32_t)((((uint64_t)s->addr + k.bytes + 4095) >> 12) - k.p0);
    k.mask = after != UINT64_MAX ? malloc(k.np) : NULL;
    int newer = k.mask ? rsx_range_pages_after(s->addr, k.bytes, thr, k.mask) : 0;
    for (uint32_t i = 0; newer && i < k.np; i += k.np > 1 ? k.np - 1 : 1) if (k.mask[i] && rsxc_edges_foreign(&s->edges, k.p0 + i)) { k.mask[i] = 0; newer--; }   /* (only the neighbour wrote there) */
    if (newer && (k.data = malloc(k.bytes))) memcpy(k.data, gp(s->addr), k.bytes);
    return k;
}
static void surf_put_back(const surf_t *s, surf_keep_t *k, int again) {
    if (k->data) {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < k->np; i++) {
            if (!k->mask[i]) continue;
            uint32_t lo = (k->p0 + i) << 12, hi = lo + 4096;
            if (lo < k->addr) lo = k->addr;
            if (hi > k->addr + k->bytes) hi = k->addr + k->bytes;
            memcpy(gp(lo), k->data + (lo - k->addr), hi - lo); kept++;
        }
        static int nl[2]; if (nl[again]++ < 20) printf("[vk] surface 0x%08x %ux%u written back%s, keeping %u pages the CPU rewrote after its last draw\n", s->addr, s->w, s->h, again ? " again" : "", kept);
    }
    free(k->data); free(k->mask);
}
static void surf_writeback(surf_t *s) {
    int why = wb_why; wb_why = 0;
    surf_unprotect(s);   /* we are about to write its pages (and the CPU will read them) */
    if (!s->gpu_dirty) return;
    lazy_touch(s->addr, surf_bytes(s));   /* (protected surfaces sharing its pages: before its read-back below) */
    rsx_gpu_wb_count++; rsx_gpu_wb_pixels += (uint64_t)s->w * s->h;
    rsx_gpu_wb_why[why]++; rsx_gpu_wb_why_px[why] += (uint64_t)s->w * s->h;
    if (why == 6) { rsx_gpu_last_flush[0] = s->addr; rsx_gpu_last_flush[1] = s->w; rsx_gpu_last_flush[2] = s->h; rsx_gpu_last_flush[3] = s->rsx_fmt; rsx_gpu_last_flush[4] = rsx_gpu_flush_from; }
    if (ENVFLAG("MNR_D3D_WBLOG")) printf("[vk] flip %ld writeback(%d) 0x%08x %ux%u fmt %u%s from %u\n", rsx_flips, why, s->addr, s->w, s->h, s->rsx_fmt, s->depth ? " depth" : "", rsx_gpu_flush_from);
    double t0 = plat_seconds();
    surf_keep_t keep = surf_keep(s);
    /* Newer surfaces over the bytes about to be written: see below. What the CPU rewrote after them is saved now, too. */
    surf_t *v[NSURF]; surf_keep_t vkeep[NSURF]; int n = 0;
    uint32_t a0 = s->addr, a1 = s->addr + surf_bytes(s);
    for (int i = 0; i < NSURF; i++) {
        surf_t *o = &surfs[i];
        if (o == s || !o->im.img || o->depth != s->depth || o->drawn_at <= s->drawn_at) continue;
        if (o->addr < a1 && a0 < o->addr + surf_bytes(o)) v[n++] = o;
    }
    wb_sort(v, n);
    for (int i = 0; i < n; i++) { surf_unprotect(v[i]); lazy_touch(v[i]->addr, surf_bytes(v[i])); vkeep[i] = surf_keep(v[i]); }
    surf_writeback_body(s);
    surf_put_back(s, &keep, 0);
    {   /* newer surfaces over the bytes just written: write them again, oldest first (rsx_d3d.c) */
        for (int i = 0; i < n; i++) {
            surf_t *o = v[i];
            if (!o->gpu_dirty) {
                uint32_t rows = o->swizzled || !o->pitch ? o->h : (a1 - o->addr + o->pitch - 1) / o->pitch;
                SURF_SET_DIRTY(o); o->dirty_h = rows < o->h ? rows : o->h;
            }
            surf_unprotect(o);
            lazy_touch(o->addr, surf_bytes(o));
            surf_writeback_body(o);
            surf_put_back(o, &vkeep[i], 1);
        }
    }
    rsx_gpu_wb_s += plat_seconds() - t0;
}
/* render-pass key: the surfaces bound now (by uid) */
static uint64_t rk_cur[6]; static int rk_valid;
static void surf_free(surf_t *s) {
    vki_destroy(&s->im); vki_destroy(&s->fb);
    free(s->edges.b);
    memset(s, 0, sizeof *s);
}
static surf_t *surf_find(uint32_t addr, int depth) {
    static uint8_t last[512];
    unsigned h = ((addr >> 8) ^ (addr >> 17) ^ (unsigned)depth) & 511;
    surf_t *c = &surfs[last[h]];
    if (c->im.img && c->addr == addr && c->depth == (uint32_t)depth) return c;
    /* most textures are no surface at all, and said so by comparing all of them, twice per texture of every draw:
     * remember that until a surface is made */
    static struct { uint32_t addr, epoch; } none[2][1024];
    unsigned k = ((addr >> 7) ^ (addr >> 17)) & 1023;
    if (none[depth != 0][k].epoch == surf_epoch && none[depth != 0][k].addr == addr) return NULL;
    for (int i = 0; i < NSURF; i++) if (surfs[i].im.img && surfs[i].addr == addr && surfs[i].depth == (uint32_t)depth) { last[h] = (uint8_t)i; return &surfs[i]; }
    none[depth != 0][k].addr = addr; none[depth != 0][k].epoch = surf_epoch;
    return NULL;
}
static surf_t *surf_get(uint32_t addr, int depth, uint32_t rsx_fmt, uint32_t w, uint32_t h, uint32_t pitch, uint32_t aax, uint32_t aay, int swizzled) {
    surf_t *s = surf_find(addr, depth);
    if (s && (s->rsx_fmt != rsx_fmt || s->w < w || s->h < h || s->pitch != pitch || s->swizzled != (uint32_t)swizzled)) {
        wb_why = 3; surf_writeback(s); surf_free(s); s = NULL;
    }
    if (!s) {
        surf_t *victim = &surfs[0];
        for (int i = 0; i < NSURF; i++) { if (!surfs[i].im.img) { victim = &surfs[i]; break; } if (surfs[i].last_use < victim->last_use) victim = &surfs[i]; }
        if (victim->im.img) { wb_why = 4; surf_writeback(victim); surf_free(victim); }
        s = victim;
        surf_epoch++;
        s->addr = addr; s->depth = (uint32_t)depth; s->rsx_fmt = rsx_fmt; s->w = w; s->h = h; s->pitch = pitch; s->aa_x = aax; s->aa_y = aay; s->swizzled = (uint32_t)swizzled;
        rsxc_target_size(w, h, swizzled, &s->pw, &s->ph);   /* MNR_RESOLUTION, MNR_GAME_AA: the main scene's targets (1280x720, 2560x720 with AA) (rsx_gpu_common.c) */
        s->uid = ++uid_clock;
        VkFormat f = depth ? (rsx_fmt == 1 ? VK_FORMAT_D16_UNORM : vk.d24) : color_vk(rsx_fmt);
        VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                              (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        if (!vki_create(&s->im, f, s->pw, s->ph, 1, 1, 1, u)) { memset(s, 0, sizeof *s); return NULL; }
        s->rgba8 = f == VK_FORMAT_R8G8B8A8_UNORM;
        surf_load_why = 0; surf_load(s);
        s->guest_gen = rsx_range_gen_now(addr, surf_bytes(s));
    } else {
        uint64_t g = surf_gen(s, addr, surf_bytes(s), 0);
        if (g > s->guest_gen) {   /* the CPU (or a copy) wrote this memory: take its contents */
            if (s->gpu_dirty && ENVFLAG("MNR_D3D_LOG")) printf("[vk] surface 0x%08x overwritten by the CPU while GPU-dirty\n", addr);
            uint32_t lo, hi, bytes = surf_bytes(s);
            surf_load_why = 1;
            if (!s->swizzled && rsx_range_dirty_span(addr, bytes, s->guest_gen, &lo, &hi) && hi - lo < bytes / 4) {
                uint32_t y0 = (lo > addr ? lo - addr : 0) / s->pitch, y1 = (hi - addr + s->pitch - 1) / s->pitch;
                if (y1 > s->h) y1 = s->h;
                if (y0 < y1) surf_load_rows(s, y0, y1);
            } else surf_load(s);
            if (g > s->guest_gen) s->guest_gen = g;
            s->gpu_dirty = 0; s->dirty_h = 0;
        }
    }
    s->last_use = ++use_clock;
    return s;
}

/* write back surfaces the CPU may read: everything up to MNR_D3D_SYNC_MAX pixels (the display and the main 3D buffers
 * are only read by the GPU here). All of them are copied in one GPU round trip, then converted one by one. */
void rsx_gpu_sync(void) {
    if (!gpu_ok()) return;
    lazy_fixup();
    static long long max_px = -1;
    if (max_px < 0) { const char *e = getenv("MNR_D3D_SYNC_MAX"); max_px = e ? atoll(e) : 512 * 512; }
    { static long off = -2; if (off == -2) { const char *e = getenv("MNR_D3D_SYNC_OFF_AT"); off = e ? atol(e) : -1; }
      if (off >= 0 && rsx_flips >= off) return; }
    surf_t *v[NSURF]; int n = 0; VkDeviceSize total = 0;
    for (int i = 0; i < NSURF; i++) {
        surf_t *s = &surfs[i];
        if (s->im.img && s->gpu_dirty && (long long)s->w * s->h <= max_px) {
            /* lazily, unless the CPU read it after each of the last few syncs (every 256 flips tried lazily again) */
            if (lazy_on() && (s->lazy_hits < 3 || (rsx_flips & 255) == 0)) { if (s->lazy_hits >= 3) s->lazy_hits = 0; surf_protect(s); continue; }
            v[n++] = s; s->rb_off = total; total += (rb_bytes(s) + 255) & ~(VkDeviceSize)255; }
    }
    if (!n) return;
    if (n > 1) {   /* (one surface: the single path below does the same) */
        VkBuffer b; uint8_t *base = vk_readback_buf(1, total, &b);
        if (base) {
            vk_xfer();
            vk_span_begin((uint64_t)n << 48 | VK_TAG_WB_BATCH);
            for (int i = 0; i < n; i++) rb_record(v[i], b, v[i]->rb_off);
            vk_span_end(); rb_host_barrier();
            vk_wrote(); vk_submit(1); vk_readback_invalidate(1);
            for (int i = 0; i < n; i++) { v[i]->rb_ok = 1; v[i]->rb_ver = v[i]->ver; }
        }
    }
    for (int i = 0; i < n; i++) {
        if (ENVFLAG("MNR_D3D_WBLOG")) printf("[vk] writeback 0x%08x %ux%u fmt %u%s\n", v[i]->addr, v[i]->w, v[i]->h, v[i]->rsx_fmt, v[i]->depth ? " depth" : "");
        wb_why = 5; surf_writeback(v[i]);
    }
    for (int i = 0; i < n; i++) v[i]->rb_ok = 0;
}
static int flush_range_count(uint32_t addr, uint32_t size) {   /* (RSX thread) write back GPU surfaces over the range; how many */
    surf_t *v[NSURF]; int n = 0;
    for (int i = 0; i < NSURF; i++) {
        surf_t *s = &surfs[i];
        if (s->im.img && s->gpu_dirty && addr < s->addr + surf_dirty_bytes(s) && s->addr < addr + size) v[n++] = s;
    }
    for (int i = 0, k = wb_sort(v, n); i < k; i++) { wb_why = 6; surf_writeback(v[i]); }
    return n;
}
/* Another thread's range flush: handed to the RSX thread (it owns the queue and the command buffers) through the
 * lazy write-back channel above; the caller waits up to 3 s. */
void rsx_gpu_flush_range(uint32_t addr, uint32_t size) {
    if (!gpu_ok()) return;
    if (!on_rsx_thread) {
        while (PLAT_ATOMIC_CMPXCHG(&lz_lock, 1, 0) != 0) plat_wait32(&lz_lock, 1, 20);
        uint32_t seq = PLAT_ATOMIC_LOAD(&lz_seq);
        lazy_addr = addr; lazy_size = size;
        PLAT_FENCE();
        rsx_gpu_lazy_req = -1; rsx_cp_wake();
        int64_t t0 = plat_ticks(), lim = plat_ticks_freq() * 3;
        while (PLAT_ATOMIC_LOAD(&lz_seq) == seq && plat_ticks() - t0 < lim) plat_wait32(&lz_seq, seq, 50);
        if (PLAT_ATOMIC_LOAD(&lz_seq) == seq) { static int warned; if (!warned++) fprintf(stderr, "[vk] range flush request timed out\n"); rsx_gpu_lazy_req = 0; }
        PLAT_ATOMIC_STORE(&lz_lock, 0); plat_wake32_one(&lz_lock);
        return;
    }
    lazy_fixup();
    flush_range_count(addr, size);
    lazy_touch(addr, size);   /* (the caller reads or writes the range next: rsx.c's transfers) */
}
void rsx_gpu_lazy_service(void) {   /* (RSX thread, between commands and while it waits) */
    long r = rsx_gpu_lazy_req;
    if (!r) return;
    if (gpu_ok()) { lazy_fixup(); if (r > 0) lazy_service_page((uint32_t)(r - 1), lazy_addr); else flush_range_count(lazy_addr, lazy_size); }
    rsx_gpu_lazy_req = 0;
    PLAT_ATOMIC_INC(&lz_seq); plat_wake32_all(&lz_seq);
}

/* ------------------------------------------------------------------ samplers */
static struct { uint64_t key; VkSampler s; } smp_cache[4096];
static VkSampler sampler_get(const VkSamplerCreateInfo *ci) {
    uint64_t k = rsxc_hash64(ci, sizeof *ci, 23) | 1;
    for (unsigned i = (unsigned)(k & 4095), n = 0; n < 4096; n++, i = (i + 1) & 4095) {
        if (smp_cache[i].key == k) return smp_cache[i].s;
        if (!smp_cache[i].key) { if (vkCreateSampler(vk.dev, ci, NULL, &smp_cache[i].s) != VK_SUCCESS) return VK_NULL_HANDLE; smp_cache[i].key = k; return smp_cache[i].s; }
    }
    return VK_NULL_HANDLE;
}
static VkSamplerAddressMode wrap_mode(uint32_t m) {
    switch (m) { case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT; case 2: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 4: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case 6: case 7: case 8: return vk.mirror_once ? VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; }
}
static VkSampler tex_sampler(const rsx_texinfo_t *ti, VkFormat f) {
    VkSamplerCreateInfo d = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    /* RSX min filter: 1 nearest, 2 linear, 3 nearest/mip nearest, 4 linear/mip nearest, 5 nearest/mip linear, 6 linear/mip linear */
    uint32_t mf = ti->min_filter;
    int lin_ok = vk_format_has(f, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
    int min_lin = (mf == 2 || mf == 4 || mf == 6 || mf == 7) && lin_ok, mip_lin = (mf == 5 || mf == 6 || mf == 7) && lin_ok, mag_lin = ti->mag_linear && lin_ok;
    d.magFilter = mag_lin ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; d.minFilter = min_lin ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    d.mipmapMode = mip_lin ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    d.addressModeU = wrap_mode(ti->wrap_s); d.addressModeV = wrap_mode(ti->wrap_t); d.addressModeW = wrap_mode(ti->wrap_r);
    d.maxLod = mf > 2 ? VK_LOD_CLAMP_NONE : 0.0f;   /* no mip filtering: level 0 only */
    d.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK; d.maxAnisotropy = 1;
    {   /* MNR_ANISO=2..16: anisotropic filtering for linearly filtered, mipmapped textures */
        static int an = -1; if (an < 0) { const char *e = getenv("MNR_ANISO"); an = e ? atoi(e) : 0; if (an > 16) an = 16; if (an > 1) printf("[vk] anisotropic filtering x%d\n", an); }
        if (an > 1 && vk.aniso && min_lin && mf > 2) { d.anisotropyEnable = VK_TRUE; d.maxAnisotropy = (float)an < vk.props.limits.maxSamplerAnisotropy ? (float)an : vk.props.limits.maxSamplerAnisotropy; }
    }
    if (ENVFLAG("MNR_D3D_LOD0")) d.maxLod = 0;
    return sampler_get(&d);
}
static VkSampler shadow_sampler(const rsx_texinfo_t *ti, uint32_t zfunc, VkFormat f) {   /* comparison sampler for depth textures */
    VkSamplerCreateInfo d = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    int lin = ti->mag_linear && vk_format_has(f, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
    d.magFilter = d.minFilter = lin ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; d.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    d.addressModeU = wrap_mode(ti->wrap_s); d.addressModeV = wrap_mode(ti->wrap_t); d.addressModeW = wrap_mode(ti->wrap_r);
    /* the RSX compares the stored depth against the reference (texel OP ref); Vulkan, as D3D, ref OP texel: swap */
    if (!ENVFLAG("MNR_D3D_SHADOW_NOSWAP")) { static const uint8_t sw[8] = {0, 4, 2, 6, 1, 5, 3, 7}; zfunc = sw[zfunc & 7]; }
    d.compareEnable = VK_TRUE; d.compareOp = (VkCompareOp)(zfunc & 7);   /* RSX NEVER..ALWAYS = Vulkan's order */
    d.maxLod = 0; d.maxAnisotropy = 1; d.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    return sampler_get(&d);
}

/* ------------------------------------------------------------------ textures */
static vkimg_t dummy2d, dummy3d, dummycube, dummydepth;   /* zeros, for units without a usable image */
typedef struct {
    uint32_t addr, fmt, w, h, pitch, linear, isf, levels;
    uint64_t gen, last_use;
    vkimg_t im;
    uint64_t hash;      /* the safety net's sample when last loaded */
    long sample_flip;
} dtex_t;
#define NDTEX 4096
static dtex_t dtex[NDTEX];
static uint32_t max_levels(uint32_t w, uint32_t h) { uint32_t m = w > h ? w : h, l = 1; while (m > 1) { m >>= 1; l++; } return l; }
/* level-by-level decode into one staging range, one copy command */
static void upload_levels(const vkimg_t *im, int u, uint32_t levels, uint32_t layers, uint32_t face_bytes, size_t px) {
    size_t total = 0;
    for (uint32_t f = 0; f < layers; f++) for (uint32_t l = 0; l < levels; l++) {
        uint32_t lw = im->w >> l ? im->w >> l : 1, lh = im->h >> l ? im->h >> l : 1;
        total += ((size_t)lw * lh * px + 15) & ~(size_t)15;
    }
    stage_t st; if (total > 0xFFFFFFFFu || !stage((uint32_t)total, &st)) return;
    void *buf = malloc((size_t)im->w * im->h * px);
    VkBufferImageCopy r[6 * 16]; uint32_t nr = 0; size_t at = 0;
    for (uint32_t f = 0; f < layers; f++) for (uint32_t l = 0; l < levels && nr < 96; l++) {
        uint32_t lw = im->w >> l ? im->w >> l : 1, lh = im->h >> l ? im->h >> l : 1;
        if (layers == 6) rsx_tex_decode_level_off(u, l, f * face_bytes, buf); else rsx_tex_decode_level(u, l, buf);
        memcpy(st.p + at, buf, (size_t)lw * lh * px);
        r[nr++] = (VkBufferImageCopy){st.off + at, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, l, f, 1}, {0, 0, 0}, {lw, lh, 1}};
        at += ((size_t)lw * lh * px + 15) & ~(size_t)15;
    }
    free(buf);
    copy_in(im, &st, r, nr);
}
/* 3D textures (the colour-grading LUT): written back from any GPU surface over that memory, decoded on the CPU; or,
 * for the table the game draws every frame into a 32x1024 target, copied slice by slice on the GPU (rsx_d3d.c does it
 * with a compute shader; here one vkCmdCopyImage of 32 regions does, no shader needed): texel (x, y, z) = target
 * (x, z * h + y), seen through a view that puts the channels where the CPU decode would (A, R, G, B in R, G, B, A; X8
 * targets: 1 for A). Bit-identical to the CPU path (MNR_VK_LUT_CHECK=1 compares them). Targets drawn at a higher
 * resolution (MNR_RESOLUTION) take the CPU path. MNR_D3D_LUT_CPU=1 turns it off. */
static struct { uint32_t addr, w, h, d; uint64_t gen; vkimg_t im; int gpu; uint32_t ver, opaque; } t3[16];
static long lut_gpu_copies, lut_checks, lut_bad;   /* MNR_VK_STATS / MNR_VK_LUT_CHECK */
/* MNR_VK_LUT_CHECK=1 (debug): every 60th GPU copy is read back and compared with what the CPU path makes of the same
 * table (the target written back to guest memory, then rsx_tex_decode_3d), texel for texel as sampled through the view */
static void lut_check(int u, const rsx_texinfo_t *ti, const vkimg_t *im, uint32_t opaque) {
    size_t n = (size_t)ti->w * ti->h * ti->depth * 4;
    VkBuffer b; uint8_t *rb = vk_readback_buf(0, n, &b);
    if (!rb) return;
    VkBufferImageCopy r = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {ti->w, ti->h, ti->depth}};
    vk_xfer(); vkCmdCopyImageToBuffer(vk_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &r); rb_host_barrier(); vk_wrote();
    vk_submit(1); vk_readback_invalidate(0);
    uint8_t *gpu = malloc(n), *cpu = malloc(n);
    if (!gpu || !cpu) { free(gpu); free(cpu); return; }
    for (size_t i = 0; i < n; i += 4) {   /* the view's swizzle: (A or 1, R, G, B) */
        gpu[i] = opaque ? 255 : rb[i + 3]; gpu[i + 1] = rb[i]; gpu[i + 2] = rb[i + 1]; gpu[i + 3] = rb[i + 2];
    }
    flush_range_count(ti->addr, ti->bytes);
    rsx_tex_decode_3d(u, ti->depth, cpu);
    size_t bad = 0, first = n;
    for (size_t i = 0; i < n; i++) if (gpu[i] != cpu[i]) { if (first == n) first = i; bad++; }
    lut_checks++; if (bad) lut_bad++;
    printf("[vk] LUT check 0x%08x %ux%ux%u%s: %s", ti->addr, ti->w, ti->h, ti->depth, opaque ? " (opaque)" : "", bad ? "DIFFERS" : "bit-identical to the CPU path");
    if (bad) printf(" (%zu of %zu bytes, first at texel %zu: gpu %02x%02x%02x%02x cpu %02x%02x%02x%02x)", bad, n, first / 4,
                    gpu[first & ~3], gpu[(first & ~3) + 1], gpu[(first & ~3) + 2], gpu[(first & ~3) + 3], cpu[first & ~3], cpu[(first & ~3) + 1], cpu[(first & ~3) + 2], cpu[(first & ~3) + 3]);
    printf("\n");
    free(gpu); free(cpu);
}
static const vkimg_t *tex3d_gpu(int u, const rsx_texinfo_t *ti) {
    surf_t *o = ENVFLAG("MNR_D3D_LUT_CPU") ? NULL : surf_find(ti->addr, 0);
    if (!o || !o->gpu_dirty || o->swizzled || o->pw != o->w || o->aa_x != 1 || o->aa_y != 1 || !o->rgba8 || !(o->rsx_fmt == 8 || o->rsx_fmt == 4 || o->rsx_fmt == 5) ||
        !(ti->fmt == 0x85 || ti->fmt == 0x9E) || o->w != ti->w || o->h < ti->h * ti->depth || o->pitch != ti->w * 4 || ti->depth < 2 || ti->depth > 64) return NULL;
    uint32_t opaque = o->rsx_fmt == 4 || o->rsx_fmt == 5;
    int slot = -1;
    for (int i = 0; i < 16; i++) if (t3[i].im.img && t3[i].gpu && t3[i].addr == ti->addr && t3[i].w == ti->w && t3[i].h == ti->h && t3[i].d == ti->depth && t3[i].opaque == opaque) { slot = i; break; }
    if (slot >= 0 && t3[slot].ver == o->ver) return &t3[slot].im;   /* not drawn since the copy */
    if (slot < 0) {
        for (int i = 0; i < 16; i++) if (!t3[i].im.img) { slot = i; break; }
        if (slot < 0) { slot = 0; vki_destroy(&t3[0].im); }
        if (!vki_create(&t3[slot].im, VK_FORMAT_R8G8B8A8_UNORM, ti->w, ti->h, ti->depth, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return NULL;
        vkDestroyImageView(vk.dev, t3[slot].im.view, NULL);   /* (unused so far) */
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, t3[slot].im.img, VK_IMAGE_VIEW_TYPE_3D, VK_FORMAT_R8G8B8A8_UNORM,
            {opaque ? VK_COMPONENT_SWIZZLE_ONE : VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCreateImageView(vk.dev, &vi, NULL, &t3[slot].im.view); t3[slot].im.att = t3[slot].im.view;
        t3[slot].addr = ti->addr; t3[slot].w = ti->w; t3[slot].h = ti->h; t3[slot].d = ti->depth; t3[slot].gpu = 1; t3[slot].opaque = opaque;
    }
    VkImageCopy r[64]; uint32_t n = ti->depth;
    for (uint32_t z = 0; z < n; z++)
        r[z] = (VkImageCopy){{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, (int32_t)(z * ti->h), 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, (int32_t)z}, {ti->w, ti->h, 1}};
    vk_xfer();
    vkCmdCopyImage(vk_cb, o->im.img, VK_IMAGE_LAYOUT_GENERAL, t3[slot].im.img, VK_IMAGE_LAYOUT_GENERAL, n, r);
    vk_wrote();
    t3[slot].ver = o->ver;
    if (ENVFLAG("MNR_VK_LUT_CHECK") && lut_gpu_copies % 60 == 0) lut_check(u, ti, &t3[slot].im, opaque);
    lut_gpu_copies++;
    return &t3[slot].im;
}
static const vkimg_t *tex3d_img(int u, const rsx_texinfo_t *ti) {
    const vkimg_t *gim = tex3d_gpu(u, ti);
    if (gim) return gim;
    uint64_t g = flush_range_count(ti->addr, ti->bytes) ? rsx_range_gen_now(ti->addr, ti->bytes) : rsx_range_gen(ti->addr, ti->bytes);
    int slot = -1;
    for (int i = 0; i < 16; i++) if (t3[i].im.img && !t3[i].gpu && t3[i].addr == ti->addr && t3[i].w == ti->w && t3[i].h == ti->h && t3[i].d == ti->depth) { slot = i; break; }
    if (slot >= 0 && t3[slot].gen >= g) return &t3[slot].im;
    if (slot < 0) {
        for (int i = 0; i < 16; i++) if (!t3[i].im.img) { slot = i; break; }
        if (slot < 0) { slot = 0; vki_destroy(&t3[0].im); }
        uint32_t dd = ti->depth > 1 ? ti->depth : 2;   /* (a 3D image needs depth > 1 here; a 1-deep one is padded) */
        if (!vki_create(&t3[slot].im, VK_FORMAT_R8G8B8A8_UNORM, ti->w, ti->h, dd, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return NULL;
        t3[slot].addr = ti->addr; t3[slot].w = ti->w; t3[slot].h = ti->h; t3[slot].d = ti->depth; t3[slot].gpu = 0;
    }
    size_t n = (size_t)ti->w * ti->h * (ti->depth ? ti->depth : 1) * 4;
    stage_t st; if (n > 0xFFFFFFFFu || !stage((uint32_t)n, &st)) return NULL;
    if (lazy_touch(ti->addr, ti->bytes)) g = rsx_range_gen_now(ti->addr, ti->bytes);
    uint8_t *buf = malloc(n);
    rsx_tex_decode_3d(u, ti->depth, buf);
    memcpy(st.p, buf, n); free(buf);
    VkBufferImageCopy r = {st.off, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {ti->w, ti->h, ti->depth ? ti->depth : 1}};
    copy_in(&t3[slot].im, &st, &r, 1);
    t3[slot].gen = g; rsx_gpu_uploads++;
    return &t3[slot].im;
}
/* cube maps: six faces after each other, each face's mip chain padded to 128 bytes */
static struct { uint32_t addr, w, fmt, levels; uint64_t gen; vkimg_t im; } tcube[32];
static const vkimg_t *cube_img(int u, const rsx_texinfo_t *ti) {
    uint32_t face = (ti->bytes + 127) & ~127u, levels = ti->levels ? ti->levels : 1;
    if (levels > max_levels(ti->w, ti->w)) levels = max_levels(ti->w, ti->w);
    flush_range_count(ti->addr, face * 6);
    uint64_t g = rsx_range_gen(ti->addr, face * 6);
    int slot = -1;
    for (int i = 0; i < 32; i++) if (tcube[i].im.img && tcube[i].addr == ti->addr && tcube[i].w == ti->w && tcube[i].fmt == ti->fmt && tcube[i].levels == levels) { slot = i; break; }
    if (slot >= 0 && tcube[slot].gen >= g) return &tcube[slot].im;
    if (slot < 0) {
        for (int i = 0; i < 32; i++) if (!tcube[i].im.img) { slot = i; break; }
        if (slot < 0) { slot = (int)(g % 32); vki_destroy(&tcube[slot].im); }
        if (!vki_create(&tcube[slot].im, ti->is_float ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM, ti->w, ti->w, 1, levels, 6,
                        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return NULL;
        tcube[slot].addr = ti->addr; tcube[slot].w = ti->w; tcube[slot].fmt = ti->fmt; tcube[slot].levels = levels;
    }
    if (lazy_touch(ti->addr, face * 6)) g = rsx_range_gen_now(ti->addr, face * 6);
    upload_levels(&tcube[slot].im, u, levels, 6, face, ti->is_float ? 16 : 4);
    tcube[slot].gen = g; rsx_gpu_uploads++;
    return &tcube[slot].im;
}
/* A draw (or blit) into the surface: at its first one each frame, or the first since it was in step with memory, its
 * memory's generation is read exactly, so a later CPU write can be told from one made before the drawing. */
static void surf_drawn(surf_t *s) {
    if (!s->gpu_dirty || s->drawn_flip != rsx_flips) { s->dirty_gen = rsx_range_gen_now(s->addr, surf_bytes(s)); s->drawn_flip = rsx_flips; }
    SURF_SET_DIRTY(s); s->drawn_at = ++draw_clock; s->drawn_scan = rsx_ww_scans(); s->ver++;
}
static int surf_cpu_newer(surf_t *s, uint32_t addr, uint32_t bytes) {
    if (!s->gpu_dirty) return 0;
    uint32_t lo = addr > s->addr ? addr : s->addr, e = s->addr + surf_dirty_bytes(s), hi = addr + bytes < e ? addr + bytes : e;
    if (hi <= lo) return 0;
    uint64_t g = surf_gen(s, lo, hi - lo, 0);
    return g > s->guest_gen && g > s->dirty_gen;
}
typedef struct { surf_t *color[4]; int ncolor; surf_t *slot[4]; int nslot; surf_t *depth; int depth_ro; uint32_t w, h, aax, aay; int clip_x0, clip_y0, clip_x1, clip_y1; float sx, sy; } rt_t;
static const vkimg_t *tex_img(int u, const rsx_texinfo_t *ti, const rt_t *rt, uint32_t *is_surface, uint32_t *is_depth) {
    *is_surface = *is_depth = 0;
    if (ti->dims == 3) return tex3d_img(u, ti);
    if (ti->dims == 6) return cube_img(u, ti);
    /* a compressed (DXT) texture can't be what a render target holds */
    int dxt = ti->fmt == 0x86 || ti->fmt == 0x87 || ti->fmt == 0x88;
    surf_t *s = dxt ? NULL : surf_find(ti->addr, 0);
    if (!s && !dxt) { s = surf_find(ti->addr, 1); if (s) *is_depth = 1; }
    int cpu_newer = s && surf_cpu_newer(s, ti->addr, ti->bytes);
    if (cpu_newer) { wb_why = 7; surf_writeback(s); }
    if (s && !cpu_newer && (s->gpu_dirty || surf_gen(s, s->addr, surf_bytes(s), 0) <= s->guest_gen)) {
        *is_surface = 1; s->last_use = ++use_clock;
        /* A draw that samples the target it renders to: the RSX reads the memory as it was before the draw; sample a
         * copy taken now. A depth buffer bound for writing is read as zeros (what D3D gives such a draw). */
        int bound = 0;
        for (int i = 0; i < rt->nslot; i++) if (rt->slot[i] == s) bound = 1;
        if (s->depth && rt->depth == s && !rt->depth_ro) { static int nl; if (nl++ < 3) printf("[vk] draw samples its depth buffer 0x%08x while writing it: zeros\n", s->addr); return &dummydepth; }
        if (bound && !ENVFLAG("MNR_D3D_NO_FEEDBACK_COPY")) {
            if (!s->fb.img && !vki_create(&s->fb, s->im.fmt, s->pw, s->ph, 1, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return &s->im;
            vk_xfer();
            VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {s->pw, s->ph, 1}};
            vkCmdCopyImage(vk_cb, s->im.img, VK_IMAGE_LAYOUT_GENERAL, s->fb.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
            vk_wrote();
            static int nl; if (nl++ < 5) printf("[vk] draw samples its own target 0x%08x %ux%u fmt %u: reading a copy\n", s->addr, s->w, s->h, s->rsx_fmt);
            return &s->fb;
        }
        return &s->im;
    }
    /* "write color buffers": a render target read back as a texture in another layout must be in guest memory first */
    int wrote = cpu_newer;
    surf_t *wv[NSURF]; int wn = 0;
    surf_t *dl[NSURF]; int nd = dxt ? 0 : surf_dirty_list(dl);
    for (int i = 0; i < nd; i++) {
        surf_t *o = dl[i];
        if (o->im.img && o->gpu_dirty && o->addr < ti->addr + ti->bytes && ti->addr < o->addr + surf_dirty_bytes(o)) wv[wn++] = o;
    }
    for (int i = 0, k = wb_sort(wv, wn); i < k; i++) { wb_why = 7; surf_writeback(wv[i]); wrote = 1; }
    uint64_t g = wrote ? rsx_range_gen_now(ti->addr, ti->bytes) : rsx_range_gen(ti->addr, ti->bytes);
    dtex_t *hit = NULL, *victim = &dtex[0];
    static uint16_t dlast[4096][2];   /* the last two entries per (address, format, size) bucket: most lookups hit one (two textures
                                       * sharing a bucket and used in turn made every lookup scan all of dtex) */
    unsigned dh = ((ti->addr >> 7) ^ (ti->addr >> 19) ^ ti->fmt * 31u ^ ti->w * 7u ^ ti->h) & 4095;
#define DTEX_MATCH(t) ((t)->im.img && (t)->addr == ti->addr && (t)->fmt == ti->fmt && (t)->w == ti->w && (t)->h == ti->h && (t)->pitch == ti->pitch && (t)->linear == ti->linear && (t)->levels == (ti->levels ? ti->levels : 1))
    if (DTEX_MATCH(&dtex[dlast[dh][0]])) hit = &dtex[dlast[dh][0]];
    else if (DTEX_MATCH(&dtex[dlast[dh][1]])) { hit = &dtex[dlast[dh][1]]; uint16_t t0 = dlast[dh][0]; dlast[dh][0] = dlast[dh][1]; dlast[dh][1] = t0; }
    else for (int i = 0; i < NDTEX; i++) {
        dtex_t *t = &dtex[i];
        if (DTEX_MATCH(t)) { hit = t; dlast[dh][1] = dlast[dh][0]; dlast[dh][0] = (uint16_t)i; break; }
        if (!t->im.img) { if (victim->im.img) victim = t; }
        else if (victim->im.img && t->last_use < victim->last_use) victim = t;
    }
#undef DTEX_MATCH
    /* safety net (rsx_d3d.c): small textures sampled every 4th frame, reloaded when the sample changed */
    int check = ENVFLAG("MNR_TEX_CHECK");
    int sampled = (check || (ti->w <= 512 && ti->h <= 512)) &&
                  (!hit || g > hit->gen || (hit->sample_flip != rsx_flips && (check || ((rsx_flips + (ti->addr >> 12)) & 3) == 0)));
    /* (not over a page a render target protects: the read would fault) */
    if (sampled && prot_page && ti->bytes)
        for (uint32_t p = ti->addr >> lz_sh, pe = (ti->addr + ti->bytes - 1) >> lz_sh; p <= pe; p++) if (prot_page[p]) { sampled = 0; break; }
    uint64_t sample = sampled ? rsxc_tex_sample(ti, check) : 0;
    if (sampled && hit) {
        if (hit->hash && sample != hit->hash && g <= hit->gen) g = hit->gen + 1;   /* reload it */
        hit->hash = sample; hit->sample_flip = rsx_flips;
    }
    if (hit && g <= hit->gen) { hit->last_use = ++use_clock; return &hit->im; }
    if (!hit) {
        hit = victim; dlast[dh][1] = dlast[dh][0]; dlast[dh][0] = (uint16_t)(victim - dtex);
        vki_destroy(&hit->im);
        memset(hit, 0, sizeof *hit);
        hit->addr = ti->addr; hit->fmt = ti->fmt; hit->w = ti->w; hit->h = ti->h; hit->pitch = ti->pitch; hit->linear = ti->linear; hit->isf = ti->is_float;
        hit->levels = ti->levels ? ti->levels : 1;
        uint32_t lv = hit->levels > max_levels(ti->w, ti->h) ? max_levels(ti->w, ti->h) : hit->levels;
        if (!ti->w || !ti->h || !vki_create(&hit->im, ti->is_float ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM, ti->w, ti->h, 1, lv, 1,
                                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) { memset(hit, 0, sizeof *hit); return NULL; }
    }
    if (lazy_touch(ti->addr, ti->bytes)) g = rsx_range_gen_now(ti->addr, ti->bytes);
    double t0 = plat_seconds(); rsx_gpu_uploads++;
    upload_levels(&hit->im, u, hit->im.levels, 1, 0, ti->is_float ? 16 : 4);
    hit->gen = g; hit->last_use = ++use_clock; hit->hash = sample; hit->sample_flip = rsx_flips;
    rsx_gpu_upload_s += plat_seconds() - t0;
    return &hit->im;
}

/* ------------------------------------------------------------------ pipelines */
enum { PK_RSX, PK_BLIT, PK_FILL };
typedef struct {
    uint64_t vs, fs; uint32_t kind, topo;
    uint32_t blend_en, src_rgb, dst_rgb, op_rgb, src_a, dst_a, op_a, wmask, bias_en;
    uint32_t nslot; VkFormat cfmt[4], dfmt, sfmt;
} pkey_t;
#define NPIPE 8192
/* (p: written by a pipeline worker while pending; the table itself only by the RSX thread) */
static struct { pkey_t k; VkPipeline p; int used; volatile uint32_t pending; } pipes[NPIPE];
static int npipes;
static VkShaderModule int_vs, int_fs_tex, int_fs_col;   /* internal blits */
static VkResult pipe_create(const pkey_t *k, VkPipelineCreateFlags flags, VkPipelineCache cache, VkPipeline *out) {   /* (any thread) */
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, (VkShaderModule)k->vs, "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, (VkShaderModule)k->fs, "main"}};
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    static const VkPrimitiveTopology tp[4] = {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, tp[k->topo & 3]};
    VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.depthClampEnable = k->kind == PK_RSX && vk.depth_clamp;   /* (D3D: DepthClipEnable FALSE) */
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.depthBiasEnable = k->bias_en; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.maxDepthBounds = 1.0f;
    VkPipelineColorBlendAttachmentState cba[4];
    for (uint32_t i = 0; i < 4; i++) {
        int blend = k->blend_en && k->cfmt[i] != VK_FORMAT_UNDEFINED && vk_format_has(k->cfmt[i], VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT);
        cba[i] = (VkPipelineColorBlendAttachmentState){blend, (VkBlendFactor)k->src_rgb, (VkBlendFactor)k->dst_rgb, (VkBlendOp)k->op_rgb,
                                                       (VkBlendFactor)k->src_a, (VkBlendFactor)k->dst_a, (VkBlendOp)k->op_a, k->wmask};
    }
    VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, k->nslot, cba};
    static const VkDynamicState dyn_rsx[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_CULL_MODE,
        VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
        VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP};
    VkPipelineDynamicStateCreateInfo dyn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, k->kind == PK_RSX ? 14 : 2, dyn_rsx};
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, k->nslot, k->cfmt, k->dfmt, k->sfmt};
    VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, flags, 2, st, &vin, &ia, NULL, &vps, &rs, &ms, &ds, &cbs, &dyn,
                                       k->kind == PK_RSX ? vk.pl : vk.pl1};
    *out = VK_NULL_HANDLE;
    VkResult r = vkCreateGraphicsPipelines(vk.dev, cache, 1, &gp, NULL, out);
    if (r != VK_SUCCESS) *out = VK_NULL_HANDLE;
    return r;
}
/* Background pipeline creation (as the shader cache's background compiles, rsx_gpu_common.c). Creating a pipeline the
 * pipeline cache doesn't have costs the driver a compile (milliseconds to tens of ms each; a first visit to a scene
 * makes hundreds), which made first-time scenes hitch. A new RSX pipeline is first tried from the cache alone
 * (VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT, Vulkan 1.3's pipelineCreationCacheControl: cheap); if the
 * driver would have to compile, a worker thread creates it, and meanwhile the policy for shaders still compiling
 * applies: draws into the main scene are skipped, draws into other targets wait for it (rsxc_sh_wait_pending).
 * Each worker creates into a pipeline cache of its own, merged into the main one (saved as shadercache/vk_pipelines.bin)
 * every few seconds when that worker is idle: the driver (NVIDIA's at least) holds a cache's lock for the whole compile,
 * so with one shared cache the RSX thread's cache-only tries and the cache saves waited for the workers' compiles (a
 * cold first race load ran at 7 fps instead of 14 with the synchronous creation).
 * MNR_D3D_SYNC_SHADERS=1 (as for shaders) or MNR_VK_SYNC_PIPELINES=1 creates them in the draw. */
#define PJ_MAX 3
typedef struct pjob { struct pjob *next; int slot; } pjob_t;
static pjob_t *pj_head, *pj_tail; static plat_rwlock_t pj_lock = PLAT_RWLOCK_INIT; static plat_cond_t pj_cv = PLAT_COND_INIT;
static int pj_async = -1;
static volatile long pj_made, pj_us, pj_skipped, pj_waited;   /* MNR_VK_STATS */
static double pj_rsx_s, pj_rsx_max, pj_try_s, pj_try_max, pj_wait_s;   /* MNR_VK_STATS: the RSX thread creating pipelines (and the longest), trying the cache, waiting for workers */
static struct { VkPipelineCache cache; plat_mutex_t lock; volatile long made; long merged; } pjw[PJ_MAX];
static int pj_nw;
static int pipe_worker(void *arg) {
    int w = (int)(intptr_t)arg;
    for (;;) {
        plat_rwlock_lock(&pj_lock);
        while (!pj_head) plat_cond_wait_rw(&pj_cv, &pj_lock, PLAT_INFINITE);
        pjob_t *j = pj_head; pj_head = j->next; if (!pj_head) pj_tail = NULL;
        plat_rwlock_unlock(&pj_lock);
        double t0 = plat_seconds();
        VkPipeline p;
        plat_mutex_lock(&pjw[w].lock);
        pipe_create(&pipes[j->slot].k, 0, pjw[w].cache, &p);
        pjw[w].made++;
        plat_mutex_unlock(&pjw[w].lock);
        PLAT_ATOMIC_ADD(&pj_us, (long)((plat_seconds() - t0) * 1e6)); PLAT_ATOMIC_INC(&pj_made);
        pipes[j->slot].p = p;
        PLAT_FENCE();
        PLAT_ATOMIC_STORE(&pipes[j->slot].pending, 0);
        free(j);
    }
    return 0;
}
static int pipe_async(void) {
    if (pj_async < 0) {
        pj_async = !getenv("MNR_D3D_SYNC_SHADERS") && !getenv("MNR_VK_SYNC_PIPELINES") && vk.cache_ctl;
        if (pj_async) {
            int n = plat_cpu_count() >= 8 ? 3 : 2;   /* (as the shader workers) */
            for (int i = 0; i < n; i++) {
                VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
                if (vkCreatePipelineCache(vk.dev, &ci, NULL, &pjw[pj_nw].cache) != VK_SUCCESS) break;
                plat_mutex_init(&pjw[pj_nw].lock);
                plat_thread_t *h;
                if (!plat_thread_create(&h, pipe_worker, (void *)(intptr_t)pj_nw, 0, 0)) { vkDestroyPipelineCache(vk.dev, pjw[pj_nw].cache, NULL); break; }
                plat_thread_set_priority(h, PLAT_PRIO_BELOW_NORMAL); plat_thread_release(h); pj_nw++;
            }
            if (!pj_nw) pj_async = 0;
        }
    }
    return pj_async;
}
#define PIPE_PENDING ((VkPipeline)(uintptr_t)1)   /* pipe_get: still being created; the draw is skipped */
static VkPipeline pipe_ready(int i) {
    if (!PLAT_ATOMIC_LOAD(&pipes[i].pending)) return pipes[i].p;
    if (!rsxc_sh_wait_pending) { PLAT_ATOMIC_INC(&pj_skipped); return PIPE_PENDING; }
    PLAT_ATOMIC_INC(&pj_waited);
    pjob_t *mine = NULL;   /* still queued (behind others): taken out and created here */
    plat_rwlock_lock(&pj_lock);
    for (pjob_t **pp = &pj_head, *prev = NULL; *pp; prev = *pp, pp = &(*pp)->next)
        if ((*pp)->slot == i) { mine = *pp; *pp = mine->next; if (pj_tail == mine) pj_tail = prev; break; }
    plat_rwlock_unlock(&pj_lock);
    if (mine) {
        double t0 = plat_seconds();
        pipe_create(&pipes[i].k, 0, vk.pcache, &pipes[i].p);
        double dt = plat_seconds() - t0; rsx_gpu_compile_s += dt; pj_rsx_s += dt; if (dt > pj_rsx_max) pj_rsx_max = dt;
        pipes[i].pending = 0; free(mine);
    }
    { double t0 = plat_seconds(); while (PLAT_ATOMIC_LOAD(&pipes[i].pending)) plat_sleep_ms(0); pj_wait_s += plat_seconds() - t0; }
    return pipes[i].p;
}
static VkPipeline pipe_get(const pkey_t *k) {
    uint64_t h = rsxc_hash64(k, sizeof *k, 29);
    for (unsigned i = (unsigned)(h % NPIPE), n = 0; n < NPIPE; n++, i = (i + 1) % NPIPE) {
        if (pipes[i].used && !memcmp(&pipes[i].k, k, sizeof *k)) return pipe_ready((int)i);
        if (!pipes[i].used) {
            if (npipes > NPIPE - 64) return VK_NULL_HANDLE;
            pipes[i].k = *k; pipes[i].used = 1; npipes++;
            static int said; if (npipes % 500 == 0 && said < 20) { said++; printf("[vk] %d pipelines\n", npipes); }
            double t0 = plat_seconds();
            if (k->kind == PK_RSX && pipe_async()) {
                VkPipeline p;
                VkResult r = pipe_create(k, VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT, vk.pcache, &p);   /* in the cache: here */
                double dt = plat_seconds() - t0; rsx_gpu_compile_s += dt; pj_try_s += dt; if (dt > pj_try_max) pj_try_max = dt;
                if (r != VK_PIPELINE_COMPILE_REQUIRED) { pipes[i].p = p; return p; }   /* (or it failed, as a synchronous create would) */
                pjob_t *j = malloc(sizeof *j);
                if (j) {
                    j->slot = (int)i; j->next = NULL;
                    pipes[i].pending = 1;
                    plat_rwlock_lock(&pj_lock);
                    if (pj_tail) pj_tail->next = j; else pj_head = j;
                    pj_tail = j;
                    plat_rwlock_unlock(&pj_lock);
                    plat_cond_signal(&pj_cv);
                    return pipe_ready((int)i);
                }
            }
            pipe_create(k, 0, vk.pcache, &pipes[i].p);
            double dt = plat_seconds() - t0; rsx_gpu_compile_s += dt; pj_rsx_s += dt; if (dt > pj_rsx_max) pj_rsx_max = dt;
            return pipes[i].p;
        }
    }
    return VK_NULL_HANDLE;
}
static void pipe_merge(void) {   /* (RSX thread, at presents) the workers' new pipelines into the main cache */
    static double last; double now = plat_seconds();
    if (now - last < 5) return;
    last = now;
    for (int w = 0; w < pj_nw; w++) {
        if (pjw[w].made == pjw[w].merged || !plat_mutex_trylock(&pjw[w].lock)) continue;   /* (busy compiling: next time) */
        if (vkMergePipelineCaches(vk.dev, vk.pcache, 1, &pjw[w].cache) == VK_SUCCESS) pjw[w].merged = pjw[w].made;
        plat_mutex_unlock(&pjw[w].lock);
    }
}
static VkBlendFactor blend_factor(uint32_t f, int alpha) {   /* (rsx_d3d.c's mapping) */
    switch (f) {
    case 0: return VK_BLEND_FACTOR_ZERO; case 1: return VK_BLEND_FACTOR_ONE;
    case 0x300: return alpha ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_SRC_COLOR;
    case 0x301: return alpha ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 0x302: return VK_BLEND_FACTOR_SRC_ALPHA; case 0x303: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 0x304: return VK_BLEND_FACTOR_DST_ALPHA; case 0x305: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 0x306: return alpha ? VK_BLEND_FACTOR_DST_ALPHA : VK_BLEND_FACTOR_DST_COLOR;
    case 0x307: return alpha ? VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 0x308: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 0x8001: case 0x8003: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 0x8002: case 0x8004: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    default: return VK_BLEND_FACTOR_ONE;
    }
}
static VkBlendOp blend_op(uint32_t e) {
    switch (e) { case 0x800A: return VK_BLEND_OP_SUBTRACT; case 0x800B: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case 0x8007: return VK_BLEND_OP_MIN; case 0x8008: return VK_BLEND_OP_MAX; default: return VK_BLEND_OP_ADD; }
}
static VkStencilOp stencil_op(uint32_t o) {
    switch (o) { case 0: return VK_STENCIL_OP_ZERO; case 0x1E01: return VK_STENCIL_OP_REPLACE; case 0x1E02: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case 0x1E03: return VK_STENCIL_OP_DECREMENT_AND_CLAMP; case 0x150A: return VK_STENCIL_OP_INVERT; case 0x8507: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case 0x8508: return VK_STENCIL_OP_DECREMENT_AND_WRAP; default: return VK_STENCIL_OP_KEEP; }
}

/* ------------------------------------------------------------------ command-buffer state cache */
static struct {
    uint64_t serial; VkPipeline pipe; int dyn_ok, ib;
    VkViewport vp; VkRect2D sc; float bias[2]; uint32_t bc;
    uint32_t cull, ff, dt, dw, dc, ste, srd, swr, sref, sop[2][4];
} cs;
static void cs_check(void) { if (cs.serial != vk_cb_serial) { memset(&cs, 0, sizeof cs); cs.serial = vk_cb_serial; } }
static void cs_internal(void) { cs.pipe = VK_NULL_HANDLE; cs.dyn_ok = 0; }   /* an internal pipeline was bound */

/* ------------------------------------------------------------------ render targets */
static int bind_targets(rt_t *rt, int need_depth) {
    memset(rt, 0, sizeof *rt);
    rsxc_targets_t t; int ok = rsxc_targets(&t);
    rt->aax = t.aax; rt->aay = t.aay;
    if (!ok) return 0;
    rt->w = t.w; rt->h = t.h; rt->nslot = (int)t.n;
    for (uint32_t i = 0; i < t.n; i++) {
        surf_t *s = surf_get(t.addr[i], 0, t.cf, rt->w, rt->h, t.pitch[i], rt->aax, rt->aay, (int)t.swizzled);
        if (!s) continue;
        rt->color[rt->ncolor++] = s; rt->slot[i] = s; surf_drawn(s);
    }
    if (t.zf && need_depth) {   /* a depth buffer only when depth or stencil is used: the zeta registers are often stale otherwise */
        surf_t *s = surf_get(t.zaddr, 1, t.zf, rt->w, rt->h, t.zpitch, rt->aax, rt->aay, (int)t.swizzled);
        if (s && rt->ncolor && (s->pw * rt->color[0]->w != rt->color[0]->pw * s->w || s->ph * rt->color[0]->h != rt->color[0]->ph * s->h)) s = NULL;
        if (s) { rt->depth = s; rt->depth_ro = need_depth == 2; surf_drawn(s); }
    }
    /* a surface can only be one attachment (a stale MRT slot aliasing slot 0: dropped) */
    for (int i = 0; i < rt->nslot; i++) for (int j = 0; j < i; j++) if (rt->slot[i] && rt->slot[i] == rt->slot[j]) rt->slot[i] = NULL;
    {   surf_t *f0 = rt->ncolor ? rt->color[0] : rt->depth;
        rt->sx = f0 ? (float)f0->pw / f0->w : 1.0f; rt->sy = f0 ? (float)f0->ph / f0->h : 1.0f; }
    rt->clip_x0 = t.clip_x0; rt->clip_x1 = t.clip_x1; rt->clip_y0 = t.clip_y0; rt->clip_y1 = t.clip_y1;
    {   surf_t *all[5] = {rt->color[0], rt->color[1], rt->color[2], rt->color[3], rt->depth};
        for (int i = 0; i < 5; i++) if (all[i]) {
            all[i]->draw_seq++; all[i]->drawn_at = ++draw_clock;
            uint32_t yb = rt->clip_y1 > 0 ? (uint32_t)rt->clip_y1 : all[i]->h;
            if (yb > all[i]->h) yb = all[i]->h;
            if (yb > all[i]->dirty_h) all[i]->dirty_h = yb;
        }
    }
    return rt->ncolor || rt->depth;
}
static void rt_area(const rt_t *rt, uint32_t *w, uint32_t *h) {
    uint32_t aw = 0xFFFFFFFF, ah = 0xFFFFFFFF;
    for (int i = 0; i < rt->nslot; i++) if (rt->slot[i]) { if (rt->slot[i]->pw < aw) aw = rt->slot[i]->pw; if (rt->slot[i]->ph < ah) ah = rt->slot[i]->ph; }
    if (rt->depth) { if (rt->depth->pw < aw) aw = rt->depth->pw; if (rt->depth->ph < ah) ah = rt->depth->ph; }
    *w = aw == 0xFFFFFFFF ? 1 : aw; *h = ah == 0xFFFFFFFF ? 1 : ah;
}
static int depth_has_stencil(const surf_t *d) { return d && d->im.fmt != VK_FORMAT_D16_UNORM; }
static void rt_begin(const rt_t *rt) {   /* render into rt's surfaces (continues the render pass when they're the same) */
    uint64_t key[6] = {0};
    for (int i = 0; i < rt->nslot; i++) key[i] = rt->slot[i] ? rt->slot[i]->uid : 0;
    key[4] = rt->depth ? rt->depth->uid : 0; key[5] = (uint64_t)rt->nslot;
    if (vk_rendering && rk_valid && !memcmp(key, rk_cur, sizeof key)) return;
    VkRenderingAttachmentInfo ca[4], da;
    for (int i = 0; i < rt->nslot; i++) {
        ca[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        ca[i].imageView = rt->slot[i] ? rt->slot[i]->im.att : VK_NULL_HANDLE; ca[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; ca[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    da = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    if (rt->depth) { da.imageView = rt->depth->im.att; da.imageLayout = VK_IMAGE_LAYOUT_GENERAL; da.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; da.storeOp = VK_ATTACHMENT_STORE_OP_STORE; }
    uint32_t aw, ah; rt_area(rt, &aw, &ah);
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, {aw, ah}}, 1, 0, (uint32_t)rt->nslot, ca,
                          rt->depth ? &da : NULL, depth_has_stencil(rt->depth) ? &da : NULL};
    {   const surf_t *f = rt->nslot && rt->slot[0] ? rt->slot[0] : rt->depth;   /* (MNR_VK_STATS) */
        vk_pass_tag = f ? (uint64_t)f->w << 48 | (uint64_t)f->h << 32 | f->rsx_fmt << 8 | (rt->depth ? 1 : 0) : 0; }
    vk_render_begin(&ri);
    memcpy(rk_cur, key, sizeof key); rk_valid = 1;
}

/* ------------------------------------------------------------------ internal quad draws (2D blits, channel clears) */
typedef struct { float rect[4], uvr[4], col[4]; } quad_pc_t;   /* rect: x0 y0 x1 y1 in NDC (y down), uvr: u0 v0 u1 v1 */
static const char int_vs_src[] =
    "#version 450\nlayout(push_constant) uniform PC { vec4 rect; vec4 uvr; vec4 col; } pc;\nlayout(location = 0) out vec2 uv;\n"
    "void main() { vec2 t = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1); gl_Position = vec4(mix(pc.rect.xy, pc.rect.zw, t), 0.0, 1.0); uv = mix(pc.uvr.xy, pc.uvr.zw, t); }\n";
static const char int_fs_tex_src[] =
    "#version 450\nlayout(set = 0, binding = 0) uniform sampler2D t;\nlayout(location = 0) in vec2 uv;\nlayout(location = 0) out vec4 o;\n"
    "void main() { o = texture(t, uv); }\n";
static const char int_fs_col_src[] =
    "#version 450\nlayout(push_constant) uniform PC { vec4 rect; vec4 uvr; vec4 col; } pc;\nlayout(location = 0) out vec4 o;\nvoid main() { o = pc.col; }\n";
/* one quad into surface d alone: scissor (x0, y0)-(x1, y1) in image pixels; src: sampled (NULL: pc->col, write mask wm) */
static void quad(surf_t *d, int x0, int y0, int x1, int y1, const quad_pc_t *pc, const vkimg_t *src, VkSampler smp, uint32_t wm) {
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > (int)d->pw) x1 = (int)d->pw; if (y1 > (int)d->ph) y1 = (int)d->ph;
    if (x1 <= x0 || y1 <= y0) return;
    pkey_t k; memset(&k, 0, sizeof k);
    k.kind = src ? PK_BLIT : PK_FILL; k.topo = 3; k.vs = (uint64_t)int_vs; k.fs = (uint64_t)(src ? int_fs_tex : int_fs_col);
    k.wmask = wm; k.nslot = 1; k.cfmt[0] = d->im.fmt;
    VkPipeline p = pipe_get(&k);
    if (!p) return;
    rt_t rt; memset(&rt, 0, sizeof rt); rt.nslot = 1; rt.slot[0] = d;
    rk_valid = 0; rt_begin(&rt); rk_valid = 0;   /* (a one-off pass: the next draw starts its own) */
    cs_check();
    vkCmdBindPipeline(vk_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    cs_internal();
    VkViewport vp = {0, 0, (float)d->pw, (float)d->ph, 0, 1};
    VkRect2D sc = {{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    vkCmdSetViewport(vk_cb, 0, 1, &vp); vkCmdSetScissor(vk_cb, 0, 1, &sc);
    if (src) {
        VkDescriptorImageInfo ii = {smp, src->view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
        vk.PushDescriptorSet(vk_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pl1, 0, 1, &w);
    }
    vkCmdPushConstants(vk_cb, vk.pl1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof *pc, pc);
    vkCmdDraw(vk_cb, 4, 1, 0, 0);
    vk_render_end();
}

/* ------------------------------------------------------------------ occlusion queries
 * One logical query (the common code's 0..63) is one or more Vulkan queries: a query can't stay active across command
 * buffers, so a submit while counting ends the running segment and the next command buffer starts another. */
#define ZQ_PHYS 1024
static VkQueryPool qpool;
static struct { int seg[16]; uint64_t ser[16]; int nseg; } zq[64];
static int zq_active = -1, zq_phys = -1, phys_free[ZQ_PHYS], nphys_free;
static void seg_begin(int i) {   /* (outside rendering) */
    zq_phys = -1;
    if (!nphys_free || zq[i].nseg >= 16) return;
    int p = phys_free[--nphys_free];
    vkCmdResetQueryPool(vk_cb, qpool, (uint32_t)p, 1);
    vkCmdBeginQuery(vk_cb, qpool, (uint32_t)p, vk.precise_occ ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    zq[i].seg[zq[i].nseg] = p; zq[i].ser[zq[i].nseg] = vk_cb_serial; zq[i].nseg++; zq_phys = p;
}
static void seg_end(void) { if (zq_phys < 0) return; vk_render_end(); vkCmdEndQuery(vk_cb, qpool, (uint32_t)zq_phys); zq_phys = -1; }
static void zq_hook_end(void) { if (zq_active >= 0) seg_end(); }
static void zq_hook_begin(void) { if (zq_active >= 0) seg_begin(zq_active); }
static int zq_begin(int i) {
    if (!gpu_ok()) return 0;
    for (int k = 0; k < zq[i].nseg; k++) phys_free[nphys_free++] = zq[i].seg[k];
    zq[i].nseg = 0;
    vk_xfer();
    seg_begin(i);
    if (zq_phys < 0) return 0;
    zq_active = i;
    return 1;
}
static void zq_end(int i) { (void)i; seg_end(); zq_active = -1; }
static int zq_get(int i, int block, uint64_t *out) {
    uint64_t sum = 0;
    for (int k = 0; k < zq[i].nseg; k++) if (!vk_serial_done(zq[i].ser[k])) { if (!block) return 0; vk_wait_serial(zq[i].ser[k]); }
    for (int k = 0; k < zq[i].nseg; k++) {
        uint64_t v = 0;
        VkResult r = vkGetQueryPoolResults(vk.dev, qpool, (uint32_t)zq[i].seg[k], 1, 8, &v, 8, VK_QUERY_RESULT_64_BIT | (block ? VK_QUERY_RESULT_WAIT_BIT : 0));
        if (r != VK_SUCCESS) { if (!block || vk_lost) return 0; }
        sum += v;
    }
    *out = sum;
    return 1;
}
static const rsxc_zq_ops_t vk_zq = {zq_begin, zq_end, zq_get};

/* ------------------------------------------------------------------ draw */
typedef rsx_gpu_draw_cb_t draw_cb_t;
typedef rsx_gpu_fpd_cb_t fpd_cb_t;
typedef struct { uint32_t addr, size; VkDeviceSize off; uint64_t pos, gen, sample; } vc_t;
static vc_t vcache[16384];
static unsigned vc_slot(uint32_t addr, uint32_t size) { return ((addr >> 4) ^ (addr >> 17) ^ size * 2654435761u) & 16383; }
static const fp_insn_t *fp_prog;
#define droplog rsxc_droplog
static uint8_t *salloc(uint32_t n, VkDeviceSize al, VkDeviceSize *off) { return vkr_alloc(&sring, n, (uint32_t)al, off); }

int rsx_gpu_draw(unsigned prim, const uint32_t *elems, uint32_t nelems) {
    if (!gpu_ok()) return 0;
    lazy_fixup();
    if (rsxc_zq_running) rsx_gpu_zq_draws++;
    rt_t rt;
    int zuse = (REG(0x0A74) & 1) || (REG(0x0328) & 1);
    int zwrite = ((REG(0x0A74) & 1) && (REG(0x0A70) & 1)) || ((REG(0x0328) & 1) && ((REG(0x0348) & 1) ||   /* two-sided stencil: taken as writing */
                 ((REG(0x032C) & 0xFF) && (REG(0x033C) != 0x1E00 || REG(0x0340) != 0x1E00 || REG(0x0344) != 0x1E00))));
    if (ENVFLAG("MNR_D3D_NO_RO_DEPTH")) zwrite = 1;
    if (!bind_targets(&rt, zuse ? (zwrite ? 1 : 2) : 0)) { droplog("no targets", prim, nelems, REG(0x0208)); return 1; }
    /* shaders still compiling in the background: the main scene skips this draw, other targets wait */
    rsxc_sh_skip = 0; rsxc_sh_wait_pending = !(rt.ncolor && rt.color[0]->w >= 1280 && rt.color[0]->h >= 720);
    VkShaderModule vs = get_vs();
    uint32_t ctl = REG(0x1D60), fp_addr = rsx_fp_addr();
    int nfp = rsxc_fp_cached(fp_addr, &fp_prog), nconst = 0;
    uint8_t dims[16]; rsx_texinfo_t ti[16]; int ten[16];
    for (int u = 0; u < 16; u++) {
        ten[u] = rsx_tex_info(u, &ti[u]); dims[u] = ten[u] ? (uint8_t)ti[u].dims : 2;
        /* depth formats on a depth surface: shadow-map compare (TEXTURE_ADDRESS bits 28..31 the function) */
        if (ten[u] && ti[u].dims == 2 && ti[u].fmt >= 0x90 && ti[u].fmt <= 0x93 && surf_find(ti[u].addr, 1)) dims[u] |= 0x80;
    }
    VkShaderModule ps = get_ps(fp_addr, fp_prog, nfp, ctl, dims, &nconst);
    if (!vs || !ps) { if (rsxc_sh_skip) { PLAT_ATOMIC_INC(&rsx_gpu_sh_skipped); return 1; }
        if (!vs) rsx_gpu_skip_vs++; else rsx_gpu_skip_ps++; droplog(!vs ? "no VS" : "no PS", prim, nelems, 0); return 1; }
    int tp; uint32_t count = rsxc_to_list(prim, elems, nelems, &tp);
    const uint32_t *tri_idx = rsxc_idx;
    if (!count) { droplog("no elements", prim, nelems, 0); return 1; }
    if (tp == RSXC_TOPO_POINTS && !vk.maint5) { droplog("points", prim, nelems, 0); return 1; }   /* (point size: needs maintenance5) */
    uint32_t lo = 0xFFFFFFFF, hi = 0;
    rsxc_idx_range(tri_idx, count, &lo, &hi);
    if (hi - lo > 4u << 20) { droplog("index range", prim, nelems, hi - lo); return 1; }

    /* textures first: uploads, copies and write-backs must come before the render pass */
    fpd_cb_t fd; memset(&fd, 0, sizeof fd);
    VkDescriptorImageInfo img[16]; int nimg = 0, iu[16];
    uint32_t fp_tex_used = rsxc_fp_tex_used(fp_prog, nfp);
    for (int u = 0; u < 16; u++) {
        if (!(fp_tex_used >> u & 1)) continue;
        uint32_t is_surf = 0, is_depth = 0;
        const vkimg_t *im = ten[u] ? tex_img(u, &ti[u], &rt, &is_surf, &is_depth) : NULL;
        /* the image must be what the shader declares (sampler2D / 3D / Cube / 2DShadow) */
        int want_depth = (dims[u] & 0x80) != 0;
        VkImageViewType vt = dims[u] == 3 ? VK_IMAGE_VIEW_TYPE_3D : dims[u] == 6 ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
        if (im && (im->vtype != vt || (want_depth && im->aspect == VK_IMAGE_ASPECT_COLOR_BIT))) im = NULL;
        if (!im) { im = want_depth ? &dummydepth : vt == VK_IMAGE_VIEW_TYPE_3D ? &dummy3d : vt == VK_IMAGE_VIEW_TYPE_CUBE ? &dummycube : &dummy2d; is_surf = is_depth = 0; }
        if (!ten[u]) memset(&ti[u], 0, sizeof ti[u]);   /* (a disabled unit: zeros, nearest, clamped) */
        VkSampler smp = want_depth ? shadow_sampler(&ti[u], ten[u] ? REG(0x1A08 + 0x20 * u) >> 28 : 0, im->fmt) : tex_sampler(&ti[u], im->fmt);
        img[nimg] = (VkDescriptorImageInfo){smp, im->view, VK_IMAGE_LAYOUT_GENERAL}; iu[nimg++] = u;
        if (!ten[u]) continue;
        fd.remap[u][0] = ti[u].remap & 0xFF; fd.remap[u][1] = (ti[u].remap >> 8) & 0xFF;
        fd.remap[u][2] = is_surf && !is_depth;
        if (fd.remap[u][2]) { surf_t *cs_ = surf_find(ti[u].addr, 0); if (cs_ && cs_->rsx_fmt == 9) fd.remap[u][2] = 2; }   /* B8 target: broadcast */
        fd.remap[u][3] = is_depth ? (ti[u].fmt == 0x85 ? 2 : 1) : 0;
        float sx = ti[u].unnorm ? 1.0f / ti[u].w : 1.0f, sy = ti[u].unnorm ? 1.0f / ti[u].h : 1.0f;
        if (is_surf) {
            surf_t *s = surf_find(ti[u].addr, (int)is_depth);
            if (s) {
                uint32_t ew = ti[u].w * s->aa_x <= s->w ? ti[u].w * s->aa_x : ti[u].w, eh = ti[u].h * s->aa_y <= s->h ? ti[u].h * s->aa_y : ti[u].h;
                sx *= (float)ew / s->w; sy *= (float)eh / s->h;
            }
        }
        fd.tex_size[u][0] = sx; fd.tex_size[u][1] = sy;
    }
    /* vertex data rendered on the GPU (terrain positions drawn into a half-float target): write such targets back */
    draw_cb_t dc; rsxc_vtx_t vl;
    rsxc_vertex_layout(lo, hi, &dc, &vl);
    rsxc_span_t *span = vl.span, *grp = vl.grp; int ngrp = vl.ngrp, *gidx = vl.gidx;
    int wrote_back = 0;
    {   surf_t *dl[NSURF]; int nd = 0;
        nd = surf_dirty_list(dl);
        for (int i = 0; i < nd; i++) {   /* (against the merged runs of memory, which are few, not all 16 attributes) */
            surf_t *o = dl[i]; uint32_t a0 = o->addr, a1 = a0 + surf_dirty_bytes(o);
            for (int k = 0; k < ngrp; k++)
                if (a0 < grp[k].addr + grp[k].size && grp[k].addr < a1 && o->gpu_dirty) { wb_why = 8; surf_writeback(o); wrote_back = 1; break; }
        }
        for (int k = 0; k < ngrp; k++) if (grp[k].size && lazy_touch(grp[k].addr, grp[k].size)) wrote_back = 1;   /* (copied below) */
    }
    { rsx_gpu_vbytes += vl.total; for (int k = 0; k < ngrp; k++) if (grp[k].size >= 16384) rsx_gpu_vbig += grp[k].size; }
    /* vertex cache (rsx_d3d.c): a run already in the ring, unchanged since and not yet overwritten, is used from there */
    VkDeviceSize gabs[16]; uint32_t gnew[16], newtotal = 0; uint64_t gg[16], gs[16], gpos[16]; int need[16];
    {   uint64_t old = ENVFLAG("MNR_NO_VCACHE") || wrote_back ? UINT64_MAX : rsx_ww_gen_after(rsx_ww_scans() - 3);
        for (int k = 0; k < ngrp; k++) {
            need[k] = 1; gg[k] = UINT64_MAX;
            if (old != UINT64_MAX && (grp[k].addr >= 0xC0000000u || grp[k].size >= 1024)) {   /* (small runs in main memory: copied) */
                uint64_t g = rsx_range_gen_vtx(grp[k].addr, grp[k].size, &gs[k]); vc_t *e = &vcache[vc_slot(grp[k].addr, grp[k].size)];
                if (e->addr == grp[k].addr && e->size == grp[k].size && e->gen == g && e->sample == gs[k] && g < old && vkr_intact(&vring, e->pos)) { gabs[k] = e->off; gpos[k] = e->pos; need[k] = 0; }
                gg[k] = g;
            }
            if (need[k]) { gnew[k] = newtotal; newtotal += (grp[k].size + 3) & ~3u; }
        }
        if (newtotal) {
            VkDeviceSize voff = 0;
            uint8_t *dst = vkr_alloc(&vring, newtotal + 4, 16, &voff);
            int lost = 0;
            for (int k = 0; dst && k < ngrp; k++) if (!need[k] && !vkr_intact(&vring, gpos[k])) lost = 1;
            if (lost) {   /* this upload reached what it was going to reuse: copy everything */
                newtotal = 0; for (int k = 0; k < ngrp; k++) { need[k] = 1; gnew[k] = newtotal; newtotal += (grp[k].size + 3) & ~3u; }
                dst = vkr_alloc(&vring, newtotal + 4, 16, &voff);
            }
            if (!dst) { droplog("vertex ring", prim, nelems, newtotal); return 1; }
            uint64_t base = vring.last;
            for (int k = 0; k < ngrp; k++) if (need[k]) {
                memcpy(dst + gnew[k], gp(grp[k].addr), grp[k].size); gabs[k] = voff + gnew[k]; gpos[k] = base + gnew[k];
                if (gg[k] != UINT64_MAX) { vc_t *e = &vcache[vc_slot(grp[k].addr, grp[k].size)]; e->addr = grp[k].addr; e->size = grp[k].size; e->pos = gpos[k]; e->gen = gg[k]; e->sample = gs[k]; e->off = gabs[k]; }
            }
        }
    }
    for (int a = 0; a < 16; a++) if (dc.afmt[a][3]) dc.abase[a][0] += (int32_t)(gabs[gidx[a]] - grp[gidx[a]].off);
    VkDeviceSize eoff, doff, voff_c, foff, fdoff;
    uint8_t *ep = salloc(count * 4, 4, &eoff);
    if (!ep) { droplog("element ring", prim, nelems, count); return 1; }
    memcpy(ep, tri_idx, count * 4);
    dc.vb_words = (uint32_t)(vring.b.size / 4);   /* (the shaders' bounds check) */
    for (int k = 0; k < 4; k++) {
        dc.vscale[k] = u2f(REG(0x0A30 + 4 * k)) * (k == 0 ? rt.aax : k == 1 ? rt.aay : 1);
        dc.voff[k] = u2f(REG(0x0A20 + 4 * k)) * (k == 0 ? rt.aax : k == 1 ? rt.aay : 1);
    }
    float uix = rt.sx != rt.sy ? rsxc_ui_xscale(REG(0x1EA0) & 511, rt.sx, rt.sy) : 1.0f;   /* MNR_ASPECT: menus and HUD stay 16:9 */
    float uiy = rt.sx != rt.sy ? rsxc_ui_yscale(REG(0x1EA0) & 511, rt.sx, rt.sy) : 1.0f;
    dc.vscale[0] *= uix; dc.vscale[1] *= uiy;
    dc.surf[0] = (float)rt.w; dc.surf[1] = (float)rt.h;
    uint8_t *dp = salloc(sizeof dc, ubo_al, &doff); if (!dp) return 1;
    memcpy(dp, &dc, sizeof dc);
    int ci = 0; for (int i = 0; i < nfp; i++) if (fp_prog[i].has_const) ci++;
    uint32_t fcn = (uint32_t)(ci > nconst ? ci : nconst); if (!fcn) fcn = 1;
    float *fc = (float *)salloc(fcn * 16, ubo_al, &foff); if (!fc) return 1;
    { int k = 0; for (int i = 0; i < nfp; i++) if (fp_prog[i].has_const) memcpy(fc + 4 * k++, fp_prog[i].constant, 16);
      if ((uint32_t)k < fcn) memset(fc + 4 * k, 0, (fcn - (uint32_t)k) * 16); }
    fd.wps[0] = 1.0f / rt.sx; fd.wps[1] = 1.0f / rt.sy;
    fd.alpha_ref[0] = (REG(0x030C) & 0xFF) / 255.0f;
    fd.alpha_func[0] = REG(0x0308) & 0xF; fd.alpha_func[1] = REG(0x0304) & 1;
    { fd.alpha_func[2] = ENVFLAG("MNR_D3D_FLAT") && (REG(0x0A74) & 1); static uint32_t dn; fd.alpha_func[3] = ++dn % 997; }
    uint8_t *fdp = salloc(sizeof fd, ubo_al, &fdoff); if (!fdp) return 1;
    memcpy(fdp, &fd, sizeof fd);
    /* the vertex constants: uploaded when they changed (or the ring moved past them), last (no allocation after the check) */
    static uint32_t vpc_gen = 0xFFFFFFFF; static uint64_t vpc_pos; static VkDeviceSize vpc_off;
    if (rsx_vpc_gen != vpc_gen || !vkr_intact(&sring, vpc_pos)) {
        uint8_t *p = salloc(468 * 16, ubo_al, &voff_c); if (!p) return 1;
        memcpy(p, rsx_vpc, 468 * 16); vpc_gen = rsx_vpc_gen; vpc_off = voff_c; vpc_pos = sring.last;
    }
    /* older ring data this draw reads (after the last allocation: one may have submitted the command buffer) */
    vkr_ref(&sring, vpc_pos);
    for (int k = 0; k < ngrp; k++) if (!need[k]) vkr_ref(&vring, gpos[k]);

    /* state -> pipeline + dynamic state */
    rsxc_state_t st; rsxc_state(&st, rt.ncolor ? rt.color[0]->rsx_fmt : 0);
    pkey_t k; memset(&k, 0, sizeof k);
    k.kind = PK_RSX; k.vs = (uint64_t)vs; k.fs = (uint64_t)ps; k.topo = (uint32_t)tp;
    k.blend_en = st.blend_en; k.wmask = st.wmask; k.bias_en = st.offset_en;
    if (st.blend_en) {
        k.src_rgb = blend_factor(st.src_rgb, 0); k.dst_rgb = blend_factor(st.dst_rgb, 0); k.op_rgb = blend_op(st.eq_rgb);
        k.src_a = blend_factor(st.src_a, 1); k.dst_a = blend_factor(st.dst_a, 1); k.op_a = blend_op(st.eq_a);
    }
    k.nslot = (uint32_t)rt.nslot;
    for (int i = 0; i < rt.nslot; i++) k.cfmt[i] = rt.slot[i] ? rt.slot[i]->im.fmt : VK_FORMAT_UNDEFINED;
    if (rt.depth) { k.dfmt = rt.depth->im.fmt; k.sfmt = depth_has_stencil(rt.depth) ? rt.depth->im.fmt : VK_FORMAT_UNDEFINED; }
    VkPipeline pipe = pipe_get(&k);
    if (pipe == PIPE_PENDING) { PLAT_ATOMIC_INC(&rsx_gpu_sh_skipped); return 1; }   /* (counted with the shaders' skips, [perf]) */
    if (!pipe) { droplog("pipeline", prim, nelems, 0); return 1; }

    rt_begin(&rt);
    cs_check();
    if (cs.pipe != pipe) { vkCmdBindPipeline(vk_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); cs.pipe = pipe; }
    {   uint32_t aw, ah; rt_area(&rt, &aw, &ah);
        float vw = rt.w * rt.sx, vh = rt.h * rt.sy;
        VkViewport vp = {0, vh, vw, -vh, 0, 1};   /* negative height: gl_Position is D3D clip space */
        int x0 = (int)(rt.clip_x0 * rt.sx), y0 = (int)(rt.clip_y0 * rt.sy), x1 = (int)ceilf(rt.clip_x1 * rt.sx), y1 = (int)ceilf(rt.clip_y1 * rt.sy);
        if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > (int)aw) x1 = (int)aw; if (y1 > (int)ah) y1 = (int)ah;
        if (uix != 1.0f) rsxc_ui_clip(uix, vw, &x0, &x1);   /* (in the middle, clipped to it) */
        if (uiy != 1.0f) rsxc_ui_clip(uiy, vh, &y0, &y1);
        if (x1 < x0) x1 = x0; if (y1 < y0) y1 = y0;
        VkRect2D sc = {{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
        if (!cs.dyn_ok || memcmp(&vp, &cs.vp, sizeof vp)) { vkCmdSetViewport(vk_cb, 0, 1, &vp); cs.vp = vp; }
        if (!cs.dyn_ok || memcmp(&sc, &cs.sc, sizeof sc)) { vkCmdSetScissor(vk_cb, 0, 1, &sc); cs.sc = sc; }
    }
    {   float bias[2] = {st.offset_en ? st.offset_bias : 0, st.offset_en ? st.offset_factor : 0};
        if (!cs.dyn_ok || memcmp(bias, cs.bias, sizeof bias)) { vkCmdSetDepthBias(vk_cb, bias[0], 0, bias[1]); memcpy(cs.bias, bias, sizeof bias); }
        uint32_t bc = st.blend_color;
        if (!cs.dyn_ok || bc != cs.bc) { float bf[4] = {((bc >> 16) & 255) / 255.f, ((bc >> 8) & 255) / 255.f, (bc & 255) / 255.f, (bc >> 24) / 255.f}; vkCmdSetBlendConstants(vk_cb, bf); cs.bc = bc; }
        uint32_t cull = st.cull == 1 ? VK_CULL_MODE_FRONT_BIT : st.cull == 2 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
        if (!cs.dyn_ok || cull != cs.cull) { vk.SetCullMode(vk_cb, cull); cs.cull = cull; }
        uint32_t ff = st.front_ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
        if (!cs.dyn_ok || ff != cs.ff) { vk.SetFrontFace(vk_cb, (VkFrontFace)ff); cs.ff = ff; }
        uint32_t dt = st.depth_en && rt.depth, dw = st.depth_write && rt.depth && !rt.depth_ro, dcmp = st.depth_func & 7;
        if (!cs.dyn_ok || dt != cs.dt) { vk.SetDepthTestEnable(vk_cb, dt); cs.dt = dt; }
        if (!cs.dyn_ok || dw != cs.dw) { vk.SetDepthWriteEnable(vk_cb, dw); cs.dw = dw; }
        if (!cs.dyn_ok || dcmp != cs.dc) { vk.SetDepthCompareOp(vk_cb, (VkCompareOp)dcmp); cs.dc = dcmp; }
        uint32_t ste = st.stencil_en && depth_has_stencil(rt.depth);
        if (!cs.dyn_ok || ste != cs.ste) { vk.SetStencilTestEnable(vk_cb, ste); cs.ste = ste; }
        uint32_t swr = rt.depth_ro ? 0 : st.stencil_write;
        if (!cs.dyn_ok || st.stencil_read != cs.srd) { vkCmdSetStencilCompareMask(vk_cb, VK_STENCIL_FACE_FRONT_AND_BACK, st.stencil_read); cs.srd = st.stencil_read; }
        if (!cs.dyn_ok || swr != cs.swr) { vkCmdSetStencilWriteMask(vk_cb, VK_STENCIL_FACE_FRONT_AND_BACK, swr); cs.swr = swr; }
        if (!cs.dyn_ok || st.stencil_ref != cs.sref) { vkCmdSetStencilReference(vk_cb, VK_STENCIL_FACE_FRONT_AND_BACK, st.stencil_ref); cs.sref = st.stencil_ref; }
        uint32_t so[2][4] = {{st.front.fail, st.front.zpass, st.front.zfail, st.front.func}, {st.back.fail, st.back.zpass, st.back.zfail, st.back.func}};
        for (int f = 0; f < 2; f++) if (!cs.dyn_ok || memcmp(so[f], cs.sop[f], sizeof so[f])) {
            vk.SetStencilOp(vk_cb, f ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT, stencil_op(so[f][0]), stencil_op(so[f][1]), stencil_op(so[f][2]), (VkCompareOp)(so[f][3] & 7));
            memcpy(cs.sop[f], so[f], sizeof so[f]);
        }
        cs.dyn_ok = 1;
    }
    {   VkDescriptorBufferInfo bi[5] = {{sring.b.buf, vpc_off, 468 * 16}, {sring.b.buf, doff, sizeof dc}, {vring.b.buf, 0, vring.b.size},
                                        {sring.b.buf, foff, fcn * 16}, {sring.b.buf, fdoff, sizeof fd}};
        static const uint32_t bb[5] = {0, 1, 2, 4, 5};
        static const VkDescriptorType bt[5] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                               VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
        VkWriteDescriptorSet w[21]; int nw = 0;
        for (int i = 0; i < 5; i++) w[nw++] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, bb[i], 0, 1, bt[i], NULL, &bi[i], NULL};
        for (int i = 0; i < nimg; i++) w[nw++] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 16u + (uint32_t)iu[i], 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &img[i], NULL, NULL};
        vk.PushDescriptorSet(vk_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pl, 0, (uint32_t)nw, w);
    }
    if (!cs.ib) { vkCmdBindIndexBuffer(vk_cb, sring.b.buf, 0, VK_INDEX_TYPE_UINT32); cs.ib = 1; }
    vkCmdDrawIndexed(vk_cb, count, 1, (uint32_t)(eoff / 4), 0, 0);   /* (indexed: a vertex shared by several triangles is computed once) */
    return 1;
}

/* ------------------------------------------------------------------ clears */
int rsx_gpu_clear(uint32_t mask) {
    if (!gpu_ok()) return 0;
    lazy_fixup();
    rt_t rt;
    if (!bind_targets(&rt, (mask & 3) ? 1 : 0)) return 1;
    int x0 = (int)(rt.clip_x0 * rt.sx), y0 = (int)(rt.clip_y0 * rt.sy), x1 = (int)ceilf(rt.clip_x1 * rt.sx), y1 = (int)ceilf(rt.clip_y1 * rt.sy);
    uint32_t c = REG(0x1D90);
    float col[4] = {((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, (c >> 24) / 255.f};
    /* a bit per channel (0x10 R, 0x20 G, 0x40 B, 0x80 A): some channels only = a quad with a write mask */
    uint32_t wm = (mask & 0x10 ? 1u : 0) | (mask & 0x20 ? 2u : 0) | (mask & 0x40 ? 4u : 0) | (mask & 0x80 ? 8u : 0);
    if ((mask & 0xF0) && wm != 0xF) {
        quad_pc_t pc = {{-1, -1, 1, 1}, {0, 0, 1, 1}, {col[0], col[1], col[2], col[3]}};
        for (int i = 0; i < rt.ncolor; i++) quad(rt.color[i], x0, y0, x1, y1, &pc, NULL, VK_NULL_HANDLE, wm);
    }
    int do_color = (mask & 0xF0) && wm == 0xF && rt.ncolor, do_depth = (mask & 3) && rt.depth;
    if (!do_color && !do_depth) return 1;
    rt_begin(&rt);
    uint32_t aw, ah; rt_area(&rt, &aw, &ah);
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > (int)aw) x1 = (int)aw; if (y1 > (int)ah) y1 = (int)ah;
    VkClearAttachment ca[5]; uint32_t n = 0;
    if (do_color && x1 > x0 && y1 > y0) {
        for (int i = 0; i < rt.nslot; i++) if (rt.slot[i]) {
            ca[n] = (VkClearAttachment){VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)i, {.color = {{col[0], col[1], col[2], col[3]}}}};
            n++;
        }
        VkClearRect r = {{{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}}, 0, 1};
        if (n) vkCmdClearAttachments(vk_cb, n, ca, 1, &r);
    }
    if (do_depth) {   /* (the whole buffer, as D3D's ClearDepthStencilView) */
        uint32_t z = REG(0x1D8C);
        float depth = rt.depth->rsx_fmt == 1 ? (z & 0xFFFF) / 65535.0f : (z >> 8) / 16777215.0f;
        VkImageAspectFlags asp = (mask & 1 ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (mask & 2 && depth_has_stencil(rt.depth) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        VkClearAttachment da = {asp, 0, {.depthStencil = {depth, z & 0xFF}}};
        VkClearRect r = {{{0, 0}, {aw, ah}}, 0, 1};
        if (asp) vkCmdClearAttachments(vk_cb, 1, &da, 1, &r);
    }
    return 1;
}
void rsx_gpu_reload_range(uint32_t addr, uint32_t size) {
    if (!gpu_ok()) return;
    lazy_fixup();
    for (int i = 0; i < NSURF; i++) {
        surf_t *s = &surfs[i];
        if (s->im.img && addr < s->addr + surf_bytes(s) && s->addr < addr + size) {
            surf_load_why = 2; surf_load(s); s->gpu_dirty = 0; s->dirty_h = 0; s->guest_gen = rsx_range_gen_now(s->addr, surf_bytes(s));
        }
    }
}

/* ------------------------------------------------------------------ 2D engine (NV3089 scaled image) */
static int blit_gpu(uint32_t src, uint32_t spitch, uint32_t sfmt, uint32_t sw, uint32_t sh, float u0, float v0, float dsdx, float dtdy,
                    uint32_t dst, uint32_t dpitch, uint32_t dfmt, int ox, int oy, int ow, int oh, int cx, int cy, int cw, int ch, uint32_t interp) {
    surf_t *s = surf_find(src, 0);
    if (!s || s->depth || sfmt == 7 || dfmt == 4) return 0;   /* only 32-bit colour surfaces on the GPU path */
    if (ENVFLAG("MNR_D3D_CPUBLIT")) return 0;
    {   /* the CPU or an SPU may have written the source since the GPU last had it */
        uint64_t g = surf_gen(s, s->addr, surf_bytes(s), 1);
        if (g > s->guest_gen) { surf_load_why = 1; surf_load(s); if (g > s->guest_gen) s->guest_gen = g; s->gpu_dirty = 0; s->dirty_h = 0; }
    }
    (void)spitch; (void)sw; (void)sh;
    uint32_t dw = (uint32_t)(ox + ow > cx + cw ? ox + ow : cx + cw), dh = (uint32_t)(oy + oh > cy + ch ? oy + oh : cy + ch);
    surf_t *d = surf_find(dst, 0);
    if (!d || d->w < dw || d->h < dh) d = surf_get(dst, 0, 8, d && d->w > dw ? d->w : dw, d && d->h > dh ? d->h : dh, dpitch, 1, 1, 0);
    if (!d || d == s) return 0;
    if (d->im.fmt != VK_FORMAT_R8G8B8A8_UNORM && !vk_format_has(d->im.fmt, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) return 0;
    float bsx = (float)d->pw / d->w, bsy = (float)d->ph / d->h;
    int x0 = (int)((cx > ox ? cx : ox) * bsx), y0 = (int)((cy > oy ? cy : oy) * bsy);
    int x1 = (int)ceilf((cx + cw < ox + ow ? cx + cw : ox + ow) * bsx), y1 = (int)ceilf((cy + ch < oy + oh ? cy + ch : oy + oh) * bsy);
    quad_pc_t pc = {{ox / (float)d->w * 2 - 1, oy / (float)d->h * 2 - 1, (ox + ow) / (float)d->w * 2 - 1, (oy + oh) / (float)d->h * 2 - 1},
                    {u0 / s->w, v0 / s->h, (u0 + ow * dsdx) / s->w, (v0 + oh * dtdy) / s->h}, {0, 0, 0, 0}};
    VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = interp ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; sci.maxAnisotropy = 1;
    quad(d, x0, y0, x1, y1, &pc, &s->im, sampler_get(&sci), 0xF);
    {   int yb = oy + oh < cy + ch ? oy + oh : cy + ch; if (yb < 0) yb = 0; if ((uint32_t)yb > d->h) yb = (int)d->h;
        if ((uint32_t)yb > d->dirty_h) d->dirty_h = (uint32_t)yb; }
    surf_drawn(d); d->last_use = ++use_clock;
    return 1;
}

int rsx_gpu_blit(uint32_t src, uint32_t spitch, uint32_t sfmt, uint32_t sw, uint32_t sh, float u0, float v0, float dsdx, float dtdy,
                 uint32_t dst, uint32_t dpitch, uint32_t dfmt, int ox, int oy, int ow, int oh, int cx, int cy, int cw, int ch, uint32_t interp) {
    if (!gpu_ok()) return 0;
    lazy_fixup();
    if (blit_gpu(src, spitch, sfmt, sw, sh, u0, v0, dsdx, dtdy, dst, dpitch, dfmt, ox, oy, ow, oh, cx, cy, cw, ch, interp)) return 1;
    /* rsx.c does it on the CPU: flushes the source (rsx_gpu_flush_range), writes the destination, reloads it */
    if (oy + oh > 0) lazy_touch(dst, dpitch * (uint32_t)(oy + oh));
    return 0;
}

/* ------------------------------------------------------------------ presentation */
static vkimg_t upl; static uint32_t upl_w, upl_h;
void rsx_gpu_present(uint32_t buffer) {
    rsx_gpu_zpass_poll();
    if (!gpu_ok()) return;
    rsx_gpu_sync();
    rsx_display_t d = rsx_display[buffer & 7];
    uint32_t addr = RSX_LOCAL_BASE + d.offset;
    surf_t *s = surf_find(addr, 0);
    const vkimg_t *src = NULL; uint32_t sw = 0, sh = 0;
    if (s) {   /* a GPU surface: shown as is (the displayed width in samples) */
        src = &s->im;
        sw = d.width * s->aa_x * s->pw / s->w; sh = d.height * s->aa_y * s->ph / s->h;
        if (sw > s->pw || !sw) sw = s->pw; if (sh > s->ph || !sh) sh = s->ph;
    } else if (d.width && d.height && d.width <= 4096 && d.height <= 4096) {   /* CPU-written display buffer: upload */
        if (upl_w != d.width || upl_h != d.height) {
            vki_destroy(&upl); upl_w = upl_h = 0;
            if (vki_create(&upl, VK_FORMAT_R8G8B8A8_UNORM, d.width, d.height, 1, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) { upl_w = d.width; upl_h = d.height; }
        }
        if (upl_w) {
            stage_t st;
            if (stage(d.width * d.height * 4, &st)) {
                flush_range_count(addr, d.pitch * d.height); lazy_touch(addr, d.pitch * d.height);
                uint8_t *buf = rsxc_display_rgba(addr, &d);
                memcpy(st.p, buf, (size_t)d.width * d.height * 4); free(buf);
                VkBufferImageCopy r = {st.off, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {d.width, d.height, 1}};
                copy_in(&upl, &st, &r, 1);
                src = &upl; sw = d.width; sh = d.height;
            }
        }
    }
    {   /* [vk] present: where the shown pictures came from, every 300 flips for the first 3000 (MNR_PRESENT_LOG=1: always);
         * a window that stays black (macOS) shows whether frames had no picture or never reached the swap chain */
        static unsigned n, from_gpu, from_cpu, none, lines; static int always = -1;
        if (always < 0) always = ENVFLAG("MNR_PRESENT_LOG");
        n++; if (s) from_gpu++; else if (src) from_cpu++; else none++;
        if (n == 300 && (lines++ < 10 || always)) {
            printf("[vk] present: 300 flips: %u from GPU surfaces, %u uploaded, %u without a picture (display 0x%08x %ux%u, surface %s); "
                   "swap chain: %u acquire failures (last %d), %u suboptimal, %u rebuilds\n", from_gpu, from_cpu, none, addr, d.width, d.height,
                   s ? (s->depth ? "depth" : "colour") : "none", vk_pres_acq_fail, vk_pres_acq_last, vk_pres_subopt, vk_pres_rebuild);
            fflush(stdout);
        }
        if (n == 300) { n = from_gpu = from_cpu = none = 0; vk_pres_acq_fail = vk_pres_subopt = vk_pres_rebuild = 0; }
    }
    double ms = 0;
    rsx_gpu_gpu_frames++;
    vkp_present(src, sw, sh, &ms);   /* (rsx_vk_present.c: composed with the overlays; presented, or at least submitted) */
    rsx_gpu_present_ms += ms;
    pipe_merge();
    vk_pcache_save(0);
    if (ENVFLAG("MNR_VK_STATS") && rsx_flips % 300 == 0) {   /* debug: per frame over the last 300 */
        static long ls, lw, lp; static double lwm, lwb, lt, lg; static uint64_t lwc;
        printf("[vkstats] GPU %.2f ms/frame\n", (rsx_gpu_gpu_ms - lg) / 300); lg = rsx_gpu_gpu_ms;
        {   static uint64_t lsb, lldp, lld[3]; static long lup;
            printf("[vkstats]   uploads %.1f/frame, staged %.2f MB/frame, surface loads new %.1f cpu %.1f range %.1f (%.2f Mpx/frame)\n", (rsx_gpu_uploads - lup) / 300.0,
                   (st_stage_bytes - lsb) / 300.0 / 1e6, (rsx_gpu_ld_count[0] - lld[0]) / 300.0, (rsx_gpu_ld_count[1] - lld[1]) / 300.0, (rsx_gpu_ld_count[2] - lld[2]) / 300.0, (rsx_gpu_ld_pixels - lldp) / 300.0 / 1e6);
            lsb = st_stage_bytes; lldp = rsx_gpu_ld_pixels; memcpy(lld, rsx_gpu_ld_count, sizeof lld); lup = rsx_gpu_uploads; }
        for (int i = 0; i < 64 && vk_pstat[i].n; i++) if (vk_pstat[i].ms / 300 > 0.1) {
            uint64_t t = vk_pstat[i].tag; unsigned w = (unsigned)(t >> 48), h = (unsigned)(t >> 32 & 0xFFFF), f = (unsigned)(t >> 8 & 0xFFFFFF);
            char what[96];
            if (t == VK_TAG_HEAD) snprintf(what, sizeof what, "command buffer start .. first span");
            else if (t == VK_TAG_GAP) snprintf(what, sizeof what, "between spans (barriers, untagged transfers)");
            else if (t == VK_TAG_TAIL) snprintf(what, sizeof what, "last span .. command buffer end (present blit, ...)");
            else if (t == VK_TAG_PRESENT) snprintf(what, sizeof what, "composing the window's picture (FXAA, overlays)");
            else if ((t & VK_TAG_KIND) == VK_TAG_PASS) snprintf(what, sizeof what, "passes into %ux%u fmt %u%s", w, h, f, t & 1 ? " +depth" : "");
            else if ((t & VK_TAG_KIND) == VK_TAG_WB_BATCH) snprintf(what, sizeof what, "sync write-back copies (%u surfaces)", w);
            else snprintf(what, sizeof what, "%s %ux%u vkfmt %u%s", (t & VK_TAG_KIND) == VK_TAG_WB ? "write-back copy from" : "upload into", w, h, f, t & 1 ? " depth" : "");
            printf("[vkstats]   %s: %.1f per frame, %.2f ms/frame\n", what, vk_pstat[i].n / 300.0, vk_pstat[i].ms / 300);
        }
        memset(vk_pstat, 0, sizeof vk_pstat);
        double now = plat_seconds();
        printf("[vkstats] per frame: %.1f submits, %.1f waits (%.2f ms), %.1f render passes, %.1f write-backs (%.2f ms); %.1f ms/frame, %d pipelines\n",
               (vk_st_submits - ls) / 300.0, (vk_st_waits - lw) / 300.0, (vk_st_wait_ms - lwm) / 300, (vk_st_passes - lp) / 300.0,
               (double)(rsx_gpu_wb_count - lwc) / 300, (rsx_gpu_wb_s - lwb) * 1000 / 300, (now - lt) * 1000 / 300, npipes);
        {   static long lm, lu, lsk, lwt;
            if (pj_made != lm || pj_skipped != lsk || pj_waited != lwt || pj_rsx_s + pj_try_s + pj_wait_s > 0.001)
                printf("[vkstats]   pipelines: %ld created in the background (%.0f ms), %ld draws skipped, %ld waited for one (%.0f ms); RSX thread: "
                       "cache tries %.0f ms (longest %.1f), created %.0f ms (longest %.1f)\n",
                       pj_made - lm, (pj_us - lu) / 1000.0, pj_skipped - lsk, pj_waited - lwt, pj_wait_s * 1000, pj_try_s * 1000, pj_try_max * 1000, pj_rsx_s * 1000, pj_rsx_max * 1000);
            pj_rsx_s = pj_rsx_max = pj_try_s = pj_try_max = pj_wait_s = 0;
            lm = pj_made; lu = pj_us; lsk = pj_skipped; lwt = pj_waited; }
        {   static long ll;
            if (lut_gpu_copies != ll) printf("[vkstats]   LUT: %.1f GPU copies/frame%s", (lut_gpu_copies - ll) / 300.0, lut_checks ? "" : "\n");
            if (lut_gpu_copies != ll && lut_checks) printf(", %ld checked so far, %ld differed\n", lut_checks, lut_bad);
            ll = lut_gpu_copies; }
        static uint64_t lwhy[10]; printf("[vkstats]   write-backs by cause:"); for (int i = 0; i < 10; i++) { if (rsx_gpu_wb_why[i] != lwhy[i]) printf(" %d: %.1f", i, (rsx_gpu_wb_why[i] - lwhy[i]) / 300.0); lwhy[i] = rsx_gpu_wb_why[i]; } printf("\n");
        if (ENVFLAG("MNR_VK_STATS_SURF")) for (int i = 0; i < NSURF; i++) if (surfs[i].im.img) printf("[vkstats]   surface 0x%08x %ux%u fmt %u%s\n", surfs[i].addr, surfs[i].w, surfs[i].h, surfs[i].rsx_fmt, surfs[i].depth ? " depth" : "");
        ls = vk_st_submits; lw = vk_st_waits; lp = vk_st_passes; lwm = vk_st_wait_ms; lwc = rsx_gpu_wb_count; lwb = rsx_gpu_wb_s; lt = now;
    }
}

/* screenshot of the presented frame (MNR_SHOT): the display surface written back for the caller to read */
int rsx_gpu_read_display(uint32_t buffer, uint32_t *bgrx, uint32_t w, uint32_t h) {
    (void)bgrx; (void)w; (void)h;
    if (!gpu_ok()) return 0;
    rsx_display_t d = rsx_display[buffer & 7];
    surf_t *s = surf_find(RSX_LOCAL_BASE + d.offset, 0);
    if (!s) return 0;
    SURF_SET_DIRTY(s); s->dirty_h = s->h; wb_why = 9; surf_writeback(s);
    return 1;
}

/* ------------------------------------------------------------------ setup */
static int dummy_make(vkimg_t *o, VkFormat f, uint32_t w, uint32_t h, uint32_t d, uint32_t layers) {
    VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!vki_create(o, f, w, h, d, 1, layers, u)) return 0;
    VkImageSubresourceRange r = {o->aspect, 0, 1, 0, layers};
    if (o->aspect == VK_IMAGE_ASPECT_COLOR_BIT) { VkClearColorValue c = {{0, 0, 0, 0}}; vkCmdClearColorImage(vk_cb, o->img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &r); }
    else { VkClearDepthStencilValue c = {0, 0}; vkCmdClearDepthStencilImage(vk_cb, o->img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &r); }
    vk_wrote();
    return 1;
}
int rsx_gpu_init(void *window) {
    const char *h = getenv("MNR_HEADLESS");
    if (vk_create(window, h && *h == '1')) return -1;
    rsx_glsl_set_demote(vk.demote);
    ubo_al = vk.props.limits.minUniformBufferOffsetAlignment; if (ubo_al < 16) ubo_al = 16;
    VkDeviceSize vsize = 256u << 20, ssize = 64u << 20, maxsb = vk.props.limits.maxStorageBufferRange;
    if (vsize > maxsb) vsize = maxsb & ~(VkDeviceSize)0xFFFF;
    if (ssize > maxsb) ssize = maxsb & ~(VkDeviceSize)0xFFFF;
    int rebar = 0;   /* device-local memory the CPU can write, and plenty of it (resizable BAR): the vertex ring goes there */
    for (uint32_t i = 0; i < vk.mp.memoryTypeCount; i++) {
        VkMemoryPropertyFlags f = vk.mp.memoryTypes[i].propertyFlags, want = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if ((f & want) == want && vk.mp.memoryHeaps[vk.mp.memoryTypes[i].heapIndex].size >= (2ull << 30)) rebar = 1;
    }
    if (!vkr_init(&vring, vsize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, rebar) && !vkr_init(&vring, 64u << 20, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0)) { printf("[vk] no vertex ring\n"); return -1; }
    if (!vkr_init(&sring, ssize, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0)) { printf("[vk] no stream ring\n"); return -1; }
    if (!dummy_make(&dummy2d, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 1) || !dummy_make(&dummy3d, VK_FORMAT_R8G8B8A8_UNORM, 2, 2, 2, 1) ||
        !dummy_make(&dummycube, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 6) || !dummy_make(&dummydepth, VK_FORMAT_D16_UNORM, 1, 1, 1, 1)) { printf("[vk] dummy textures failed\n"); return -1; }
    {   size_t n; uint32_t *c;
        if ((c = vk_spirv(int_vs_src, 0, &n, 0, NULL))) { int_vs = vk_module(c, n); free(c); }
        if ((c = vk_spirv(int_fs_tex_src, 1, &n, 0, NULL))) { int_fs_tex = vk_module(c, n); free(c); }
        if ((c = vk_spirv(int_fs_col_src, 1, &n, 0, NULL))) { int_fs_col = vk_module(c, n); free(c); }
        if (!int_vs || !int_fs_tex || !int_fs_col) { printf("[vk] internal shaders failed\n"); return -1; }
    }
    VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_OCCLUSION, ZQ_PHYS};
    vkCreateQueryPool(vk.dev, &qi, NULL, &qpool);
    for (int i = ZQ_PHYS - 1; i >= 0; i--) phys_free[nphys_free++] = i;
    vk_hook_end = zq_hook_end; vk_hook_begin = zq_hook_begin;
    src_buf = malloc(1 << 20);
    on_rsx_thread = 1;
    if (lazy_on()) { prot_page = calloc(1u << 20, 1); if (prot_page) plat_fault_install(lazy_fault); }
    if (getenv("MNR_LAZY_LOG")) { void *b[2]; backtrace(b, 2); rf_log_on = 1; }   /* (the first call loads the unwinder: not in the handler) */
    dpack_init();
    rsxc_zq_register(&vk_zq); rsxc_sh_register(&vk_sh);
    ready = 1;
    return 0;
}
#endif /* !_WIN32 */
