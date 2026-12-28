/* RSX GPU backend interface (frozen with step 4.1). One interface, one backend per build: rsx_d3d.c (Direct3D 11,
 * Windows) and rsx_vk.c (Vulkan, Linux, steps 4.3-4.5). API-neutral parts every backend shares are in rsx_gpu_common.c
 * (the rsxc_* services in the second half of this file, the stats counters, the occlusion bookkeeping).
 *
 * Front end: rsx.c (method state, 2D engine, reports, semaphores), rsx_render.c (draw element lists, texture units,
 * write-watch generations), host.c (SPU-job flushes, lazy service), present.c / present_sdl.c (init, present).
 *
 * Threads. "RSX thread" = the GCM command processor thread (host.c), which runs rsx_method and rsx_flip/rsx_present and
 * owns the GPU context: every entry point below runs only there unless it says otherwise. rsx_gpu_init is the first
 * call on it (the backend records the thread as the owner). Guest memory is shared with every PPU/SPU thread.
 *
 * Surfaces and guest memory. The backend keeps RSX colour/depth surfaces on the GPU and must keep guest memory and those
 * surfaces coherent at the points the front end names: before the CPU or the 2D engine reads (flush_range, sync,
 * read_display, lazy service) and after something other than a draw wrote (reload_range; write-watch generations from
 * rsx_range_gen* in rsx_tex.h for everything else). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "rsx.h"
#include "rsx_shader.h"
#include "rsx_tex.h"

/* An environment switch read once, on first use (getenv is far too slow for per-draw checks): ENVFLAG = set at all,
 * ENVSTR = its value (NULL if unset). */
#define ENVFLAG(name) ({ static int v_ = -1; if (v_ < 0) v_ = getenv(name) != NULL; v_; })
#define ENVSTR(name) ({ static const char *v_ = (const char *)-1; if (v_ == (const char *)-1) v_ = getenv(name); v_; })   /* (the same, for a value) */

/* MNR_D3D_DROPLOG=<flip>: from that flip on, log draws a backend dropped (why, primitive, count, a few registers). */
void rsxc_droplog(const char *why, unsigned prim, uint32_t nelems, uint32_t extra);

/* ------------------------------------------------------------------ selection (rsx_gpu_common.c) */
/* 1: draws, clears, blits, reports and presents go to the backend; 0: the software renderer (rsx_render.c, the
 * present.c / present_sdl.c window); -1: not decided yet, until rsx_gpu_select (GPU unless MNR_RSX=sw). Read without a
 * lock: decided once, on the RSX thread. */
extern int rsx_use_gpu;
int rsx_gpu_select(void);   /* decides rsx_use_gpu if still -1 (MNR_RSX=sw: software); returns it */

/* ------------------------------------------------------------------ front end -> backend (rsx_d3d.c / rsx_vk.c)
 * rsx_gpu_common.c has weak no-op versions of these for a build without a backend. Every one must be safe to
 * call before rsx_gpu_init / after a failed init (do nothing; draw/clear/blit return 0). */

/* Create the device and swap chain for the window, on the RSX thread (which becomes the context owner), before any other
 * call here. window: Windows HWND (present.c's rsx_window); Vulkan: the SDL_Window * from present_sdl.c. 0 = ready.
 * A machine without a usable GPU may end the process (exit code 3, D3D) rather than return. */
int rsx_gpu_init(void *window);

/* One draw: prim = RSX BEGIN_END primitive (1 points .. 10 polygon), elems = vertex indices (already resolved from the
 * index buffer, unbased), all other state from rsx_reg(0, ..) (REG) as rsx.c holds it now. Returns 1 = handled (drawn,
 * or deliberately dropped), 0 = no backend (the caller does nothing else). Must not keep elems after returning. */
int rsx_gpu_draw(unsigned prim, const uint32_t *elems, uint32_t nelems);
/* elems NULL: the draw's indices are one run of guest memory that nothing has read yet (rsx_render.c). rsx_ix_key names the run by
 * its contents, so a backend that still has the same run on the card doesn't have to read, convert and copy it again (nearly all
 * of a race's indices are the same every frame); rsx_ix_elems reads it (nelems of them). */
uint64_t rsx_ix_key(unsigned prim);
const uint32_t *rsx_ix_elems(void);
typedef struct { uint64_t key, pos, off; uint32_t count, lo, hi; int tp; } rsxc_ix_t;   /* a run on the card: pos = the backend's mark of when, off = where */
rsxc_ix_t *rsxc_ix_slot(uint64_t key);

/* CLEAR_SURFACE: mask bit 0 depth, 1 stencil, 4..7 R G B A (per channel), into the bound surfaces with the clip/scissor
 * rectangle (rsxc_targets). Values from REG 0x1D90 (colour, A8R8G8B8) and 0x1D8C (depth/stencil). 1 = handled. */
int rsx_gpu_clear(uint32_t mask);

/* NV3089 scaled image (rsx.c nv3089_blit): src (sfmt 7 = R5G6B5 else 32-bit, spitch, sw x sh) scaled by dsdx/dtdy from
 * (u0, v0) into dst (dfmt 4 = R5G6B5 else 32-bit, dpitch) at (ox, oy, ow, oh), clipped to (cx, cy, cw, ch), bilinear if
 * interp. 1 = done on the GPU (the source is a GPU colour surface; dst becomes one, GPU-dirty). 0 = not taken: the
 * caller then calls rsx_gpu_flush_range(src) (flush_from 3), blits in guest memory and calls rsx_gpu_reload_range(dst). */
int rsx_gpu_blit(uint32_t src, uint32_t spitch, uint32_t sfmt, uint32_t sw, uint32_t sh, float u0, float v0, float dsdx, float dtdy,
                 uint32_t dst, uint32_t dpitch, uint32_t dfmt, int ox, int oy, int ow, int oh, int cx, int cy, int cw, int ch, uint32_t interp);

/* Semaphore release / SET_REFERENCE (and inside rsx_gpu_present): the CPU may now read render results. On return, every
 * GPU-dirty surface the CPU may read (D3D: up to MNR_D3D_SYNC_MAX pixels, default 512x512) is either written back to
 * guest memory or protected so the first CPU access writes it back (lazy write-back, MNR_D3D_LAZY=0 off). */
void rsx_gpu_sync(void);

/* Write back every GPU-dirty surface overlapping [addr, addr+size) into guest memory, oldest-drawn first (so overlapping
 * surfaces leave the newest rendering), keeping pages the CPU rewrote after the surface's last draw. Callable from ANY
 * thread: off the RSX thread it posts the request through rsx_gpu_lazy_req and blocks until the RSX thread served it
 * (rsx_gpu_lazy_service; D3D gives up after 3 s with a warning). On return guest memory over the range holds the GPU's
 * results. Set rsx_gpu_flush_from first (a cause for the MNR_RSX_LOG line; the backend only reports it):
 * 1 NV0039 source, 2 NV0039 destination, 3 NV3089 CPU-path source, 4 host.c DXT job source, 5 host.c image encoder. */
void rsx_gpu_flush_range(uint32_t addr, uint32_t size);
extern uint32_t rsx_gpu_flush_from;

/* The CPU (or the 2D engine on the CPU path) wrote [addr, addr+size): reload every surface overlapping it from guest
 * memory now and mark it clean (its GPU contents are discarded). */
void rsx_gpu_reload_range(uint32_t addr, uint32_t size);

/* Lazy write-back requests from other threads: rsx_gpu_lazy_req != 0 means a thread waits for the RSX thread (a page it
 * faulted on, + 1; < 0 a rsx_gpu_flush_range). The RSX thread calls rsx_gpu_lazy_service between commands and while it
 * waits (host.c RSX_LAZY_SERVICE, rsx.c wait_vblank), cheaply guarded by `if (rsx_gpu_lazy_req)`. Defined in common. */
extern volatile long rsx_gpu_lazy_req;
void rsx_gpu_lazy_service(void);

/* A flip to display buffer <buffer> (rsx_display[buffer & 7]): rsx_gpu_zpass_poll, rsx_gpu_sync, then show the surface at
 * that address (or upload a display buffer the CPU drew, rsxc_display_rgba) scaled to the window, 16:9 letterboxed,
 * with the PC overlays (text entry, HUD), and present. Adds rsx_gpu_present_ms (time blocked in present) and, when the
 * GPU timing is known, rsx_gpu_gpu_ms / rsx_gpu_gpu_frames. */
void rsx_gpu_present(uint32_t buffer);

/* Screenshot support: write the display surface of <buffer> back to guest memory (the caller then reads it there as the
 * software path does). bgrx/w/h are unused (reserved). 1 = written back, 0 = no such surface. */
int rsx_gpu_read_display(uint32_t buffer, uint32_t *bgrx, uint32_t w, uint32_t h);

/* ------------------------------------------------------------------ occlusion reports (rsx_gpu_common.c over rsxc_zq_ops_t)
 * SET_ZPASS_PIXEL_COUNT_ENABLE, CLEAR_REPORT_VALUE (type 1) and GET_REPORT (type 1). No-ops (read_at: 0x10000) until the
 * backend registered its query ops (rsxc_zq_register, in init). */
void rsx_gpu_zpass_enable(int on);
void rsx_gpu_zpass_clear(void);
uint32_t rsx_gpu_zpass_read_at(uint32_t addr);  /* the value to write at addr now (the last count for that report slot);
                                                 * the real count is stored at addr when the queries finish */
void rsx_gpu_zpass_poll(void);                  /* store finished counts (rsx_gpu_present calls it) */

/* MNR_RESOLUTION / MNR_RES_SCALE (rsx_gpu_common.c): the main scene drawn at a higher resolution; the shader emitters
 * (rsx_hlsl.c, rsx_glsl.c) then scale fragment-program window positions by the wps constant. */
int rsx_gpu_res_scaled(void);
float rsxc_res_scale(void);   /* the factor (1 = off) */
int rsxc_dynres(void);        /* MNR_DYNRES=1: the scale follows the graphics chip */
int rsxc_dyn_flip(int late);  /* ... once per frame: was the chip still on the previous one? 1: the scale changed */
float rsxc_aspect(void);      /* MNR_ASPECT: the picture's shape (16:9 = off) */
float rsxc_wide(void);        /* that over 16:9: how much wider the main scene is drawn (1 = off) */
/* MNR_UPSCALE=1: 1 if a picture of sw x sh pixels goes onto the window at vw x vh through the upscale (rsx_upscale.h):
 * only when it is drawn smaller than that. *sharp: MNR_UPSCALE_SHARP, 0..1. */
int rsxc_upscale(float sw, float sh, float vw, float vh, float *sharp);
void rsxc_idx_range(const uint32_t *idx, uint32_t n, uint32_t *lo, uint32_t *hi);   /* smallest and largest index */
int rsxc_vp_ui(uint32_t vp_start);   /* the vertex program is the menus' and HUD's */
float rsxc_tall(void);        /* and how much higher (16:10 and the like) */
float rsxc_ui_yscale(uint32_t vp_start, float sx, float sy);
float rsxc_ui_xscale(uint32_t vp_start, float sx, float sy);   /* a menu/HUD draw on a widened target: its viewport x scale factor */
void rsxc_ui_clip(float xs, float full_w, int *x0, int *x1);   /* ... and its scissor, cut to that middle part */
void rsxc_target_size(uint32_t w, uint32_t h, int swizzled, uint32_t *pw, uint32_t *ph);   /* a surface's texture size (scale, MNR_GAME_AA) */

/* ------------------------------------------------------------------ stats (rsx_gpu_common.c; read and reset by rsx.c, host.c)
 * Counters the backend adds to; plain (RSX thread) unless volatile (any thread: PLAT_ATOMIC_*). */
extern double rsx_gpu_gpu_ms, rsx_gpu_present_ms;   /* GPU time flip to flip (summed), time blocked in present */
extern long rsx_gpu_gpu_frames;                     /* frames rsx_gpu_gpu_ms covers */
extern volatile long rsx_gpu_sh_compiles, rsx_gpu_sh_compile_us, rsx_gpu_sh_skipped, rsx_gpu_sh_waited;   /* real compiles (not
                                                     * disk-cache hits) and their us; draws skipped / waited for a background compile */
extern uint64_t rsx_gpu_wb_count, rsx_gpu_wb_pixels;   /* surface write-backs and their samples */
/* write-backs by cause (MNR_RSX_LOG): 1 page unprotect, 2 lazy CPU fault, 3 surface re-created, 4 cache eviction,
 * 5 frame sync, 6 range flush (CPU/SPU access), 7 read as a texture, 8 read as vertices, 9 screenshot */
extern uint64_t rsx_gpu_wb_why[10], rsx_gpu_wb_why_px[10];
extern double rsx_gpu_wb_s;                          /* seconds in write-backs */
extern uint32_t rsx_gpu_last_flush[5];               /* the last range-flushed surface: addr, w, h, fmt, rsx_gpu_flush_from */
extern uint64_t rsx_gpu_ld_count[3], rsx_gpu_ld_pixels;   /* surface loads from guest memory: new, CPU-modified, reload_range */
extern double rsx_gpu_compile_s, rsx_gpu_upload_s;
extern long rsx_gpu_compiles, rsx_gpu_uploads, rsx_gpu_skip_vs, rsx_gpu_skip_ps;   /* compiles (any thread), texture uploads,
                                                     * draws dropped for an untranslatable vertex / fragment program */
extern long long rsx_gpu_vbytes, rsx_gpu_vbig;       /* vertex bytes staged (and those in spans of 16 KB or more) */
extern long rsx_gpu_zq_draws, rsx_gpu_zq_enables, rsx_gpu_zq_clears;   /* occlusion: counted draws, enables, clears (common) */

/* ================================================================== services for backends (rsx_gpu_common.c)
 * Everything below runs on the RSX thread unless noted. Env switch names keep their MNR_D3D_ prefix (the Windows
 * launcher and users' settings use them); a Vulkan backend reads the same ones. */

/* front-end state the backends read (rsx.c, rsx_render.c, host.c) */
uint32_t rsx_fp_addr(void);   /* the current fragment program's guest address (SHADER_PROGRAM) */
void rsx_tex_decode_level_off(int u, uint32_t level, uint32_t off, void *dst);   /* raw A,R,G,B of one level at byte off (cube faces) */
void rsx_range_report(uint32_t addr, uint32_t size, uint64_t since);   /* debug: which pages changed after <since> */

/* ---- hashing (keys for shader, state and vertex caches; in memory only unless noted) */
#define RSXC_FNV_BASIS 1469598103934665603ull
static inline uint64_t rsxc_fnv(const void *p, size_t n, uint64_t h) {
    const uint8_t *b = (const uint8_t *)p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
/* the same idea 8 bytes at a time (vertex program keys: the byte-wise one showed in race profiles) */
static inline uint64_t rsxc_hash64(const void *p, size_t n, uint64_t h) {
    const uint8_t *b = (const uint8_t *)p; size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, b + i, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    for (; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

/* ---- surface formats and guest layout. A surface is keyed by guest address + colour/depth; w, h in samples (AA
 * surfaces are 2x wide / 2x2); rsx_fmt: SURFACE_FORMAT colour (bits 0..4) or zeta (1 Z16, 2 Z24S8) field. */
enum { RSXC_FMT_RGBA8, RSXC_FMT_R8, RSXC_FMT_RG8, RSXC_FMT_RGBA16F, RSXC_FMT_RGBA32F, RSXC_FMT_R32F };
int rsxc_color_format(uint32_t rsx_fmt);   /* host texture format of a colour surface (R5G6B5, X8R8G8B8 .. -> RGBA8) */
static inline uint32_t rsxc_color_bytes(uint32_t f) { return f == 3 || f == 1 || f == 2 || f == 0xA ? 2 : f == 9 ? 1 : f == 0xB ? 8 : f == 0xC ? 16 : 4; }
static inline uint32_t rsxc_surf_bpp(uint32_t depth, uint32_t f) { return depth ? (f == 1 ? 2 : 4) : rsxc_color_bytes(f); }   /* guest bytes per sample */
static inline uint32_t rsxc_surf_bytes(uint32_t depth, uint32_t f, uint32_t w, uint32_t h, uint32_t pitch, uint32_t swizzled) {
    uint32_t bpp = rsxc_surf_bpp(depth, f);
    return swizzled ? w * h * bpp : pitch * h;
}
int rsxc_dirty_rows_on(void);   /* MNR_D3D_DIRTYROWS=1: write back only the rows drawn since the last write-back (experiment) */
typedef struct { uint32_t addr, rsx_fmt, depth, w, h, pitch, swizzled; } rsxc_surf_desc_t;
/* Rows y0..y1 of a surface from guest memory as host texels for its texture (malloc'd, w * (y1 - y0) texels of *bpp
 * bytes; the caller frees). Depth: Z16 -> u16, Z24S8 -> D24S8 (depth in the low 24 bits, stencil high). Colour with
 * rgba8 (rsxc_color_format == RGBA8): R,G,B,A bytes (R5G6B5 widened, X8 formats keep the guest's X); others: each
 * element byte-swapped in place (MNR_D3D_F16REV: float RGBA stored W,Z,Y,X). */
void *rsxc_surf_read(const rsxc_surf_desc_t *s, uint32_t y0, uint32_t y1, int rgba8, uint32_t *bpp);
/* ---- render targets (SURFACE_* registers, as bind_targets reads them) */
typedef struct {
    uint32_t cf, zf, aa, swizzled;   /* colour format, zeta format (0 none), AA mode, swizzled target */
    uint32_t aax, aay;               /* samples per pixel across / down */
    uint32_t w, h;                   /* target size in samples */
    uint32_t target;                 /* SURFACE_COLOR_TARGET (0x220) */
    uint32_t n, addr[4], pitch[4];   /* colour surfaces in MRT order: guest address and pitch */
    uint32_t zaddr, zpitch;          /* the zeta surface (used only when the draw tests depth or stencil) */
    int clip_x0, clip_y0, clip_x1, clip_y1;   /* surface clip intersected with the scissor, in samples */
} rsxc_targets_t;
int rsxc_targets(rsxc_targets_t *t);   /* 0: no usable target size (0 or over 4096) */

/* ---- fixed-function state (blend, depth/stencil, rasterizer) as the RSX registers say, before any API mapping.
 * Debug switches applied here: MNR_D3D_NODEPTH, MNR_D3D_F16MASKSWAP, MNR_D3D_FLIPCULL, MNR_D3D_NOCULL. */
typedef struct {
    uint32_t blend_en;
    uint32_t src_rgb, dst_rgb, eq_rgb, src_a, dst_a, eq_a;   /* RSX/GL blend factors (0, 1, 0x300..0x308, 0x8001..0x8004), equations (0x8006..) */
    uint32_t wmask;          /* colour write mask: bit 0 R, 1 G, 2 B, 3 A (D3D11 and Vulkan order) */
    uint32_t blend_color;    /* BLEND_COLOR, A8R8G8B8 */
    uint32_t depth_en, depth_write, depth_func;   /* func: 0 NEVER .. 7 ALWAYS (GL order, REG & 0xF); a write with the test off
                                                   * comes as en=1 func=ALWAYS (the RSX writes depth then) */
    uint32_t stencil_en, stencil_read, stencil_write, stencil_ref;   /* masks and reference, 8 bits; one pair for both faces */
    struct { uint32_t func, fail, zfail, zpass; } front, back;      /* func 0..7 as depth_func; ops as GL (0, 0x1E00..0x1E03, 0x150A, 0x8507/8) */
    uint32_t cull;           /* 0 none, 1 front, 2 back */
    uint32_t front_ccw;      /* counter-clockwise faces are front, in the backend's (y-down) window space */
    uint32_t offset_en; float offset_factor, offset_bias;   /* POLYGON_OFFSET_FILL: slope factor, bias in depth-buffer units (GL) */
} rsxc_state_t;
void rsxc_state(rsxc_state_t *st, uint32_t fmt0);   /* fmt0: colour format of the first bound target (0 none) */

/* ---- primitives: RSX primitive -> point, line or triangle list indices in rsxc_idx (valid until the next call) */
enum { RSXC_TOPO_POINTS, RSXC_TOPO_LINES, RSXC_TOPO_TRIS };
extern uint32_t *rsxc_idx;
uint32_t rsxc_to_list(unsigned prim, const uint32_t *e, uint32_t n, int *topo);   /* index count (0: nothing to draw) */

/* ---- fragment programs: decoded by content (the game copies each program into a ring before drawing; the cache is
 * keyed by the instruction words, the inline constants are reloaded from this copy). MNR_FPC_STATS=1 prints hits. */
int rsxc_fp_cached(uint32_t addr, const fp_insn_t **out);   /* instruction count; *out valid until the next call */
uint32_t rsxc_fp_tex_used(const fp_insn_t *prog, int n);    /* texture units the program samples (MNR_D3D_ALL_TEX_UNITS=1: all) */

/* ---- per-draw constant buffers the emitted shaders read (layout shared by rsx_hlsl.c and rsx_glsl.c: 16-byte rows) */
typedef struct {   /* vertex shader b1 / DRAW */
    uint32_t afmt[16][4];    /* per attribute: type, size, stride, enabled */
    int32_t abase[16][4];    /* x: byte offset of vertex 0 in the vertex buffer, y: frequency divider, z: 1 modulo / 0 divide */
    float aconst[16][4];     /* the attribute's constant value (unused attributes) */
    float vscale[4], voff[4], surf[4];   /* viewport scale and offset (in samples), target size in samples */
    uint32_t vb_words, pad[3];  /* GLSL: the bound size of the vertex buffer in words */
} rsx_gpu_draw_cb_t;
typedef struct {   /* pixel shader b1 / FPD */
    uint32_t remap[16][4];   /* per unit: remap selectors, ops, 1/2 = surface texels R,G,B,A (2: B8 broadcast), depth mode */
    float alpha_ref[4];
    uint32_t alpha_func[4];  /* func, enable, flat debug, draw number */
    float tex_size[16][4];   /* coordinate scale (unnormalised / surface larger than the texture) */
    float wps[4];            /* window position scale (res_scale) */
} rsx_gpu_fpd_cb_t;

/* ---- vertex staging: the guest memory a draw's attributes read for indices lo..hi. Attributes interleaved in one
 * buffer overlap; each overlapping run is staged once (grp), 4-byte aligned, total bytes in all. Fills dc->afmt/abase/
 * aconst (dc is zeroed first); abase[a][0] is relative to the staging data (add where grp[gidx[a]] landed - its off). */
typedef struct { uint32_t addr, size, off; } rsxc_span_t;
typedef struct { rsxc_span_t span[16], grp[16]; int ngrp, gidx[16]; uint32_t total; } rsxc_vtx_t;
void rsxc_vertex_layout(uint32_t lo, uint32_t hi, rsx_gpu_draw_cb_t *dc, rsxc_vtx_t *v);

/* ---- textures */
uint64_t rsxc_tex_sample(const rsx_texinfo_t *ti, int check);   /* the texture-cache safety net: hash of 512 (check: 4096)
                                                                  * spread bytes, never 0 */
int rsxc_tex_due(const rsx_texinfo_t *ti, long last_flip);       /* compare this cached texture again in this frame? */
void rsxc_tex_changed(const rsx_texinfo_t *ti, uint64_t gen);    /* its bytes changed since generation gen: logged if large and no write was seen */
uint8_t *rsxc_display_rgba(uint32_t addr, const rsx_display_t *d);   /* a CPU-drawn display buffer as R,G,B,255 (malloc'd) */

/* ---- shader cache: one slot per RSX program (+ the state its translation depends on), any emitter. vs / ps hold the
 * backend's objects. Compiles not in the backend's disk cache run on worker threads (rsxc_sh_submit): meanwhile draws
 * into the main scene are skipped and others wait (rsxc_sh_wait_pending). MNR_D3D_SYNC_SHADERS=1 compiles in the draw. */
typedef struct { uint64_t key; void *vs, *ps; int nconst; volatile int bad; volatile int32_t pending; } rsxc_shader_t;
rsxc_shader_t *rsxc_shader_slot(uint64_t key);   /* the slot for key (claimed if new); NULL when the table is full */
uint64_t rsxc_vp_key(uint32_t start, uint32_t end);   /* vertex program rsx_vp[start..end] */
uint64_t rsxc_fp_key(uint32_t fp_addr, const fp_insn_t *prog, int n, uint32_t ctl, const uint8_t dims[16]);   /* program words + ctl + dims */
extern int rsxc_sh_skip;           /* set when a draw's shader is still compiling and the draw is skipped (reset per draw) */
extern int rsxc_sh_wait_pending;   /* per draw: 1 = wait for a compiling shader instead of skipping (not the main scene) */
int rsxc_sh_ready(rsxc_shader_t *s);   /* 1 usable now (waits when rsxc_sh_wait_pending), 0 still compiling */
/* A surface's first and last page also hold other data; the write-watch only knows pages, so a write to the neighbour made
 * the surface look rewritten by the game (reloaded from memory, or written back first). The surface's own bytes on those
 * pages are kept as they were when it was last in step with memory (take), and a page whose own bytes are still the same
 * doesn't count (gen: as rsx_range_gen / _now over [lo, lo + size) of the surface). open(page): makes a page readable. */
typedef struct { uint8_t *b; uint32_t cap, n, page[2], off[2], len[2], at[2]; uint64_t gen[2]; } rsxc_edges_t;
void rsxc_edges_take(rsxc_edges_t *e, uint32_t addr, uint32_t size);
uint64_t rsxc_edges_gen(rsxc_edges_t *e, uint32_t lo, uint32_t size, int now, void (*open)(uint32_t page));
int rsxc_edges_foreign(const rsxc_edges_t *e, uint32_t page);   /* page is an edge and its own bytes are unchanged (readable memory only) */
/* The inverse into guest memory: rows 0..rows (all rows when swizzled) from a mapped copy of the texture (data, row_pitch
 * bytes per row, pw x ph texels: resampled nearest to w x h when larger, res_scale). X8 formats (4, 5) write alpha 0xFF. */
/* That write, leaving alone what the game wrote after the surface's last draw (thr: its generation, drawn: its draw_clock) */
typedef struct { uint8_t *mask; uint32_t p0, np; } rsxc_put_t;
void rsxc_surf_put(const rsxc_surf_desc_t *s, uint32_t rows, const void *data, size_t row_pitch, uint32_t pw, uint32_t ph, int rgba8,
                   uint64_t thr, uint64_t drawn, const rsxc_edges_t *edges, rsxc_put_t *k);
uint32_t rsxc_surf_put_done(rsxc_put_t *k, rsxc_edges_t *edges);
void rsx_put_newer(uint32_t p0, uint32_t n, uint64_t thr, uint64_t drawn, uint8_t *out);   /* (rsx_render.c) */
void rsx_put_stamp(uint32_t p0, uint32_t n, uint64_t drawn, const uint8_t *skip, const uint8_t *shared);
void rsx_put_touch(uint32_t p0, uint32_t n, const uint8_t *mask);
typedef struct {
    const char *name;   /* log prefix: "d3d", "vk" */
    /* the emitter (rsx_hlsl.c, rsx_glsl.c): source text into out, 0 ok (as hlsl_vp / hlsl_fp) */
    int (*vp_source)(const uint32_t (*vp)[4], uint32_t start, char *out, size_t cap);
    int (*fp_source)(const fp_insn_t *prog, int n, uint32_t ctl, const uint8_t dims[16], char *out, size_t cap, int *nconst);
    int (*cached)(const char *src, int ps);   /* compiled code for src is in the backend's disk cache (quick to load) */
    int (*compile)(const char *src, int ps);  /* compile src into the disk cache if missing; 1 built (precompile thread) */
    int (*build)(rsxc_shader_t *s, const char *src, int ps);   /* disk cache or compile, then create s->vs / s->ps; 1 ok.
                                                                * Runs on worker threads: the device must allow that */
} rsxc_sh_backend_t;
void rsxc_sh_register(const rsxc_sh_backend_t *b);   /* in init, before the first draw */
void rsx_gpu_sh_offline(void);   /* registers the shader back end without a device (rsxc_sh_prepare) */
int rsxc_sh_prepare(void);       /* mnr --shaders: compile all known shaders, then exit */
/* 1: s (source src, ps: pixel/fragment else vertex) is now compiling in the background (s->pending); 0: compile it here
 * (async off, or in the disk cache). The first call starts the workers and the shader-list precompile pass. */
int rsxc_sh_submit(rsxc_shader_t *s, int ps, const char *src);
/* the shader list (shadercache/programs.bin: RSX programs and their state, not compiled code; replayed through the
 * current emitter at startup so an update that changed the translation rebuilds at the title screen) */
void rsxc_sh_list_vp(uint32_t start, uint32_t end);
void rsxc_sh_list_fp(uint32_t fp_addr, const fp_insn_t *prog, int n, uint32_t ctl, const uint8_t dims[16]);

/* ---- occlusion queries: the backend counts samples per run of draws; common code turns runs into reports */
typedef struct {
    int (*begin)(int i);   /* start counting into query i (0..63; create it on first use); 0: no query, counting stays off */
    void (*end)(int i);
    int (*get)(int i, int block, uint64_t *n);   /* the count of query i: 1 = *n stored; block: wait for it (returns 1) */
} rsxc_zq_ops_t;
void rsxc_zq_register(const rsxc_zq_ops_t *ops);   /* in init, once the device exists */
extern int rsxc_zq_running;   /* counting now (rsx_gpu_draw: rsx_gpu_zq_draws) */
