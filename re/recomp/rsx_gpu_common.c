/* API-neutral half of the RSX GPU backends (rsx_gpu.h): what rsx_d3d.c and rsx_vk.c would otherwise both carry.
 * Selection and stats counters, RSX state decoded into plain structs (targets, blend/depth/raster), primitive expansion,
 * the fragment-program decode cache, vertex staging layout, surface pixel conversion between guest memory and host
 * texels, the shader cache with its background compile queue and shader list, and the occlusion report bookkeeping.
 * No graphics API and no Win32 here: threads, locks and files go through plat.h. Builds on both targets. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "plat.h"
#include "runtime.h"
#include "host.h"
#include "rsx.h"
#include "rsx_gpu.h"
#define REG(m) rsx_reg(0, (m))

void rsxc_droplog(const char *why, unsigned prim, uint32_t nelems, uint32_t extra) {
    static long from = -2; static int n; if (from == -2) { const char *e = getenv("MNR_D3D_DROPLOG"); from = e ? atol(e) : -1; }
    if (from < 0 || rsx_flips < from || n++ > 3000) return;
    printf("[drop] flip %ld %s: prim %u n %u FP 0x%x target 0x%x colormask 0x%x extra 0x%x\n", rsx_flips, why, prim, nelems, REG(0x08E4), REG(0x0210), REG(0x0324), extra);
}

/* ------------------------------------------------------------------ selection */
int rsx_use_gpu = -1;   /* Direct3D 11 (Windows) / Vulkan (Linux) unless MNR_RSX=sw */
int rsx_gpu_select(void) {
    if (rsx_use_gpu < 0) { const char *e = getenv("MNR_RSX"); rsx_use_gpu = !(e && !strcmp(e, "sw")); }
    return rsx_use_gpu;
}

/* ------------------------------------------------------------------ stats (rsx_gpu.h) */
double rsx_gpu_gpu_ms, rsx_gpu_present_ms; long rsx_gpu_gpu_frames;
volatile long rsx_gpu_sh_compiles, rsx_gpu_sh_compile_us, rsx_gpu_sh_skipped, rsx_gpu_sh_waited;
uint64_t rsx_gpu_wb_count, rsx_gpu_wb_pixels;
uint64_t rsx_gpu_wb_why[10], rsx_gpu_wb_why_px[10]; double rsx_gpu_wb_s;
uint32_t rsx_gpu_last_flush[5], rsx_gpu_flush_from;
uint64_t rsx_gpu_ld_count[3], rsx_gpu_ld_pixels;
double rsx_gpu_compile_s, rsx_gpu_upload_s; long rsx_gpu_compiles, rsx_gpu_uploads, rsx_gpu_skip_vs, rsx_gpu_skip_ps;
long long rsx_gpu_vbytes, rsx_gpu_vbig;
long rsx_gpu_zq_draws, rsx_gpu_zq_enables, rsx_gpu_zq_clears;
volatile long rsx_gpu_lazy_req;   /* a page another thread faulted on, + 1; < 0 a range flush; 0 none */

/* ------------------------------------------------------------------ resolution scale */
/* MNR_RESOLUTION=1080 (1440, 2160, ...; or MNR_RES_SCALE=<factor>): the main scene's targets (1280x720 and its 2560x720
 * 2x-wide copy, colour and depth) are drawn with that many times the pixels. Everything else keeps the game's sizes and
 * reads them by normalised coordinates; viewports, scissors and clears scale with the target, CPU copies in and out
 * resample (nearest), and fragment programs see screen positions in the game's pixels (wps). */
static float res_scale = -1;
float rsxc_res_scale(void) {
    if (res_scale < 0) {
        const char *e = getenv("MNR_RES_SCALE"), *r = getenv("MNR_RESOLUTION");
        res_scale = e ? (float)atof(e) : r ? (float)atoi(r) / 720.0f : 1.0f;
        if (!(res_scale >= 0.5f && res_scale <= 4.0f)) res_scale = 1.0f;
        if (res_scale != 1.0f) printf("[gpu] main scene at %.0fx%.0f (x%.2f)\n", 1280 * res_scale, 720 * res_scale, res_scale);
    }
    return res_scale;
}
/* MNR_DYNRES=1: the main scene's resolution goes down in steps while the graphics chip can't keep up, and back up when it
 * can again. What tells the chip from a slow processor is whether it was still busy with the previous frame when this one
 * was handed over (late): slow frames alone say nothing, and a lower resolution would only blur them. */
static float dyn = 1.0f;
int rsxc_dynres(void) { static int on = -1; if (on < 0) { const char *e = getenv("MNR_DYNRES"); on = e && *e == '1'; if (on) printf("[gpu] the resolution follows the graphics chip\n"); } return on; }
int rsxc_dyn_flip(int late) {   /* once per frame shown; 1: the scale changed (the targets have to be made again) */
    static const float step[] = {1.0f, 0.85f, 0.75f, 0.65f, 0.55f}; enum { STEPS = 5 };
    static int at, n, nlate, calm, patience = 6; static double t0; static long since_up = 1000;
    static double target; if (!target) { const char *e = getenv("MNR_FPS_CAP"); int f = e ? atoi(e) : 30; target = 1.0 / (f > 0 && f < 60 ? f : 60); }
    double t = plat_seconds();
    if (!n) t0 = t;
    n++; nlate += late != 0;
    if (n <= 45) return 0;
    double frame = (t - t0) / (n - 1); int busy = nlate * 10 > n * 6, idle = nlate * 20 < n;   /* over 60% late / under 5% */
    n = nlate = 0; since_up++;
    int was = at;
    if (busy && frame > target * 1.04 && frame < 0.5) {   /* (longer: a load) */
        if (at < STEPS - 1 && rsxc_res_scale() * step[at + 1] >= 0.5f) at++;
        if (since_up <= 3 && patience < 96) patience *= 2;   /* the last step up was too much: wait longer before the next */
        calm = 0;
    } else if (idle && at) { if (++calm >= patience) { at--; calm = 0; since_up = 0; } }
    else calm = 0;
    if (at == was) return 0;
    dyn = step[at];
    { static int said; if (said++ < 200) printf("[gpu] scene at %.0f%% of the chosen resolution (%.1f ms a frame)\n", dyn * 100, frame * 1000); }
    return 1;
}
/* MNR_GAME_AA=0: the game's own 2x anti-aliasing off. The main scene is drawn into a 2560x720 target (two samples
 * across per pixel) and filtered down to 1280x720; that target is kept only 1280 wide (times the scale above), so the
 * scene costs half the pixels. It is read back by normalised coordinates like any scaled target, so the filter pass
 * just reads each pixel twice. For slow graphics chips: edges get more jagged (FXAA can smooth them). */
static int game_aa = -1;
static int rsxc_game_aa(void) {
    if (game_aa < 0) { const char *e = getenv("MNR_GAME_AA"); game_aa = !(e && e[0] == '0'); if (!game_aa) printf("[gpu] the game's 2x anti-aliasing off\n"); }
    return game_aa;
}
/* MNR_ASPECT=<w:h or ratio> (21:9, 32:9, 2.37...): a screen wider than 16:9. The main scene's targets are drawn that
 * much wider (still 1280x720 to the game, like the scale above but across only), the game's camera is told the wider
 * shape (host.c) and the picture is shown at that shape. A taller screen (16:10, 3:2, 4:3) is the same the other way round:
 * the targets are drawn that much higher. 16:9: off. */
static float aspect = -1;
float rsxc_aspect(void) {
    if (aspect < 0) {
        const char *e = getenv("MNR_ASPECT"), *r = getenv("MNR_RSX"); float a = 0;
        if (r && !strcmp(r, "sw")) e = NULL;   /* (the software renderer draws the console's 16:9 only) */
        if (e) { const char *col = strchr(e, ':'); a = col ? (float)atof(e) / (float)atof(col + 1) : (float)atof(e); }
        aspect = a >= 1.25f && a <= 4.0f && fabsf(a - 16.0f / 9.0f) > 0.01f ? a : 16.0f / 9.0f;
        if (aspect != 16.0f / 9.0f) printf("[gpu] screen shape: aspect %.3f, main scene %.2fx wider, %.2fx higher\n", aspect, rsxc_wide(), rsxc_tall());
    }
    return aspect;
}
float rsxc_wide(void) { float w = rsxc_aspect() * 9.0f / 16.0f; return w > 1.0f ? w : 1.0f; }
float rsxc_tall(void) { float w = rsxc_aspect() * 9.0f / 16.0f; return w < 1.0f ? 1.0f / w : 1.0f; }
/* MNR_UPSCALE=1: a picture drawn smaller than the window is shown with the edge-adaptive upscale of rsx_upscale.h instead
 * of plain bilinear stretching. MNR_UPSCALE_SHARP=0..100 (default 50): how much it sharpens. */
int rsxc_upscale(float sw, float sh, float vw, float vh, float *sharp) {
    static int on = -1; static float amount;
    if (on < 0) {
        const char *e = getenv("MNR_UPSCALE"), *s = getenv("MNR_UPSCALE_SHARP");
        on = e && atoi(e) > 0; int v = s && *s ? atoi(s) : 50;
        amount = (float)(v < 0 ? 0 : v > 100 ? 100 : v) / 100.0f;
        if (on) printf("[gpu] upscale on, sharpening %.0f\n", amount * 100);
    }
    if (!on || sw < 1 || sh < 1 || vw < sw + 1 || vh < sh + 1) return 0;   /* (+ 1: the window's rounding) */
    *sharp = amount;
    return 1;
}
/* The menus and HUD (the game's Flash UI) are laid out for 16:9: drawn across a wider screen they'd stretch. Their
 * vertex program maps twips to the screen with two constant rows (o[0].x = v[0] . c[263], y from c[264], c[262].x a
 * flag); on a widened target such a draw keeps a 16:9 area in the middle (the viewport's x scale over the wide factor,
 * same centre). Everything else (the 3D scene, full-screen passes) uses the whole width. */
static int vp_is_ui(uint32_t start) {
    static uint32_t gen = 0xFFFFFFFF, st = 0xFFFFFFFF; static int ui;
    if (gen == rsx_vp_gen_pub && st == start) return ui;
    gen = rsx_vp_gen_pub; st = start; ui = 0;
    int x263 = 0, f262 = 0;
    for (uint32_t i = start; i < 512; i++) {   /* (the game loads programs hundreds of times a frame: raw words first, decoded only on a match) */
        const uint32_t *w = rsx_vp[i]; uint32_t ci = w[1] >> 12 & 0x3FF;   /* the constant register */
        if (ci == 263 || ci == 262) {
            vp_insn_t in; vp_decode(w, &in);
            if (ci == 263 && in.vec_op == 7 /* DP4 */ && in.vec_result && in.out_reg == 0 && in.vec_mask == 8 && in.input_index == 0
                && in.src[0].type == 2 && in.src[1].type == 3 && !in.index_const) x263 = 1;
            if (ci == 262) for (int k = 0; k < 3; k++) if (in.src[k].type == 3 && !in.index_const
                && !(in.src[k].swz[0] | in.src[k].swz[1] | in.src[k].swz[2] | in.src[k].swz[3])) f262 = 1;
        }
        if (w[3] & 1) break;   /* the last instruction */
    }
    return ui = x263 && f262;
}
int rsxc_vp_ui(uint32_t vp_start) { return vp_is_ui(vp_start); }
float rsxc_ui_xscale(uint32_t vp_start, float sx, float sy) {
    float W = rsxc_wide();
    if (W == 1.0f || !(sx > sy * 1.01f) || !vp_is_ui(vp_start)) return 1.0f;
    static int off = -1; if (off < 0) off = getenv("MNR_WIDE_UI_STRETCH") != NULL;   /* debug: the UI stretched across */
    return off ? 1.0f : 1.0f / W;
}
float rsxc_ui_yscale(uint32_t vp_start, float sx, float sy) {   /* the same on a taller screen */
    float T = rsxc_tall();
    if (T == 1.0f || !(sy > sx * 1.01f) || !vp_is_ui(vp_start)) return 1.0f;
    static int off = -1; if (off < 0) off = getenv("MNR_WIDE_UI_STRETCH") != NULL;
    return off ? 1.0f : 1.0f / T;
}
void rsxc_ui_clip(float xs, float full_w, int *x0, int *x1) {   /* a scissor's x range cut to the middle xs of full_w */
    int l = (int)(full_w * (1.0f - xs) * 0.5f), r = (int)(full_w * (1.0f + xs) * 0.5f + 0.999f);
    if (*x0 < l) *x0 = l;
    if (*x1 > r) *x1 = r;
    if (*x1 < *x0) *x1 = *x0;
}
int rsx_gpu_res_scaled(void) { return rsxc_res_scale() != 1.0f || rsxc_dynres() || !rsxc_game_aa() || rsxc_wide() != 1.0f || rsxc_tall() != 1.0f; }   /* the emitters: fragment programs scale wpos */
void rsxc_target_size(uint32_t w, uint32_t h, int swizzled, uint32_t *pw, uint32_t *ph) {
    float S = rsxc_res_scale() * dyn, sx = S * rsxc_wide(), sy = S * rsxc_tall();
    int main = !swizzled && h == 720 && (w == 1280 || w == 2560);
    if (main && w == 2560 && !rsxc_game_aa()) sx *= 0.5f;
    *pw = main && sx != 1.0f ? (uint32_t)(w * sx + 0.5f) : w;
    *ph = main && sy != 1.0f ? (uint32_t)(h * sy + 0.5f) : h;
}

/* ------------------------------------------------------------------ surface formats and pixels */
int rsxc_color_format(uint32_t f) {
    switch (f) {
    case 9: return RSXC_FMT_R8;
    case 0xA: return RSXC_FMT_RG8;
    case 0xB: return RSXC_FMT_RGBA16F;
    case 0xC: return RSXC_FMT_RGBA32F;
    case 0xD: return RSXC_FMT_R32F;
    default: return RSXC_FMT_RGBA8;   /* A8R8G8B8, X8R8G8B8, R5G6B5 (widened), X8B8G8R8... */
    }
}
/* Limiting write-backs to the drawn rows is switched off (whole surfaces, as before) unless MNR_D3D_DIRTYROWS=1: it
 * didn't cure the post-race ModSpot load (the terrain target really is drawn in full) and that path builds track terrain
 * (positions read back as vertices), so a mistake here leaves tracks empty. dirty_h is still tracked for the experiment. */
int rsxc_dirty_rows_on(void) { static int on = -1; if (on < 0) on = getenv("MNR_D3D_DIRTYROWS") != NULL; return on; }

static uint32_t swz_off(uint32_t x, uint32_t y, uint32_t lw, uint32_t lh) {
    uint32_t off = 0, bit = 0, lmin = lw < lh ? lw : lh;
    for (uint32_t i = 0; i < lmin; i++) { off |= ((x >> i) & 1) << bit++; off |= ((y >> i) & 1) << bit++; }
    if (lw > lh) for (uint32_t i = lmin; i < lw; i++) off |= ((x >> i) & 1) << bit++;
    else for (uint32_t i = lmin; i < lh; i++) off |= ((y >> i) & 1) << bit++;
    return off;
}
static uint32_t ilog2u(uint32_t v) { uint32_t l = 0; while ((1u << l) < v) l++; return l; }
/* Byte offsets of each column and row: the swizzle interleaves x and y bits, so it separates into
   an x part and a y part that are simply added. */
static int f16rev(void) { static int v = -1; if (v < 0) v = getenv("MNR_D3D_F16REV") != NULL; return v; }   /* float RGBA surfaces stored W,Z,Y,X */
static void pix_tables(const rsxc_surf_desc_t *s, uint32_t bpp, uint32_t *xo, uint32_t *yo) {
    if (s->swizzled) {
        uint32_t lw = ilog2u(s->w), lh = ilog2u(s->h);
        for (uint32_t x = 0; x < s->w; x++) xo[x] = swz_off(x, 0, lw, lh) * bpp;
        for (uint32_t y = 0; y < s->h; y++) yo[y] = swz_off(0, y, lw, lh) * bpp;
    } else {
        for (uint32_t x = 0; x < s->w; x++) xo[x] = x * bpp;
        for (uint32_t y = 0; y < s->h; y++) yo[y] = y * s->pitch;
    }
}
void *rsxc_surf_read(const rsxc_surf_desc_t *s, uint32_t y0, uint32_t y1, int rgba8, uint32_t *bpp_out) {
    uint32_t rows = y1 - y0, n = s->w * rows, f = s->rsx_fmt;
    uint32_t bpp = s->depth ? (f == 1 ? 2 : 4) : rsxc_color_bytes(f);
    uint32_t *xo = malloc(4 * (s->w + s->h)), *yo = xo + s->w;
    pix_tables(s, bpp, xo, yo);
    const uint8_t *g = gp(s->addr);
    void *out;
    if (s->depth) {   /* depth: Z24S8 (D24_UNORM_S8_UINT: 24 bit depth low, stencil high) or Z16 */
        if (f == 1) {
            uint16_t *buf = malloc(n * 2);
            for (uint32_t y = y0; y < y1; y++) { const uint8_t *r = g + yo[y]; uint16_t *o = buf + (y - y0) * s->w;
                for (uint32_t x = 0; x < s->w; x++) { uint16_t v; memcpy(&v, r + xo[x], 2); o[x] = __builtin_bswap16(v); } }
            out = buf; *bpp_out = 2;
        } else {
            uint32_t *buf = malloc(n * 4);
            for (uint32_t y = y0; y < y1; y++) { const uint8_t *r = g + yo[y]; uint32_t *o = buf + (y - y0) * s->w;
                for (uint32_t x = 0; x < s->w; x++) { uint32_t z; memcpy(&z, r + xo[x], 4); z = __builtin_bswap32(z); o[x] = (z >> 8) | (z & 0xFF) << 24; } }
            out = buf; *bpp_out = 4;
        }
        free(xo);
        return out;
    }
    if (rgba8) {
        uint8_t *buf = malloc(n * 4);
        for (uint32_t y = y0; y < y1; y++) {
            const uint8_t *r = g + yo[y]; uint8_t *o = buf + 4 * (y - y0) * s->w;
            if (f == 3) for (uint32_t x = 0; x < s->w; x++, o += 4) { const uint8_t *a = r + xo[x]; uint16_t c = (uint16_t)(a[0] << 8 | a[1]);
                o[0] = (uint8_t)((c >> 11) * 255 / 31); o[1] = (uint8_t)(((c >> 5) & 63) * 255 / 63); o[2] = (uint8_t)((c & 31) * 255 / 31); o[3] = 255; }
            else if (f >= 0xE) for (uint32_t x = 0; x < s->w; x++, o += 4) { uint32_t v; memcpy(&v, r + xo[x], 4); memcpy(o, &v, 4); o[0] = (uint8_t)(v >> 24); o[1] = (uint8_t)(v >> 16); o[2] = (uint8_t)(v >> 8); o[3] = (uint8_t)v; }
            else for (uint32_t x = 0; x < s->w; x++, o += 4) { uint32_t v; memcpy(&v, r + xo[x], 4); uint32_t rgba = v >> 8 | v << 24; memcpy(o, &rgba, 4); }
        }
        out = buf; *bpp_out = 4;
    } else {   /* other formats: byte-swap element-wise into place */
        uint32_t ebytes = f == 0xB ? 2 : f == 0xC || f == 0xD ? 4 : 1;
        uint8_t *buf = malloc(n * bpp);
        for (uint32_t y = y0; y < y1; y++) for (uint32_t x = 0; x < s->w; x++) {
            const uint8_t *a = g + yo[y] + xo[x]; uint8_t *o = buf + bpp * ((y - y0) * s->w + x);
            for (uint32_t e = 0; e < bpp; e += ebytes) { uint32_t me = f16rev() && ebytes < bpp ? bpp - ebytes - e : e;
                for (uint32_t k = 0; k < ebytes; k++) o[e + k] = a[me + ebytes - 1 - k]; }
        }
        out = buf; *bpp_out = bpp;
    }
    free(xo);
    return out;
}
/* The plain way, kept as the reference for MNR_SURF_VERIFY=1 */
static void rsxc_surf_write_ref(const rsxc_surf_desc_t *s, uint32_t rows, const void *data, size_t row_pitch, uint32_t pw, uint32_t ph, int rgba8) {
    uint32_t f = s->rsx_fmt, bpp = s->depth ? (f == 1 ? 2 : 4) : rsxc_color_bytes(f);
    uint32_t *xo = malloc(4 * (s->w + s->h)), *yo = xo + s->w;
    pix_tables(s, bpp, xo, yo);
    uint8_t *g = gp(s->addr);
    uint32_t ebytes = f == 0xB ? 2 : f == 0xC || f == 0xD ? 4 : 1;
    uint8_t *srow = pw != s->w ? malloc((size_t)s->w * 16) : NULL;   /* a larger texture: its row at the game's positions */
    for (uint32_t y = 0; y < (s->swizzled ? s->h : rows); y++) {
        const uint8_t *row = (const uint8_t *)data + (size_t)(ph == s->h ? y : (uint32_t)((uint64_t)y * ph / s->h)) * row_pitch;
        if (srow) { uint32_t pb = s->depth ? (f == 1 ? 2 : 4) : (rgba8 ? 4 : bpp);
                    for (uint32_t x = 0; x < s->w; x++) memcpy(srow + (size_t)pb * x, row + (size_t)pb * (uint32_t)((uint64_t)x * pw / s->w), pb);
                    row = srow; }
        uint8_t *r = g + yo[y];
        if (s->depth) {
            if (f == 1) for (uint32_t x = 0; x < s->w; x++) { uint16_t v = __builtin_bswap16(((const uint16_t *)row)[x]); memcpy(r + xo[x], &v, 2); }
            else for (uint32_t x = 0; x < s->w; x++) { uint32_t v = ((const uint32_t *)row)[x]; v = __builtin_bswap32((v & 0xFFFFFF) << 8 | v >> 24); memcpy(r + xo[x], &v, 4); }
            continue;
        }
        if (rgba8) {
            for (uint32_t x = 0; x < s->w; x++) {
                const uint8_t *p = row + 4 * x; uint8_t *a = r + xo[x];
                if (f == 3) { uint16_t c = (uint16_t)((uint32_t)(p[0] >> 3) << 11 | (uint32_t)(p[1] >> 2) << 5 | (p[2] >> 3)); a[0] = (uint8_t)(c >> 8); a[1] = (uint8_t)c; }
                else if (f >= 0xE) { a[0] = p[3]; a[1] = p[2]; a[2] = p[1]; a[3] = p[0]; }
                else { a[0] = f == 4 || f == 5 ? 0xFF : p[3]; a[1] = p[0]; a[2] = p[1]; a[3] = p[2]; }
            }
        } else {
            for (uint32_t x = 0; x < s->w; x++) {
                const uint8_t *p = row + bpp * x; uint8_t *a = r + xo[x];
                for (uint32_t e = 0; e < bpp; e += ebytes) { uint32_t me = f16rev() && ebytes < bpp ? bpp - ebytes - e : e;
                    for (uint32_t k = 0; k < ebytes; k++) a[me + k] = p[e + ebytes - 1 - k]; }
            }
        }
    }
    free(xo); free(srow);
}

/* A texture's pixels (data, pw x ph, row_pitch apart; rgba8: R8G8B8A8, else the RSX format's own bytes, little-endian
 * elements) into the guest surface s, converted to its format. A larger texture (rendering above the game's size) is
 * sampled at the game's pixel positions. Same results as rsxc_surf_write_ref, faster: the sampled column of each game
 * x is worked out once per call (not with a 64-bit divide per pixel), the texture's row is read where it is (not
 * copied first), and 32-bit colours are converted 4 bytes at a time. MNR_SURF_VERIFY=1 runs both and reports any
 * difference. */
static uint32_t *surf_write_tables(const rsxc_surf_desc_t *s, uint32_t pw, int rgba8) {   /* where each column and row goes in memory, and each column's place in the texture's row (freed by the caller) */
    uint32_t f = s->rsx_fmt, bpp = rsxc_surf_bpp(s->depth, f), pb = s->depth ? (f == 1 ? 2 : 4) : (rgba8 ? 4 : bpp);   /* the texture's bytes per pixel */
    uint32_t *xo = malloc(4 * ((size_t)s->w * 2 + s->h)), *yo = xo + s->w, *xs = yo + s->h;
    pix_tables(s, bpp, xo, yo);
    for (uint32_t x = 0; x < s->w; x++) xs[x] = pb * (pw != s->w ? (uint32_t)((uint64_t)x * pw / s->w) : x);
    return xo;
}
/* rows y0..y1; g: where the surface's first byte goes */
static void surf_write_rows(const rsxc_surf_desc_t *s, const uint32_t *xo, uint8_t *g, uint32_t y0, uint32_t y1, const void *data, size_t row_pitch, uint32_t ph, int rgba8) {
    uint32_t f = s->rsx_fmt, bpp = s->depth ? (f == 1 ? 2 : 4) : rsxc_color_bytes(f);
    const uint32_t *yo = xo + s->w, *xs = yo + s->h;
    uint32_t ebytes = f == 0xB ? 2 : f == 0xC || f == 0xD ? 4 : 1;
    int rev = f16rev() && ebytes < bpp;
    for (uint32_t y = y0; y < y1; y++) {
        const uint8_t *row = (const uint8_t *)data + (size_t)(ph == s->h ? y : (uint32_t)((uint64_t)y * ph / s->h)) * row_pitch;
        uint8_t *r = g + yo[y];
        if (s->depth) {
            if (f == 1) for (uint32_t x = 0; x < s->w; x++) { uint16_t v; memcpy(&v, row + xs[x], 2); v = __builtin_bswap16(v); memcpy(r + xo[x], &v, 2); }
            else for (uint32_t x = 0; x < s->w; x++) { uint32_t v; memcpy(&v, row + xs[x], 4); v = __builtin_bswap32((v & 0xFFFFFF) << 8 | v >> 24); memcpy(r + xo[x], &v, 4); }
            continue;
        }
        if (rgba8) {
            if (f == 3) for (uint32_t x = 0; x < s->w; x++) {
                const uint8_t *p = row + xs[x]; uint8_t *a = r + xo[x];
                uint16_t c = (uint16_t)((uint32_t)(p[0] >> 3) << 11 | (uint32_t)(p[1] >> 2) << 5 | (p[2] >> 3)); a[0] = (uint8_t)(c >> 8); a[1] = (uint8_t)c;
            }
            else if (f >= 0xE) for (uint32_t x = 0; x < s->w; x++) { uint32_t v; memcpy(&v, row + xs[x], 4); v = __builtin_bswap32(v); memcpy(r + xo[x], &v, 4); }
            else {   /* RGBA bytes -> A,R,G,B (alpha 0xFF for the formats without one) */
                uint32_t opaque = f == 4 || f == 5 ? 0xFF : 0;
                for (uint32_t x = 0; x < s->w; x++) { uint32_t v; memcpy(&v, row + xs[x], 4); v = (v << 8 | v >> 24) | opaque; memcpy(r + xo[x], &v, 4); }
            }
        } else {
            for (uint32_t x = 0; x < s->w; x++) {
                const uint8_t *p = row + xs[x]; uint8_t *a = r + xo[x];
                for (uint32_t e = 0; e < bpp; e += ebytes) { uint32_t me = rev ? bpp - ebytes - e : e;
                    for (uint32_t k = 0; k < ebytes; k++) a[me + k] = p[e + ebytes - 1 - k]; }
            }
        }
    }
}
/* A surface's picture into memory, except the pages the game (or a newer picture's write-back) wrote after the surface's
 * last draw. Which those are is asked right before each 64 KB is written, and they are not touched: asking before the picture
 * had come back from the graphics card, and putting their contents back afterwards, lost what the game's loading threads wrote
 * in between. Seen as the ModSpot loaded after a race (its pictures go into memory the race's targets had); a report of a
 * kart whose paint came out half black there (2026-12-25) fits it.
 * thr: the surface's generation, pages written later are newer; drawn: its last draw. rsxc_surf_put_done ends it. */
static void surf_put(const rsxc_surf_desc_t *s, uint32_t rows, const void *data, size_t row_pitch, uint32_t pw, uint32_t ph, int rgba8,
                   uint64_t thr, uint64_t drawn, const rsxc_edges_t *edges, rsxc_put_t *k) {
    uint32_t wb = s->w * rsxc_surf_bpp(s->depth, s->rsx_fmt), all = s->swizzled ? wb * s->h : s->pitch * (rows ? rows - 1 : 0) + wb;
    memset(k, 0, sizeof *k);
    if (!rows) return;
    k->p0 = s->addr >> 12; k->np = (uint32_t)((((uint64_t)s->addr + all + 4095) >> 12) - k->p0); k->mask = calloc(k->np, 1);
    static uint8_t *img; static size_t cap;   /* (the thread that owns the graphics device only) */
    uint32_t *t = surf_write_tables(s, pw, rgba8), per = s->swizzled ? 65536 : s->pitch < 65536 ? 65536 / s->pitch : 1;
    size_t want = s->swizzled ? all : (size_t)s->pitch * per + wb;
    if (want > cap) { free(img); img = malloc(want); cap = img ? want : 0; }
    if (s->swizzled && img) surf_write_rows(s, t, img, 0, s->h, data, row_pitch, ph, rgba8);
    uint32_t end = s->swizzled ? all : rows;
    uint8_t newer[4096], foreign[4096];
    for (uint32_t y0 = 0; y0 < end && img && k->mask; y0 += per) {
        uint32_t y1 = end - y0 > per ? y0 + per : end;
        uint32_t lo = s->addr + (s->swizzled ? y0 : y0 * s->pitch), hi = s->addr + (s->swizzled ? y1 : (y1 - 1) * s->pitch + wb);
        uint32_t q0 = lo >> 12, n = ((hi - 1) >> 12) - q0 + 1, kept = 0;
        if (n > sizeof newer) n = sizeof newer;   /* (never: 64 KB, or one row) */
        rsx_put_newer(q0, n, thr, drawn, newer);
        for (uint32_t i = 0; i < n; i++) {
            foreign[i] = newer[i] && (q0 + i == k->p0 || q0 + i == k->p0 + k->np - 1) && rsxc_edges_foreign(edges, q0 + i);   /* (only the neighbour wrote there) */
            if (foreign[i]) newer[i] = 0;
            if (newer[i]) { kept++; k->mask[q0 + i - k->p0] = 1; }
        }
        if (!kept && !s->swizzled) surf_write_rows(s, t, gp(s->addr), y0, y1, data, row_pitch, ph, rgba8);
        else if (kept < n) {
            if (!s->swizzled) surf_write_rows(s, t, img - (size_t)y0 * s->pitch, y0, y1, data, row_pitch, ph, rgba8);
            for (uint32_t y = y0; y < (s->swizzled ? y0 + 1 : y1); y++) {
                uint32_t a = s->swizzled ? lo : s->addr + y * s->pitch, e = s->swizzled ? hi : a + wb;
                const uint8_t *from = s->swizzled ? img + y0 : img + (size_t)(y - y0) * s->pitch;
                while (a < e) { uint32_t z = (a | 4095) + 1; if (z > e || !z) z = e;
                    if (!newer[(a >> 12) - q0]) memcpy(gp(a), from, z - a);
                    from += z - a; a = z; }
            }
        }
        rsx_put_stamp(q0, n, drawn, newer, foreign);
    }
    free(t);
}
void rsxc_surf_put(const rsxc_surf_desc_t *s, uint32_t rows, const void *data, size_t row_pitch, uint32_t pw, uint32_t ph, int rgba8,
                   uint64_t thr, uint64_t drawn, const rsxc_edges_t *edges, rsxc_put_t *k) {
    static int verify = -1; if (verify < 0) verify = getenv("MNR_SURF_VERIFY") != NULL;
    surf_put(s, rows, data, row_pitch, pw, ph, rgba8, thr, drawn, edges, k);
    if (!verify || !k->mask) return;
    /* the reference over the result: only the pages left alone may change */
    uint32_t n = s->swizzled ? s->w * s->h * rsxc_surf_bpp(s->depth, s->rsx_fmt) : s->pitch * (rows - 1) + s->w * rsxc_surf_bpp(s->depth, s->rsx_fmt);
    uint8_t *got = malloc(n), *g = gp(s->addr); memcpy(got, g, n);
    rsxc_surf_write_ref(s, rows, data, row_pitch, pw, ph, rgba8);
    static long calls, bad, left; uint32_t i = 0;
    while (i < n && (got[i] == g[i] || k->mask[((s->addr + i) >> 12) - k->p0])) i++;
    if (i < n && ++bad <= 20) printf("[surf] MISMATCH: fmt %x depth %d rgba8 %d %ux%u (texture %ux%u) swizzled %d, first at +%u\n",
                                     s->rsx_fmt, s->depth, rgba8, s->w, s->h, pw, ph, s->swizzled, i);
    for (uint32_t q = 0; q < k->np; q++) if (k->mask[q]) left++;
    memcpy(g, got, n); free(got);
    if (++calls % 2000 == 0) printf("[surf] %ld writes checked, %ld mismatched, %ld pages left alone\n", calls, bad, left);
}
/* After the surface's generation (and its neighbours') was read again: the pages left alone, and those the game wrote since,
 * are newer than that. Returns how many were left alone. */
uint32_t rsxc_surf_put_done(rsxc_put_t *k, rsxc_edges_t *edges) {
    uint32_t n = 0; if (!k->mask) return 0;
    for (uint32_t i = 0; i < k->np; i++) n += k->mask[i];
    rsx_put_touch(k->p0, k->np, k->mask);
    for (uint32_t i = 0; i < edges->n; i++)   /* (an edge left alone holds other bytes than the surface) */
        if (edges->page[i] >= k->p0 && edges->page[i] < k->p0 + k->np && k->mask[edges->page[i] - k->p0]) { edges->gen[i] = 0; if (edges->len[i]) edges->b[edges->at[i]] ^= 0xFF; }
    free(k->mask); k->mask = NULL;
    return n;
}

/* ------------------------------------------------------------------ render targets */
int rsxc_targets(rsxc_targets_t *t) {
    memset(t, 0, sizeof *t);
    uint32_t fmt = REG(0x0208), aa = (fmt >> 12) & 15;
    t->cf = fmt & 31; t->zf = (fmt >> 5) & 7; t->aa = aa; t->swizzled = ((fmt >> 8) & 15) == 2;
    t->aax = aa >= 3 ? 2 : 1; t->aay = aa >= 4 ? 2 : 1;
    uint32_t ch = REG(0x0200), cv = REG(0x0204);
    uint32_t w = (ch & 0xFFFF) + (ch >> 16), h = (cv & 0xFFFF) + (cv >> 16);
    if (t->swizzled) { w = 1u << ((fmt >> 16) & 0xFF); h = 1u << ((fmt >> 24) & 0xFF); }
    if (!w || !h || w > 4096 || h > 4096) return 0;
    t->w = w * t->aax; t->h = h * t->aay;
    static const uint32_t offs[4] = {0x0210, 0x0218, 0x0288, 0x028C}, pitches[4] = {0x020C, 0x021C, 0x0280, 0x0284}, dmas[4] = {0x0194, 0x018C, 0x01B4, 0x01B8};
    uint32_t idx[4], n = 0;
    t->target = REG(0x0220);
    switch (t->target) {
    case 0x01: idx[n++] = 0; break;
    case 0x02: idx[n++] = 1; break;
    case 0x13: idx[n++] = 0; idx[n++] = 1; break;
    case 0x17: idx[n++] = 0; idx[n++] = 1; idx[n++] = 2; break;
    case 0x1F: idx[n++] = 0; idx[n++] = 1; idx[n++] = 2; idx[n++] = 3; break;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = idx[i], off = REG(offs[k]);
        t->addr[i] = REG(dmas[k]) == 0xFEED0001 ? gcm_io_to_ea_pub(off) : RSX_LOCAL_BASE + off;
        t->pitch[i] = REG(pitches[k]);
    }
    t->n = n;
    {   uint32_t off = REG(0x0214); t->zaddr = REG(0x0198) == 0xFEED0001 ? gcm_io_to_ea_pub(off) : RSX_LOCAL_BASE + off; t->zpitch = REG(0x022C); }
    int x0 = ch & 0xFFFF, x1 = x0 + (int)(ch >> 16), y0 = cv & 0xFFFF, y1 = y0 + (int)(cv >> 16);
    uint32_t sx = REG(0x08C0), sy = REG(0x08C4);
    if (sx >> 16) { int a = sx & 0xFFFF, b = a + (int)(sx >> 16); if (a > x0) x0 = a; if (b < x1) x1 = b; }
    if (sy >> 16) { int a = sy & 0xFFFF, b = a + (int)(sy >> 16); if (a > y0) y0 = a; if (b < y1) y1 = b; }
    if (t->swizzled) { x0 = 0; y0 = 0; x1 = (int)w; y1 = (int)h; }
    t->clip_x0 = x0 * (int)t->aax; t->clip_x1 = x1 * (int)t->aax; t->clip_y0 = y0 * (int)t->aay; t->clip_y1 = y1 * (int)t->aay;
    return 1;
}

/* ------------------------------------------------------------------ fixed-function state */
void rsxc_state(rsxc_state_t *st, uint32_t fmt0) {
    memset(st, 0, sizeof *st);
    uint32_t cm = REG(0x0324);
    st->blend_en = REG(0x0310) & 1;
    uint32_t sf = REG(0x0314), df = REG(0x0318), eq = REG(0x0320);
    st->src_rgb = sf & 0xFFFF; st->dst_rgb = df & 0xFFFF; st->eq_rgb = eq & 0xFFFF;
    st->src_a = sf >> 16; st->dst_a = df >> 16; st->eq_a = eq >> 16;
    st->wmask = (cm >> 16 & 1) | (cm >> 8 & 1) << 1 | (cm & 1) << 2 | (cm >> 24 & 1) << 3;
    {   /* test: float RGBA targets (W16Z16Y16X16, W32Z32Y32X32) with the R and B mask bits exchanged */
        static int sw = -1; if (sw < 0) sw = getenv("MNR_D3D_F16MASKSWAP") != NULL;
        if (sw && (fmt0 == 0xB || fmt0 == 0xC)) { uint32_t m = st->wmask; st->wmask = (m & 0xA) | (m & 1) << 2 | (m >> 2 & 1); }
    }
    st->blend_color = REG(0x031C);

    st->depth_en = REG(0x0A74) & 1;
    { static int nd = -1; if (nd < 0) nd = getenv("MNR_D3D_NODEPTH") != NULL; if (nd) st->depth_en = 0; }   /* debug */
    st->depth_write = REG(0x0A70) & 1;
    st->depth_func = REG(0x0A6C) & 0xF;
    if (!st->depth_en && st->depth_write) { st->depth_en = 1; st->depth_func = 7; }   /* RSX writes depth even when the test is off */
    /* stencil: front at 0x328 (enable, write mask, func, ref, func mask, fail/zfail/zpass ops), 0x348 the
     * two-sided enable with the back face's set after it (one read/write mask for both) */
    st->stencil_en = REG(0x0328) & 1;
    st->stencil_read = REG(0x0338) & 0xFF; st->stencil_write = REG(0x032C) & 0xFF;
    st->front.func = REG(0x0330) & 0xF; st->front.fail = REG(0x033C); st->front.zfail = REG(0x0340); st->front.zpass = REG(0x0344);
    if (REG(0x0348) & 1) { st->back.func = REG(0x0350) & 0xF; st->back.fail = REG(0x035C); st->back.zfail = REG(0x0360); st->back.zpass = REG(0x0364); }
    else st->back = st->front;
    st->stencil_ref = REG(0x0334) & 0xFF;

    if (REG(0x183C) & 1) {
        uint32_t cf = REG(0x1830);
        st->cull = cf == 0x0404 ? 1 : cf == 0x0405 ? 2 : 0;
    }
    int origin_bottom = (REG(0x1D88) >> 12) & 1, ccw = REG(0x1834) == 0x0901;
    st->front_ccw = ccw != origin_bottom;   /* verified on the race scene: the opposite culls every visible face */
    { static int flip = -1; if (flip < 0) { const char *e = getenv("MNR_D3D_FLIPCULL"); flip = e && *e == '1'; } if (flip) st->front_ccw = !st->front_ccw; }
    { static int nc = -1; if (nc < 0) nc = getenv("MNR_D3D_NOCULL") != NULL; if (nc) st->cull = 0; }   /* debug */
    if (REG(0x0A68) & 1) {   /* POLYGON_OFFSET_FILL: factor (0x0A78) and bias (0x0A7C) in depth-buffer units, as in GL */
        float fac, bias; uint32_t a = REG(0x0A78), b = REG(0x0A7C); memcpy(&fac, &a, 4); memcpy(&bias, &b, 4);
        static int n; if (n < 12 && ENVFLAG("MNR_D3D_POFSLOG")) { n++; printf("[d3d] polygon offset factor %g bias %g (0x%08x 0x%08x)\n", fac, bias, a, b); }
        st->offset_en = 1; st->offset_factor = fac; st->offset_bias = bias;
    }
}

/* ------------------------------------------------------------------ primitives */
uint32_t *rsxc_idx; static uint32_t idx_cap;
int rsx_vm_on = 1;   /* Direct3D's vertex mirror (rsx_d3d.c); here because host.c's MNR_AB names it on every system */
rsxc_ix_t *rsxc_ix_slot(uint64_t key) { static rsxc_ix_t t[16384]; return &t[key & 16383]; }
uint32_t rsxc_to_list(unsigned prim, const uint32_t *e, uint32_t n, int *topo) {
    uint32_t need = n * 3 + 6;
    if (need > idx_cap) { idx_cap = need * 2; rsxc_idx = realloc(rsxc_idx, idx_cap * 4); }
    uint32_t *o = rsxc_idx, m = 0;
    *topo = RSXC_TOPO_TRIS;
    switch (prim) {
    case 1: *topo = RSXC_TOPO_POINTS; memcpy(o, e, n * 4); return n;
    case 2: *topo = RSXC_TOPO_LINES; memcpy(o, e, (n & ~1u) * 4); return n & ~1u;
    case 3: *topo = RSXC_TOPO_LINES;
        for (uint32_t i = 0; i < n; i++) { o[m++] = e[i]; o[m++] = e[(i + 1) % n]; } return n > 1 ? m : 0;
    case 4: *topo = RSXC_TOPO_LINES;
        for (uint32_t i = 0; i + 1 < n; i++) { o[m++] = e[i]; o[m++] = e[i + 1]; } return m;
    case 5: memcpy(o, e, (n - n % 3) * 4); return n - n % 3;
    case 6: for (uint32_t i = 0; i + 2 < n; i++) {
        if (i & 1) { o[m++] = e[i + 1]; o[m++] = e[i]; } else { o[m++] = e[i]; o[m++] = e[i + 1]; }
        o[m++] = e[i + 2];
    } return m;
    case 7: case 10: for (uint32_t i = 1; i + 1 < n; i++) { o[m++] = e[0]; o[m++] = e[i]; o[m++] = e[i + 1]; } return m;
    case 8: for (uint32_t i = 0; i + 3 < n; i += 4) {
        o[m++] = e[i]; o[m++] = e[i + 1]; o[m++] = e[i + 2];
        o[m++] = e[i]; o[m++] = e[i + 2]; o[m++] = e[i + 3];
    } return m;
    case 9: for (uint32_t i = 0; i + 3 < n; i += 2) {
        o[m++] = e[i]; o[m++] = e[i + 1]; o[m++] = e[i + 3];
        o[m++] = e[i]; o[m++] = e[i + 3]; o[m++] = e[i + 2];
    } return m;
    }
    return 0;
}

/* (its own loop over locals, so the compiler does it 4 or 8 at a time: 6% of the RSX thread one by one) */
void rsxc_idx_range(const uint32_t *idx, uint32_t n, uint32_t *lo, uint32_t *hi) {
    uint32_t a = 0xFFFFFFFF, b = 0;
#pragma clang loop vectorize(enable) interleave(enable)
    for (uint32_t i = 0; i < n; i++) { uint32_t v = idx[i]; a = v < a ? v : a; b = v > b ? v : b; }
    *lo = a; *hi = b;
}

/* ------------------------------------------------------------------ fragment program decode cache */
/* Decoding every draw's program field by field showed in race profiles (13% of the RSX thread). The game copies each
 * program into a ring before drawing (a new address nearly every draw) and rewrites its inline constants, so the cache is
 * keyed by the instruction words alone: a quick scan reads only what decides the length (the end bit, constant sources),
 * hashes the instructions, and on a hit just the constants are reloaded from this copy. */
#define FPC_SLOTS 1024
typedef struct { uint32_t off; int insn; } fpc_const_t;   /* an inline constant: its bytes in the program, its instruction */
static struct { uint64_t hash; int n, nc; uint32_t nins; uint8_t *ins; fp_insn_t *prog; fpc_const_t *c; } fpc[FPC_SLOTS];
static uint16_t fpc_guess[4096];   /* by the first instruction and the control word: slot + 1 */
static long fpc_hit, fpc_miss, fpc_guessed;
/* the instruction hash of the program rsxc_fp_cached read last: rsxc_fp_key mixes the same words from the same seed, so
 * for that program it starts from this instead of reading and mixing them again (both on the RSX thread) */
static uint32_t fpk_addr; static int fpk_n = -1; static uint64_t fpk_h;
#define FPK_SEED (RSXC_FNV_BASIS ^ 0x5053)
/* The guest's halfword-swapped constants (as fp_decode reads them) into the cached program. */
static void fpc_consts(int slot, const uint8_t *p) {
    typedef uint16_t v8 __attribute__((vector_size(16)));
    for (int k = 0; k < fpc[slot].nc; k++) { v8 v; memcpy(&v, p + fpc[slot].c[k].off, 16); v = v << 8 | v >> 8; memcpy(fpc[slot].prog[fpc[slot].c[k].insn].constant, &v, 16); }
}
/* Is this the program in that slot? Its instructions are compared with the copy, constants left out. The same instruction
 * words mean the same length and the same places for the constants, so nothing has to be worked out from them again. */
static int fpc_same(int slot, const uint8_t *p) {
    uint32_t from = 0, at = 0;   /* in the program; in the copy */
    if (!fpc[slot].prog || !fpc[slot].nins) return 0;
    for (int k = 0; k <= fpc[slot].nc; k++) {
        uint32_t n = k < fpc[slot].nc ? fpc[slot].c[k].off - from : fpc[slot].nins - at;
        if (memcmp(p + from, fpc[slot].ins + at, n)) return 0;
        at += n; from += n + 16;
    }
    return 1;
}
int rsxc_fp_cached(uint32_t addr, const fp_insn_t **out) {
    uint64_t gw[2]; memcpy(gw, gp(addr), 16);
    uint16_t *guess = &fpc_guess[((gw[0] ^ (uint64_t)REG(0x1D60) << 32) * 0x9E3779B97F4A7C15ull ^ gw[1] * 0xE7037ED1A0B428DBull) >> 52];
    static int no_guess = -1; if (no_guess < 0) { const char *e = getenv("MNR_FPC_GUESS"); no_guess = e && *e == '0'; }
    if (*guess && !no_guess && fpc_same(*guess - 1, gp(addr))) {   /* most draws: no hashing */
        int s = *guess - 1; fpc_consts(s, gp(addr)); fpc_hit++; fpc_guessed++;
        *out = fpc[s].prog; fpk_addr = addr; fpk_n = fpc[s].n; fpk_h = fpc[s].hash; return fpc[s].n;
    }
    static uint8_t ins[FP_MAX_INSNS * 16]; static uint32_t coff[FP_MAX_INSNS]; static int cidx[FP_MAX_INSNS];
    uint32_t a = addr, ni = 0; int n = 0, nc = 0; uint64_t h = FPK_SEED;
    while (n < FP_MAX_INSNS) {
        const uint8_t *p = gp(a);
        uint32_t d = ld_u32(a), s0 = ld_u32(a + 4), s1 = ld_u32(a + 8), s2 = ld_u32(a + 12);
        d = d >> 16 | d << 16; s0 = s0 >> 16 | s0 << 16; s1 = s1 >> 16 | s1 << 16; s2 = s2 >> 16 | s2 << 16;   /* as fp_word */
        memcpy(ins + ni, p, 16); ni += 16;
        uint64_t w[2]; memcpy(w, p, 16);
        h = (h ^ w[0]) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; h = (h ^ w[1]) * 0x9E3779B97F4A7C15ull; h ^= h >> 29;
        int op = (int)((d >> 24 & 63) | (s1 >> 31) << 6);
        a += 16;
        if (!(op & 0x40) && ((s0 & 3) == 2 || (s1 & 3) == 2 || (s2 & 3) == 2)) { coff[nc] = a; cidx[nc++] = n; a += 16; }
        n++;
        if (d & 1) break;
    }
    unsigned slot = (unsigned)(h >> 54) & (FPC_SLOTS - 1);
    if (ENVFLAG("MNR_FPC_STATS") && (fpc_hit + fpc_miss) % 100000 == 99999) printf("[fpc] hit %ld (%ld at the first guess), decoded %ld\n", fpc_hit, fpc_guessed, fpc_miss);
    if (fpc[slot].prog && fpc[slot].hash == h && fpc[slot].nins == ni && !memcmp(fpc[slot].ins, ins, ni)) {
        fp_insn_t *prog = fpc[slot].prog;
        for (int k = 0; k < nc; k++)   /* this copy's constants, halfword-swapped as fp_decode reads them */
            for (int j = 0; j < 4; j++) { uint32_t v = ld_u32(coff[k] + 4 * j); v = v >> 16 | v << 16; memcpy(&prog[cidx[k]].constant[j], &v, 4); }
        fpc_hit++; *guess = (uint16_t)(slot + 1); *out = prog; fpk_addr = addr; fpk_n = n; fpk_h = h; return fpc[slot].n;
    }
    fpc_miss++;
    if (!fpc[slot].prog) fpc[slot].prog = malloc(sizeof(fp_insn_t) * FP_MAX_INSNS);
    int m = fp_decode(addr, fpc[slot].prog, FP_MAX_INSNS);
    free(fpc[slot].ins); fpc[slot].ins = malloc(ni ? ni : 1); memcpy(fpc[slot].ins, ins, ni);
    fpc[slot].hash = h; fpc[slot].nins = ni; fpc[slot].n = m;
    free(fpc[slot].c); fpc[slot].c = malloc((nc ? nc : 1) * sizeof(fpc_const_t)); fpc[slot].nc = nc;
    for (int k = 0; k < nc; k++) fpc[slot].c[k] = (fpc_const_t){coff[k] - addr, cidx[k]};
    if (m != n) fpc[slot].nins = 0;   /* scan and decode disagree: never reuse this slot's entry */
    *guess = (uint16_t)(slot + 1);
    fpk_addr = addr; fpk_n = m == n ? n : -1; fpk_h = h;
    *out = fpc[slot].prog; return m;
}
/* Only the units the fragment program samples: a unit left enabled but unused is never read by the RSX, but setting it
 * up can cost a GPU->CPU write-back and a re-upload. Returning to the ModSpot, the paint jobs left a 2048x2048 B8 texture
 * enabled over the 512x512 FP16 target they draw into: every draw wrote the target back and re-uploaded 16 MB, about
 * 13 ms a draw, and the load took 100-150 s. */
uint32_t rsxc_fp_tex_used(const fp_insn_t *prog, int n) {
    uint32_t used = 0;
    for (int i = 0; i < n; i++) { uint8_t op = prog[i].op; if (op == 0x17 || op == 0x18 || op == 0x19 || op == 0x2F || op == 0x31) used |= 1u << prog[i].tex; }
    { static int all = -1; if (all < 0) all = getenv("MNR_D3D_ALL_TEX_UNITS") != NULL; if (all) used = 0xFFFF; }   /* A/B test: the old behaviour */
    return used;
}

/* ------------------------------------------------------------------ vertex staging layout */
static inline float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
void rsxc_vertex_layout(uint32_t lo, uint32_t hi, rsx_gpu_draw_cb_t *dc, rsxc_vtx_t *v) {
    memset(dc, 0, sizeof *dc);
    rsxc_span_t *span = v->span, *grp = v->grp; int *gidx = v->gidx;
    uint32_t total = 0, inmask = REG(0x1FF0);
    for (int a = 0; a < 16; a++) {
        uint32_t f = REG(0x1740 + 4 * a), size = (f >> 4) & 15, type = f & 15, stride = (f >> 8) & 255;
        span[a].size = 0;
        for (int k = 0; k < 4; k++) dc->aconst[a][k] = u2f(REG(0x1C00 + 16 * a + 4 * k));
        if (!size || !(inmask >> a & 1)) continue;
        uint32_t off = REG(0x1680 + 4 * a);
        uint32_t base = (off >> 31) ? gcm_io_to_ea_pub((off & 0x7FFFFFFF) + REG(0x1738)) : RSX_LOCAL_BASE + (off & 0x7FFFFFFF) + REG(0x1738);
        if (!base) continue;
        static const uint8_t tsize[8] = {0, 2, 4, 2, 1, 2, 4, 1};
        uint32_t esz = type == 6 ? 4 : tsize[type & 7] * size;
        /* frequency divider (instancing): format bits 16..31; FREQUENCY_DIVIDER_OPERATION bit a: 1 = index % freq, 0 = index / freq */
        uint32_t freq = f >> 16, modulo = (REG(0x1FC0) >> a) & 1, alo = lo, ahi = hi;
        { static int n; if (ENVFLAG("MNR_D3D_FREQLOG") && n < 60 && (f >> 16) != 0) { n++; printf("[d3d] attr %d fmt 0x%08x freq %u op %u lo %u hi %u\n", a, f, f >> 16, modulo, lo, hi); } }
        if (freq > 1) {
            if (modulo) { if (hi - lo + 1 >= freq || lo % freq > hi % freq) { alo = 0; ahi = freq - 1; } else { alo = lo % freq; ahi = hi % freq; } }
            else { alo = lo / freq; ahi = hi / freq; }
            dc->abase[a][1] = (int32_t)freq; dc->abase[a][2] = (int32_t)modulo;
        }
        span[a].addr = base + stride * alo; span[a].size = stride * (ahi - alo) + esz; span[a].off = total;
        dc->afmt[a][0] = type; dc->afmt[a][1] = size; dc->afmt[a][2] = stride; dc->afmt[a][3] = 1;
        span[a].off = 0; dc->abase[a][0] = -(int32_t)(stride * alo);   /* + the span's place in the staging buffer, below */
    }
    int ngrp = 0;
    memset(gidx, 0, sizeof v->gidx);
    {   /* attributes interleaved in one vertex buffer overlap: stage each overlapping run of memory once (copying every
         * attribute's whole range on its own moved tens of MB a frame) */
        int ord[16], n = 0;
        for (int a = 0; a < 16; a++) if (span[a].size) {
            int k = n++; while (k > 0 && span[ord[k - 1]].addr > span[a].addr) { ord[k] = ord[k - 1]; k--; } ord[k] = a;
        }
        uint32_t gaddr = 0, gend = 0, goff = 0; int open = 0;
        for (int k = 0; k < n; k++) {
            int a = ord[k];
            if (open && span[a].addr <= gend) { if (span[a].addr + span[a].size > gend) gend = span[a].addr + span[a].size; }
            else {
                if (open) { grp[ngrp].addr = gaddr; grp[ngrp].size = gend - gaddr; grp[ngrp++].off = goff; total += (gend - gaddr + 3) & ~3u; }
                gaddr = span[a].addr; gend = gaddr + span[a].size; goff = total; open = 1;
            }
            span[a].off = goff + (span[a].addr - gaddr); gidx[a] = ngrp;
        }
        if (open) { grp[ngrp].addr = gaddr; grp[ngrp].size = gend - gaddr; grp[ngrp++].off = goff; total += (gend - gaddr + 3) & ~3u; }
        for (int a = 0; a < 16; a++) if (span[a].size) dc->abase[a][0] += (int32_t)span[a].off;
    }
    v->ngrp = ngrp; v->total = total;
}

/* ------------------------------------------------------------------ surfaces' edge pages (rsx_gpu.h) */
void rsxc_edges_take(rsxc_edges_t *e, uint32_t addr, uint32_t size) {
    uint32_t end = addr + size, n = 0, at = 0;
    if (!size) { e->n = 0; return; }
    if (addr & 4095) { uint32_t l = 4096 - (addr & 4095); if (l > size) l = size; e->page[n] = addr >> 12; e->off[n] = addr & 4095; e->len[n] = l; e->at[n] = at; at += l; n++; }
    if ((end & 4095) && ((end >> 12) != (addr >> 12) || !(addr & 4095))) { e->page[n] = end >> 12; e->off[n] = 0; e->len[n] = end & 4095; e->at[n] = at; at += end & 4095; n++; }
    if (at > e->cap) { uint8_t *b = realloc(e->b, at); if (!b) { e->n = 0; return; } e->b = b; e->cap = at; }
    for (uint32_t k = 0; k < n; k++) { e->gen[k] = rsx_range_gen_now(e->page[k] << 12, 4096); memcpy(e->b + e->at[k], gp((e->page[k] << 12) + e->off[k]), e->len[k]); }
    e->n = n;
}
static int edge_same(const rsxc_edges_t *e, uint32_t k) { return !memcmp(e->b + e->at[k], gp((e->page[k] << 12) + e->off[k]), e->len[k]); }
int rsxc_edges_foreign(const rsxc_edges_t *e, uint32_t page) {
    for (uint32_t k = 0; k < e->n; k++) if (e->page[k] == page) return edge_same(e, k);
    return 0;
}
uint64_t rsxc_edges_gen(rsxc_edges_t *e, uint32_t lo, uint32_t size, int now, void (*open)(uint32_t page)) {
    uint64_t m = 0; uint32_t a = lo, z = lo + size;
    for (uint32_t k = 0; k < e->n; k++) {
        uint32_t p0 = e->page[k] << 12, p1 = p0 + 4096;
        if (p1 <= lo || p0 >= lo + size) continue;
        if (a < p1 && a >= p0) a = p1;              /* the edges are left out of the range asked about below */
        else if (z > p0 && z <= p1) z = p0;
        uint64_t g = now ? rsx_range_gen_now(p0, 4096) : rsx_range_gen(p0, 4096);
        if (g <= e->gen[k]) continue;
        open(e->page[k]);
        if (edge_same(e, k)) e->gen[k] = g; else if (g > m) m = g;
    }
    if (a < z) { uint64_t g = now ? rsx_range_gen_now(a, z - a) : rsx_range_gen(a, z - a); if (g > m) m = g; }
    return m;
}

/* ------------------------------------------------------------------ textures and display */
/* Safety net of the texture cache: a texture can be uploaded before the game finished writing it, and that later write
 * was sometimes not seen. A sample of its bytes, compared at uses, catches that. */
uint64_t rsxc_tex_sample(const rsx_texinfo_t *ti, int check) {
    uint64_t h = RSXC_FNV_BASIS; const uint8_t *b = gp(ti->addr);
    /* (512 single bytes: 128 eight-byte reads from the same span missed partial updates the 512 caught, 65 in a race) */
    uint32_t want = check ? 4096 : 512, step = ti->bytes > want ? ti->bytes / want : 1;
    /* (the same bytes in four independent chains: one chain of 512 dependent multiplies was ~8% of the RSX thread) */
    uint64_t h1 = h ^ 1, h2 = h ^ 2, h3 = h ^ 3; uint32_t i = 0;
    for (; i + 3 * step < ti->bytes; i += 4 * step) {
        h = (h ^ b[i]) * 1099511628211ull; h1 = (h1 ^ b[i + step]) * 1099511628211ull;
        h2 = (h2 ^ b[i + 2 * step]) * 1099511628211ull; h3 = (h3 ^ b[i + 3 * step]) * 1099511628211ull;
    }
    for (; i < ti->bytes; i += step) h = (h ^ b[i]) * 1099511628211ull;
    h ^= h1 * 3 ^ h2 * 5 ^ h3 * 7;
    return h | 1;   /* never 0: 0 = not sampled */
}
static int tex_is_small(const rsx_texinfo_t *ti) { return ti->w <= 512 && ti->h <= 512; }
/* Whether a cached texture is compared again this frame: small ones every 4th frame, larger ones every 32nd (the ModSpot's
 * ground, reported 2026-12-27 with a painted kart's sheet on it, had no check at all). Staggered by address; the larger ones
 * start on round addresses, so those are mixed first. */
int rsxc_tex_due(const rsx_texinfo_t *ti, long last_flip) {
    if (last_flip == rsx_flips) return 0;
    uint32_t page = ti->addr >> 12;
    return tex_is_small(ti) ? ((rsx_flips + page) & 3) == 0 : ((rsx_flips + (page * 2654435761u >> 27)) & 31) == 0;
}
/* A cached texture's bytes changed and it is loaded again. For a larger one the log says so when the write really was
 * missed (not just made since this frame's scan), so that a report shows which texture it was. */
void rsxc_tex_changed(const rsx_texinfo_t *ti, uint64_t gen) {
    static int n;
    if (tex_is_small(ti) || n >= 20 || rsx_range_gen_now(ti->addr, ti->bytes) > gen) return;
    n++;
    printf("[gpu] flip %ld: texture 0x%08x %ux%u fmt 0x%02x was out of date (no write seen), loaded again\n", rsx_flips, ti->addr, ti->w, ti->h, ti->fmt);
}
uint8_t *rsxc_display_rgba(uint32_t addr, const rsx_display_t *d) {
    uint8_t *buf = malloc((size_t)d->width * d->height * 4);
    for (uint32_t y = 0; y < d->height; y++) for (uint32_t x = 0; x < d->width; x++) {
        uint32_t a = addr + y * d->pitch + x * 4; uint8_t *o = buf + 4 * (y * d->width + x);
        o[0] = ld_u8(a + 1); o[1] = ld_u8(a + 2); o[2] = ld_u8(a + 3); o[3] = 255;
    }
    return buf;
}

/* ------------------------------------------------------------------ shader cache */
#define NSHADER 8192
static rsxc_shader_t shaders[NSHADER];
rsxc_shader_t *rsxc_shader_slot(uint64_t key) {
    uint32_t i = (uint32_t)(key % NSHADER);
    for (int k = 0; k < NSHADER; k++, i = (i + 1) % NSHADER) {
        if (shaders[i].key == key) return &shaders[i];
        if (!shaders[i].key) { shaders[i].key = key; return &shaders[i]; }
    }
    return NULL;
}
uint64_t rsxc_vp_key(uint32_t start, uint32_t end) {
    return rsxc_hash64(&rsx_vp[start], (end - start + 1) * 16, rsxc_fnv(&start, 4, RSXC_FNV_BASIS)) | 1;
}
uint64_t rsxc_fp_key(uint32_t fp_addr, const fp_insn_t *prog, int n, uint32_t ctl, const uint8_t dims[16]) {
    uint64_t key = FPK_SEED;
    uint32_t a = fp_addr;
    static int check = -1; if (check < 0) check = getenv("MNR_FPKEY_VERIFY") != NULL;
    if (fp_addr == fpk_addr && n == fpk_n && !check) key = fpk_h, n = 0;   /* (the loop below would give the same) */
    for (int i = 0; i < n; i++) {   /* (a word-wise mix: the byte-wise FNV of every draw's program showed in race profiles) */
        uint64_t w[2]; memcpy(w, gp(a), 16);
        key = (key ^ w[0]) * 0x9E3779B97F4A7C15ull; key ^= key >> 29; key = (key ^ w[1]) * 0x9E3779B97F4A7C15ull; key ^= key >> 29;
        a += prog[i].has_const ? 32 : 16;
    }
    if (check && fp_addr == fpk_addr && n == fpk_n && key != fpk_h) { static int k; if (k++ < 10) printf("[gpu] fp key mismatch at 0x%08x\n", fp_addr); }
    key = rsxc_fnv(&ctl, 4, rsxc_fnv(dims, 16, key)) & ~1ull;
    return key ? key : 2;
}
static const rsxc_sh_backend_t *sh_be;
void rsxc_sh_register(const rsxc_sh_backend_t *b) { sh_be = b; }
int rsxc_sh_skip, rsxc_sh_wait_pending;

/* Background compiles. A shader not in the disk cache is compiled (D3DCompile, tens of ms) on a worker thread instead of
 * inside the draw, which made the first race on a track hitch. Meanwhile draws into the main scene are skipped (the
 * object shows a frame or two late, once); draws into other targets wait for it, since some run only once (textures the
 * game renders at load time, avatar pictures). MNR_D3D_SYNC_SHADERS=1 compiles in the draw as before. */
typedef struct sh_job { struct sh_job *next; rsxc_shader_t *s; char *src; int ps; } sh_job_t;
static sh_job_t *sh_head, *sh_tail; static plat_rwlock_t sh_lock = PLAT_RWLOCK_INIT; static plat_cond_t sh_cv = PLAT_COND_INIT;
static int sh_async = -1;
static void sh_list_load(void);   /* (the shader list, below) */
static int sh_worker(void *arg) {
    (void)arg;
    for (;;) {
        plat_rwlock_lock(&sh_lock);
        while (!sh_head) plat_cond_wait_rw(&sh_cv, &sh_lock, PLAT_INFINITE);
        sh_job_t *j = sh_head; sh_head = j->next; if (!sh_head) sh_tail = NULL;
        plat_rwlock_unlock(&sh_lock);
        if (!sh_be->build(j->s, j->src, j->ps)) j->s->bad = 1;
        PLAT_FENCE();
        PLAT_ATOMIC_XCHG(&j->s->pending, 0);
        free(j->src); free(j);
    }
    return 0;
}
int rsxc_sh_submit(rsxc_shader_t *s, int ps, const char *src) {
    if (!sh_be) return 0;
    if (sh_async < 0) {
        sh_async = getenv("MNR_D3D_SYNC_SHADERS") == NULL;
        if (sh_async) { sh_list_load(); int n = plat_cpu_count() >= 8 ? 3 : 2;
            for (int i = 0; i < n; i++) { plat_thread_t *h; if (plat_thread_create(&h, sh_worker, NULL, 0, 0)) { plat_thread_set_priority(h, PLAT_PRIO_BELOW_NORMAL); plat_thread_release(h); } } }
    }
    if (!sh_async) return 0;
    if (sh_be->cached(src, ps)) return 0;   /* in the disk cache: quick, load it here */
    sh_job_t *j = malloc(sizeof *j); if (!j) return 0;
    size_t len = strlen(src) + 1;
    j->src = malloc(len); if (!j->src) { free(j); return 0; }
    memcpy(j->src, src, len);
    j->s = s; j->ps = ps; j->next = NULL;
    s->pending = 1;
    plat_rwlock_lock(&sh_lock);
    if (sh_tail) sh_tail->next = j; else sh_head = j;
    sh_tail = j;
    plat_rwlock_unlock(&sh_lock);
    plat_cond_signal(&sh_cv);
    return 1;
}
/* a shader still compiling: 0 = skip the draw (main scene), or wait for it (other targets: rsxc_sh_wait_pending) */
int rsxc_sh_ready(rsxc_shader_t *s) {
    if (!s->pending) return 1;
    if (!rsxc_sh_wait_pending) return 0;
    PLAT_ATOMIC_INC(&rsx_gpu_sh_waited);
    while (s->pending) plat_sleep_ms(0);
    return 1;
}
/* Shader list (re\shadercache\programs.bin): every program the game drew with, as the RSX program and the state the
 * translation depends on - not compiled code. At startup a background thread translates them all with the current
 * translator and compiles what isn't in the disk cache yet, so after an update that changed the translation the
 * shaders are rebuilt at the title screen instead of mid-race. Records: {u8 kind (1 VP, 2 FP), u8 pad[3], u32 size}
 * then VP {u32 start, u32 nwords, words[4*n] as in rsx_vp} / FP {u32 ctl, u8 dims[16], bytes}. */
#define SH_LIST "shadercache" PLAT_SEP_STR "programs.bin"
static uint64_t sh_seen[16384]; static int sh_seen_n; static plat_rwlock_t sh_list_lock = PLAT_RWLOCK_INIT;
static int sh_seen_add(uint64_t k) {   /* 1 if new (open addressing on the key) */
    uint32_t i = (uint32_t)(k % 16384);
    for (int t = 0; t < 16384; t++, i = (i + 1) % 16384) { if (sh_seen[i] == k) return 0; if (!sh_seen[i]) { if (sh_seen_n > 15000) return 0; sh_seen[i] = k; sh_seen_n++; return 1; } }
    return 0;
}
static void sh_list_add(int kind, uint64_t key, const void *head, uint32_t hn, const void *body, uint32_t bn) {
    static int off = -1; if (off < 0) off = getenv("MNR_D3D_SYNC_SHADERS") != NULL;
    if (off || !key) return;
    plat_rwlock_lock(&sh_list_lock);
    if (sh_seen_add(key)) {
        plat_mkdir("shadercache");
        FILE *f = fopen(SH_LIST, "ab");
        uint32_t sz = hn + bn; uint8_t *rec = f ? malloc(8 + (size_t)sz) : NULL;
        if (rec) {   /* one write per record, unbuffered: two games appending at once can't interleave a record */
            memset(rec, 0, 8); rec[0] = (uint8_t)kind; memcpy(rec + 4, &sz, 4);
            if (hn) memcpy(rec + 8, head, hn);
            if (bn) memcpy(rec + 8 + hn, body, bn);
            setvbuf(f, NULL, _IONBF, 0); fwrite(rec, 8 + (size_t)sz, 1, f); free(rec);
        }
        if (f) fclose(f);
    }
    plat_rwlock_unlock(&sh_list_lock);
}
void rsxc_sh_list_vp(uint32_t start, uint32_t end) {
    uint32_t hd[2] = {start, end - start + 1};
    sh_list_add(1, rsxc_vp_key(start, end), hd, 8, &rsx_vp[start], (end - start + 1) * 16);
}
/* A fragment program's inline constants (16 bytes after an instruction that has one) change from draw to draw and aren't
 * part of the translation: recorded as zeros. With their values every change was a new record: 14,000 for 420 programs,
 * and at 15,000 the list stopped growing, so newer programs were no longer compiled ahead. */
static void fp_blank_consts(uint8_t *g, const fp_insn_t *prog, int n) {
    for (int i = 0; i < n; i++) { g += 16; if (prog[i].has_const) { memset(g, 0, 16); g += 16; } }
}
void rsxc_sh_list_fp(uint32_t fp_addr, const fp_insn_t *prog, int n, uint32_t ctl, const uint8_t dims[16]) {
    uint32_t nb = fp_bytes(prog, n); const uint8_t *g = gp(fp_addr);   /* the program and its state */
    uint8_t hd[20]; memcpy(hd, &ctl, 4); memcpy(hd + 4, dims, 16);
    uint8_t *rec = malloc(20 + nb);
    if (rec) { memcpy(rec, hd, 20); memcpy(rec + 20, g, nb); fp_blank_consts(rec + 20, prog, n); sh_list_add(2, rsxc_fnv(rec, 20 + nb, 0x5053) | 2, rec, 20 + nb, NULL, 0); free(rec); }
}
/* The seed (shader_seed.h): which of the disc's shader programs the game draws with, and the state each is drawn with - a
 * hash of the program's code, the control word and the texture kinds, no game data. The programs themselves come from the
 * player's own copy (DATA/SHADERS: Cg binaries, alone or inside the .TEMPLATE files). The records go into the list, so a
 * new player's shaders are compiled before the first race too (at the title screen, or by --shaders). */
typedef struct { uint64_t code; uint32_t ctl; const char *kinds; } sh_seed_t;   /* kinds: 16 letters ('0' + kind, 'a' + kind with bit 7), "" = a vertex program */
#include "shader_seed.h"
#define SH_NSEED ((int)(sizeof sh_seeds / sizeof *sh_seeds))
typedef struct { uint64_t code; uint8_t *p; uint32_t n; int kind; } sh_disc_t;
static sh_disc_t *sh_disc; static int sh_ndisc, sh_cdisc;
static int sh_disc_cmp(const void *a, const void *b) { uint64_t x = ((const sh_disc_t *)a)->code, y = ((const sh_disc_t *)b)->code; return x < y ? -1 : x > y; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void sh_disc_file(const char *path, fp_insn_t *prog) {   /* every Cg binary in the file: {profile, revision 6, size, parameters, their offset, program, code size, code offset} */
    FILE *f = fopen(path, "rb"); if (!f) return;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = n >= 48 && n < (64 << 20) ? malloc((size_t)n) : NULL;
    if (d && fread(d, 1, (size_t)n, f) == (size_t)n) for (long o = 0; o + 32 <= n; o++) {
        if (d[o] || d[o + 1] || d[o + 2] != 0x1B || (d[o + 3] != 0x5B && d[o + 3] != 0x5C) || be32(d + o + 4) != 6) continue;
        uint32_t tot = be32(d + o + 8), us = be32(d + o + 24), uo = be32(d + o + 28); int kind = d[o + 3] == 0x5B ? 1 : 2;
        if (tot > (uint32_t)(n - o) || us > tot || uo > tot - us || us < 16 || us & 15) continue;
        const uint8_t *u = d + o + uo; uint8_t *p = malloc(us); if (!p) break;
        if (kind == 1) for (uint32_t i = 0; i < us; i += 4) { uint32_t w = be32(u + i); memcpy(p + i, &w, 4); }   /* as in rsx_vp */
        else {
            int ni = fp_decode_buf(u, us, prog, FP_MAX_INSNS); uint32_t nb = ni > 0 ? fp_bytes(prog, ni) : 0;
            if (!nb || nb > us) { free(p); continue; }
            us = nb; memcpy(p, u, us); fp_blank_consts(p, prog, ni);
        }
        if (sh_ndisc == sh_cdisc) { int nc = sh_cdisc ? sh_cdisc * 2 : 1024; sh_disc_t *t = realloc(sh_disc, sizeof *t * (size_t)nc); if (!t) { free(p); break; } sh_disc = t; sh_cdisc = nc; }
        sh_disc[sh_ndisc++] = (sh_disc_t){rsxc_hash64(p, us, RSXC_FNV_BASIS), p, us, kind};
    }
    free(d); fclose(f);
}
static void sh_disc_load(void) {
    static const char *const dirs[] = {"extracted" PLAT_SEP_STR "PS3_GAME" PLAT_SEP_STR "USRDIR", "hdd0" PLAT_SEP_STR "game" PLAT_SEP_STR "BCUS98167" PLAT_SEP_STR "USRDIR"};
    fp_insn_t *prog = malloc(sizeof(fp_insn_t) * FP_MAX_INSNS); if (!prog) return;
    for (int k = 0; k < 2; k++) {
        char dir[PLAT_PATH_MAX], path[PLAT_PATH_MAX + 300]; static plat_dirent_t e;
        snprintf(dir, sizeof dir, "%s" PLAT_SEP_STR "%s" PLAT_SEP_STR "DATA" PLAT_SEP_STR "SHADERS", mnr_root_dir(), dirs[k]);
        plat_dir_t *h = plat_dir_open(dir, NULL); if (!h) continue;
        while (plat_dir_next(h, &e)) if (!e.is_dir) { snprintf(path, sizeof path, "%s" PLAT_SEP_STR "%s", dir, e.name); sh_disc_file(path, prog); }
        plat_dir_close(h);
    }
    free(prog);
    if (sh_ndisc) qsort(sh_disc, (size_t)sh_ndisc, sizeof *sh_disc, sh_disc_cmp);
}
static const sh_disc_t *sh_disc_find(uint64_t code) {
    int lo = 0, hi = sh_ndisc - 1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (sh_disc[m].code == code) return &sh_disc[m]; if (sh_disc[m].code < code) lo = m + 1; else hi = m - 1; }
    return NULL;
}
static void sh_disc_free(void) { for (int i = 0; i < sh_ndisc; i++) free(sh_disc[i].p); free(sh_disc); sh_disc = NULL; sh_ndisc = sh_cdisc = 0; }
#define SH_SEEDED "shadercache" PLAT_SEP_STR "seeded.txt"   /* the seed that went into the list last */
static void sh_seed(void) {
    char want[40], have[40] = ""; uint64_t v = RSXC_FNV_BASIS;
    if (getenv("MNR_SHADER_SEED") && *getenv("MNR_SHADER_SEED") == '0') return;
    for (int i = 0; i < SH_NSEED; i++) v = rsxc_fnv(sh_seeds[i].kinds, strlen(sh_seeds[i].kinds), rsxc_fnv(&sh_seeds[i].ctl, 4, rsxc_fnv(&sh_seeds[i].code, 8, v)));
    snprintf(want, sizeof want, "%d %016llx", SH_NSEED, (unsigned long long)v);
    plat_stat_t st; FILE *f = plat_stat(SH_LIST, &st) ? fopen(SH_SEEDED, "r") : NULL;
    if (f) { if (!fgets(have, sizeof have, f)) have[0] = 0; fclose(f); have[strcspn(have, "\r\n")] = 0; }
    if (!strcmp(want, have)) return;
    double t0 = plat_seconds(); int found = 0, added = 0;
    sh_disc_load();
    if (!sh_ndisc) return;
    for (int i = 0; i < SH_NSEED; i++) {
        const sh_seed_t *s = &sh_seeds[i]; const sh_disc_t *g = sh_disc_find(s->code); if (!g) continue;
        found++; int before = sh_seen_n;
        if (g->kind == 1 && !*s->kinds) {
            uint32_t hd[2] = {0, g->n / 16};
            sh_list_add(1, rsxc_hash64(g->p, g->n, rsxc_fnv(hd, 4, RSXC_FNV_BASIS)) | 1, hd, 8, g->p, g->n);
        } else if (g->kind == 2 && strlen(s->kinds) == 16) {
            uint8_t *rec = malloc(20 + g->n); if (!rec) break;
            memcpy(rec, &s->ctl, 4); for (int k = 0; k < 16; k++) rec[4 + k] = (uint8_t)(s->kinds[k] >= 'a' ? 0x80 | (s->kinds[k] - 'a') : s->kinds[k] - '0');
            memcpy(rec + 20, g->p, g->n);
            sh_list_add(2, rsxc_fnv(rec, 20 + g->n, 0x5053) | 2, rec, 20 + g->n, NULL, 0); free(rec);
        }
        added += sh_seen_n - before;
    }
    printf("[%s] shader seed: %d of %d programs found on the disc (%d Cg binaries), %d new in the list (%.1f s)\n", sh_be->name, found, SH_NSEED, sh_ndisc, added, plat_seconds() - t0);
    sh_disc_free();
    f = fopen(SH_SEEDED, "w"); if (f) { fprintf(f, "%s\n", want); fclose(f); }
}
/* the list's programs, translated and compiled into the disk cache by any number of threads */
static struct { uint8_t *d; struct { long o; uint32_t sz; } *it; volatile long n, next, done, built, ended; uint64_t *src; long nsrc; } sh_pc;
/* Many programs translate to the same source (the list holds states that don't change it), next to each other in the list: one
 * thread compiles it. 1: this one is ours. */
static int sh_pc_claim(const char *src, int ps) {
    static plat_rwlock_t lk = PLAT_RWLOCK_INIT; uint64_t h = rsxc_hash64(src, strlen(src), RSXC_FNV_BASIS + (uint64_t)ps); int mine = 1;
    plat_rwlock_lock(&lk);
    for (long i = 0; i < sh_pc.nsrc; i++) if (sh_pc.src[i] == h) { mine = 0; break; }
    if (mine && sh_pc.src) sh_pc.src[sh_pc.nsrc++] = h;   /* (one entry per program at most) */
    plat_rwlock_unlock(&lk);
    return mine;
}
static int sh_pc_worker(void *arg) {
    (void)arg;
    char *src = malloc(1 << 20); fp_insn_t *prog = malloc(sizeof(fp_insn_t) * FP_MAX_INSNS); uint32_t (*vp)[4] = calloc(512, 16);
    for (long k; src && prog && vp && (k = PLAT_ATOMIC_INC(&sh_pc.next) - 1) < sh_pc.n; PLAT_ATOMIC_INC(&sh_pc.ended)) {
        const uint8_t *p = sh_pc.d + sh_pc.it[k].o; uint32_t sz = sh_pc.it[k].sz; int kind = p[-8], ps = 0, ok = 0;
        if (kind == 1 && sz >= 8) {
            uint32_t start, nw; memcpy(&start, p, 4); memcpy(&nw, p + 4, 4);
            if (start < 512 && nw && start + nw <= 512 && sz == 8 + nw * 16) {
                memset(vp, 0, 512 * 16); memcpy(vp[start], p + 8, nw * 16);
                ok = !sh_be->vp_source((const uint32_t (*)[4])vp, start, src, 1 << 20); ps = 0;
            }
        } else if (kind == 2 && sz > 20) {
            uint32_t ctl; uint8_t dims[16]; memcpy(&ctl, p, 4); memcpy(dims, p + 4, 16);
            int ni = fp_decode_buf(p + 20, sz - 20, prog, FP_MAX_INSNS), nc;
            ok = ni > 0 && !sh_be->fp_source(prog, ni, ctl, dims, src, 1 << 20, &nc); ps = 1;
        }
        if (!ok) continue;
        PLAT_ATOMIC_INC(&sh_pc.done);
        if (sh_pc_claim(src, ps) && !sh_be->cached(src, ps) && sh_be->compile(src, ps)) PLAT_ATOMIC_INC(&sh_pc.built);
    }
    free(src); free(prog); free(vp);
    return 0;
}
static int sh_pc_open(void) {   /* 1: sh_pc holds the list's records */
    FILE *f = fopen(SH_LIST, "rb"); if (!f) return 0;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    sh_pc.d = n > 0 ? malloc((size_t)n) : NULL;
    if (!sh_pc.d || fread(sh_pc.d, 1, (size_t)n, f) != (size_t)n) { free(sh_pc.d); sh_pc.d = NULL; fclose(f); return 0; }
    fclose(f);
    long cap = 0; sh_pc.n = sh_pc.next = sh_pc.done = sh_pc.built = sh_pc.ended = 0;
    for (long o = 0; o + 8 <= n; ) {
        int kind = sh_pc.d[o]; uint32_t sz; memcpy(&sz, sh_pc.d + o + 4, 4);
        if ((kind != 1 && kind != 2) || sz > (uint32_t)(n - o - 8)) break;   /* a damaged record (two games appending at once): stop */
        if (sh_pc.n == cap) { cap = cap ? cap * 2 : 2048; void *t = realloc(sh_pc.it, sizeof *sh_pc.it * (size_t)cap); if (!t) break; sh_pc.it = t; }
        sh_pc.it[sh_pc.n].o = o + 8; sh_pc.it[sh_pc.n++].sz = sz; o += 8 + sz;
    }
    sh_pc.src = malloc(sizeof *sh_pc.src * (size_t)(sh_pc.n + 1)); sh_pc.nsrc = 0;
    return 1;
}
static int sh_precompile(void *arg) {   /* the startup pass over the list */
    (void)arg;
    double t0 = plat_seconds();
    sh_seed();
    if (!sh_pc_open()) return 0;
    sh_pc_worker(NULL);
    printf("[%s] shader list: %ld programs, %ld compiled ahead (%.1f s)\n", sh_be->name, sh_pc.done, sh_pc.built, plat_seconds() - t0);
    free(sh_pc.d); free(sh_pc.it); free(sh_pc.src); sh_pc.d = NULL; sh_pc.it = NULL; sh_pc.src = NULL;
    return 0;
}
static void sh_list_known(void); static void sh_seed_write(const char *out);
/* mnr EBOOT.elf --shaders (the launcher, after a build): compile every shader of the list and the seed on all cores, then
 * exit. Progress on stdout: "[shaders] <done> of <all>". */
int rsxc_sh_prepare(void) {
    rsx_gpu_sh_offline(); if (!sh_be) return 1;
    double t0 = plat_seconds(); plat_mkdir("shadercache");
    sh_list_known();
    if (getenv("MNR_SHADER_SEED_OUT")) { sh_seed_write(getenv("MNR_SHADER_SEED_OUT")); return 0; }
    sh_seed();
    if (!sh_pc_open()) { printf("[shaders] nothing to prepare\n"); return 0; }
    for (long i = 1; i < sh_pc.n; i++) {   /* the biggest first: they would hold up the end (few records are out of place after the first run: insertion) */
        long o = sh_pc.it[i].o; uint32_t z = sh_pc.it[i].sz; long k = i; while (k > 0 && sh_pc.it[k - 1].sz < z) { sh_pc.it[k] = sh_pc.it[k - 1]; k--; }
        sh_pc.it[k].o = o; sh_pc.it[k].sz = z;
    }
    int nt = plat_cpu_count(); if (nt < 1) nt = 1; if (nt > 32) nt = 32;
    plat_thread_t *th[32]; int made = 0;
    for (int i = 0; i < nt; i++) if (plat_thread_create(&th[made], sh_pc_worker, NULL, 0, 0)) { plat_thread_set_priority(th[made], PLAT_PRIO_BELOW_NORMAL); made++; }
    if (!made) sh_pc_worker(NULL);
    for (long last = -1; made; plat_sleep_ms(100)) {
        long d = sh_pc.ended; if (d != last) { printf("[shaders] %ld of %ld\n", d, sh_pc.n); fflush(stdout); last = d; }
        int alive = 0; for (int i = 0; i < made; i++) if (!plat_thread_wait(th[i], 0)) alive = 1;
        if (!alive) break;
    }
    printf("[shaders] done: %ld programs, %ld compiled (%.0f s)\n", sh_pc.done, sh_pc.built, plat_seconds() - t0); fflush(stdout);
    return 0;
}
/* MNR_SHADER_SEED_OUT=<file> with --shaders (development): the seed table for the programs in this PC's list */
static void sh_seed_write(const char *out) {
    FILE *o = fopen(out, "w"); if (!o || !sh_pc_open()) { if (o) fclose(o); return; }
    sh_disc_load(); long nout = 0;
    fprintf(o, "/* Generated (rsx_gpu_common.c, MNR_SHADER_SEED_OUT): hashes of the shader programs the game draws with and the state they\n * are drawn with. No game data: the programs are looked up in the player's own copy. */\nstatic const sh_seed_t sh_seeds[] = {\n");
    for (long k = 0; k < sh_pc.n; k++) {
        const uint8_t *p = sh_pc.d + sh_pc.it[k].o; uint32_t sz = sh_pc.it[k].sz, ctl = 0; int kind = p[-8]; char kinds[17] = "";
        uint32_t hd = kind == 1 ? 8 : 20; if (sz <= hd) continue;
        if (kind == 1) { uint32_t start; memcpy(&start, p, 4); if (start) continue; }
        else { memcpy(&ctl, p, 4); int bad = 0; for (int i = 0; i < 16; i++) { uint8_t b = p[4 + i]; if ((b & 0x7F) > 9) bad = 1; kinds[i] = (char)(b & 0x80 ? 'a' + (b & 0x7F) : '0' + b); } kinds[16] = 0; if (bad) continue; }
        uint64_t h = rsxc_hash64(p + hd, sz - hd, RSXC_FNV_BASIS); const sh_disc_t *g = sh_disc_find(h);
        if (!g || g->kind != kind) continue;
        fprintf(o, "{0x%016llxull,0x%08x,\"%s\"},\n", (unsigned long long)h, ctl, kinds); nout++;
    }
    fprintf(o, "};\n"); fclose(o); printf("[shaders] seed: %ld of %ld programs written to %s\n", nout, sh_pc.n, out);
}
static void sh_list_known(void) {   /* known keys, so the list isn't appended twice */
    FILE *f = fopen(SH_LIST, "rb");
    if (f) {
        uint8_t h[8]; long total = 0, kept = 0;
        FILE *w = fopen(SH_LIST ".new", "wb"); int wok = w != NULL;   /* the list without repeats (from before constants were blanked) */
        fp_insn_t *prog = malloc(sizeof(fp_insn_t) * FP_MAX_INSNS);
        while (fread(h, 8, 1, f) == 1) {
            uint32_t sz; memcpy(&sz, h + 4, 4); if (sz > (1u << 20)) break;
            uint8_t *b = malloc(sz); if (!b || fread(b, 1, sz, f) != sz) { free(b); break; }
            uint64_t k = 0;
            if (h[0] == 1 && sz >= 8) { uint32_t start; memcpy(&start, b, 4); k = rsxc_hash64(b + 8, sz - 8, rsxc_fnv(&start, 4, RSXC_FNV_BASIS)) | 1; }
            else if (h[0] == 2) {
                int n = prog && sz > 20 ? fp_decode_buf(b + 20, sz - 20, prog, FP_MAX_INSNS) : 0;
                if (n > 0 && fp_bytes(prog, n) == sz - 20) fp_blank_consts(b + 20, prog, n);
                k = rsxc_fnv(b, sz, 0x5053) | 2;
            }
            total++;
            if (k && sh_seen_add(k)) { kept++; if (wok && (fwrite(h, 8, 1, w) != 1 || fwrite(b, 1, sz, w) != sz)) wok = 0; }
            free(b);
        }
        fclose(f); free(prog);
        if (w && fclose(w)) wok = 0;
        if (wok && kept && total - kept > 64) {
            remove(SH_LIST);
            if (!rename(SH_LIST ".new", SH_LIST)) printf("[%s] shader list: %ld repeated records dropped, %ld programs kept\n", sh_be->name, total - kept, kept);
        } else remove(SH_LIST ".new");
    }
}
static void sh_list_load(void) {
    sh_list_known();
    plat_thread_t *t;
    if (plat_thread_create(&t, sh_precompile, NULL, 0, 0)) { plat_thread_set_priority(t, PLAT_PRIO_LOWEST); plat_thread_release(t); }
}

/* ------------------------------------------------------------------ occlusion (ZPASS pixel count) reports
 * SET_ZPASS_PIXEL_COUNT_ENABLE turns counting on and off, CLEAR_REPORT_VALUE (type 1) zeroes the count and GET_REPORT
 * (type 1) reads it: the samples that passed the depth test meanwhile. Counted with the backend's occlusion queries
 * (one per run of draws between those commands; reading waits for the GPU). The game sizes its sun glare from it: the
 * constant "visible" answer this replaced made the sun hundreds of times too bright, and the exposure turned the scene
 * black for a frame (MNR_D3D_ZPASS_FIXED=1 brings that back, for comparison). */
/* Reading a query waits for the GPU to finish everything before it, which stalled this thread about twice a frame
 * (~15% of its time in races). So a report is answered with the last value for that report slot and the real count
 * is written into the report memory when the queries finish (polled without waiting): the glare is a frame late. */
#define ZQ_POOL 64
static const rsxc_zq_ops_t *zq_ops;
void rsxc_zq_register(const rsxc_zq_ops_t *ops) { zq_ops = ops; }
static uint8_t zq_own[ZQ_POOL], zq_ref[ZQ_POOL];   /* own: running or counted since the last clear; ref: pending reports */
static int zq_cur = -1, zq_enabled;
int rsxc_zq_running;
static int zq_acc[32], zq_nacc; static uint64_t zq_acc_done;   /* runs since the last clear: their queries, plus counts read synchronously */
static struct { uint32_t addr; int q[32]; int n; uint64_t sum; } zq_job[16]; static int zq_njob;
static uint32_t zq_last[64]; static uint8_t zq_known[64];
static uint64_t zq_wait(int i) { uint64_t n = 0; zq_ops->get(i, 1, &n); return n; }
static int zq_job_poll(int k, int block) {   /* 1: done (value written to the report) */
    for (int m = 0; m < zq_job[k].n; m++) {
        int i = zq_job[k].q[m]; if (i < 0) continue;
        uint64_t n = 0;
        if (block) n = zq_wait(i);
        else if (!zq_ops->get(i, 0, &n)) continue;
        zq_job[k].sum += n; zq_job[k].q[m] = -1; zq_ref[i]--;
    }
    for (int m = 0; m < zq_job[k].n; m++) if (zq_job[k].q[m] >= 0) return 0;
    uint32_t v = zq_job[k].sum > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)zq_job[k].sum, slot = (zq_job[k].addr >> 4) & 63;
    st_u32(zq_job[k].addr, v); zq_last[slot] = v; zq_known[slot] = 1;
    zq_job[k] = zq_job[--zq_njob];
    return 1;
}
void rsx_gpu_zpass_poll(void) { if (!zq_ops) return; for (int k = 0; k < zq_njob; ) if (!zq_job_poll(k, 0)) k++; }
static void zq_stop(void) {
    if (zq_cur < 0) return;
    zq_ops->end(zq_cur);
    if (zq_nacc < 32) zq_acc[zq_nacc++] = zq_cur;
    else { zq_acc_done += zq_wait(zq_cur); zq_own[zq_cur] = 0; }
    zq_cur = -1; rsxc_zq_running = 0;
}
static void zq_start(void) {
    if (zq_cur >= 0 || !zq_ops) return;
    int i = -1;
    for (int tries = 0; i < 0 && tries < 2; tries++) {
        for (int k = 0; k < ZQ_POOL; k++) if (!zq_own[k] && !zq_ref[k]) { i = k; break; }
        if (i < 0 && zq_njob) zq_job_poll(0, 1);   /* all in use: finish the oldest report */
    }
    if (i < 0) return;
    if (!zq_ops->begin(i)) return;
    zq_own[i] = 1; zq_cur = i; rsxc_zq_running = 1;
}
void rsx_gpu_zpass_enable(int on) {
    if (!zq_ops) return;
    if (on) rsx_gpu_zq_enables++;
    zq_enabled = on;
    if (on) zq_start(); else zq_stop();
}
void rsx_gpu_zpass_clear(void) {
    if (!zq_ops) return;
    rsx_gpu_zq_clears++;
    zq_stop();
    for (int m = 0; m < zq_nacc; m++) zq_own[zq_acc[m]] = 0;
    zq_nacc = 0; zq_acc_done = 0;
    if (zq_enabled) zq_start();
}
/* GET_REPORT (type 1) for the report value at guest address <addr>: returns what to write there now */
uint32_t rsx_gpu_zpass_read_at(uint32_t addr) {
    if (!zq_ops) return 0x10000;
    zq_stop();
    static int sync = -1; if (sync < 0) sync = getenv("MNR_D3D_ZPASS_SYNC") != NULL;   /* the old waiting read (A/B) */
    if (zq_njob == 16) zq_job_poll(0, 1);
    int k = zq_njob++;
    zq_job[k].addr = addr; zq_job[k].n = zq_nacc; zq_job[k].sum = zq_acc_done;
    for (int m = 0; m < zq_nacc; m++) { zq_job[k].q[m] = zq_acc[m]; zq_ref[zq_acc[m]]++; }
    uint32_t slot = (addr >> 4) & 63, v;
    int done = zq_job_poll(k, sync || !zq_known[slot]);
    v = zq_last[slot];
    if (!done) v = zq_last[slot];
    if (zq_enabled) zq_start();
    return v;
}

/* ------------------------------------------------------------------ no backend */
#ifndef _WIN32
/* Weak: rsx_vk.c's definitions replace these at link time. With rsx_use_gpu 0 only flush_range and lazy_service (host.c,
 * unconditional, cheap) are ever reached. */
#define WEAK __attribute__((weak))
WEAK int rsx_gpu_init(void *window) { (void)window; return -1; }
WEAK int rsx_gpu_draw(unsigned prim, const uint32_t *elems, uint32_t nelems) { (void)prim; (void)elems; (void)nelems; return 0; }
WEAK int rsx_gpu_clear(uint32_t mask) { (void)mask; return 0; }
WEAK int rsx_gpu_blit(uint32_t src, uint32_t spitch, uint32_t sfmt, uint32_t sw, uint32_t sh, float u0, float v0, float dsdx, float dtdy,
                      uint32_t dst, uint32_t dpitch, uint32_t dfmt, int ox, int oy, int ow, int oh, int cx, int cy, int cw, int ch, uint32_t interp) {
    (void)src; (void)spitch; (void)sfmt; (void)sw; (void)sh; (void)u0; (void)v0; (void)dsdx; (void)dtdy; (void)dst; (void)dpitch; (void)dfmt;
    (void)ox; (void)oy; (void)ow; (void)oh; (void)cx; (void)cy; (void)cw; (void)ch; (void)interp; return 0;
}
WEAK void rsx_gpu_sync(void) {}
WEAK void rsx_gpu_flush_range(uint32_t addr, uint32_t size) { (void)addr; (void)size; }
WEAK void rsx_gpu_reload_range(uint32_t addr, uint32_t size) { (void)addr; (void)size; }
WEAK void rsx_gpu_lazy_service(void) { rsx_gpu_lazy_req = 0; }
WEAK void rsx_gpu_present(uint32_t buffer) { (void)buffer; }
WEAK int rsx_gpu_read_display(uint32_t buffer, uint32_t *bgrx, uint32_t w, uint32_t h) { (void)buffer; (void)bgrx; (void)w; (void)h; return 0; }
#undef WEAK
#endif
