/* Portable text/shape rasteriser for the in-game overlays; see overlay_text.h. stb_truetype does the glyphs.
 * Sizes follow GDI's CreateFontW(-N): N is the EM height in pixels -> stbtt_ScaleForMappingEmToPixels(N).
 * Single-threaded (static font + glyph cache, no locking). */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L   /* popen under -std=c11 */
#endif
#include "overlay_text.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

/* ---- fonts ---- */
typedef struct { unsigned char *data; stbtt_fontinfo fi; int ok; char path[512]; } face_t;
enum { F_REG, F_BOLD, F_FB, NFACE };
static face_t faces[NFACE];
static int inited, init_ok;

static int load_face(face_t *f, const char *path) {
    if (!path || !*path) return 0;
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    long n = 0;
    if (fseek(fp, 0, SEEK_END) == 0) n = ftell(fp);
    if (n <= 0 || n > 64 * 1024 * 1024 || fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return 0; }
    unsigned char *d = malloc((size_t)n);
    if (!d || fread(d, 1, (size_t)n, fp) != (size_t)n) { free(d); fclose(fp); return 0; }
    fclose(fp);
    int off = stbtt_GetFontOffsetForIndex(d, 0);   /* .ttc: first font */
    if (off < 0 || !stbtt_InitFont(&f->fi, d, off)) { free(d); return 0; }
    f->data = d; f->ok = 1; snprintf(f->path, sizeof f->path, "%s", path);
    return 1;
}

#ifndef _WIN32
static int fc_match(const char *pattern, char *out, size_t cap) {   /* fontconfig's file for a pattern */
    char cmd[160]; snprintf(cmd, sizeof cmd, "fc-match -f '%%{file}' '%s' 2>/dev/null", pattern);
    FILE *p = popen(cmd, "r");
    if (!p) return 0;
    size_t n = fread(out, 1, cap - 1, p); out[n] = 0;
    pclose(p);
    return n > 0;
}
#endif

static int load_first(face_t *f, const char *const *list) {
    for (; *list; list++) if (load_face(f, *list)) return 1;
    return 0;
}

int ovl_init(void) {
    if (inited) return init_ok;
    inited = 1;
    char buf[512];
    const char *env = getenv("MNR_FONT");
    int got = env && *env && load_face(&faces[F_REG], env);
#ifndef _WIN32
    if (!got && fc_match("sans-serif", buf, sizeof buf)) got = load_face(&faces[F_REG], buf);
#endif
    static const char *const reg_paths[] = {
        "/usr/share/fonts/google-noto/NotoSans-Regular.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", NULL};
    if (!got) got = load_first(&faces[F_REG], reg_paths);
#ifdef _WIN32
    if (!got) {   /* Windows (only reached by tests; the renderer uses GDI there) */
        const char *wd = getenv("WINDIR");
        snprintf(buf, sizeof buf, "%s\\Fonts\\segoeui.ttf", wd ? wd : "C:\\Windows");
        got = load_face(&faces[F_REG], buf) || load_face(&faces[F_REG], "C:\\Windows\\Fonts\\segoeui.ttf");
    }
#endif
    if (!got) { init_ok = 0; return 0; }

    /* bold: a real bold face of the same family when there is one (not with MNR_FONT; else glyphs are emboldened by 1px) */
    int custom = env && *env && strcmp(env, faces[F_REG].path) == 0;
    if (!custom) {
#ifndef _WIN32
        if (fc_match("sans-serif:bold", buf, sizeof buf) && strcmp(buf, faces[F_REG].path) != 0) load_face(&faces[F_BOLD], buf);
#else
        const char *wd = getenv("WINDIR");
        snprintf(buf, sizeof buf, "%s\\Fonts\\segoeuib.ttf", wd ? wd : "C:\\Windows");
        if (!load_face(&faces[F_BOLD], buf)) load_face(&faces[F_BOLD], "C:\\Windows\\Fonts\\segoeuib.ttf");
#endif
    }

    /* fallback for glyphs the main font lacks (symbols like U+2713) */
    static const char *const fb_paths[] = {
#ifdef _WIN32
        "C:\\Windows\\Fonts\\seguisym.ttf", "C:\\Windows\\Fonts\\arial.ttf",
#endif
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/google-noto/NotoSansSymbols2-Regular.ttf",
        "/usr/share/fonts/google-noto/NotoSansSymbols-Regular.ttf", NULL};
    for (const char *const *p = fb_paths; *p; p++)
        if (strcmp(*p, faces[F_REG].path) != 0 && load_face(&faces[F_FB], *p)) break;
    init_ok = 1;
    return 1;
}

/* ---- style: which face + whether bold is synthesised ---- */
enum { S_REG, S_BOLD, S_SYNTH, S_FB, S_FBSYNTH };   /* S_BOLD = real bold face of the main family */
typedef struct { int style; int g; uint32_t cp; } glyph_ref;

static face_t *style_face(int style) {
    return style == S_BOLD ? &faces[F_BOLD] : (style == S_FB || style == S_FBSYNTH) ? &faces[F_FB] : &faces[F_REG];
}
static int style_synth(int style) { return style == S_SYNTH || style == S_FBSYNTH; }

/* The face/glyph that draws cp: main font, else the fallback font, else '?'. */
static glyph_ref resolve(uint32_t cp, int bold) {
    glyph_ref r;
    if (cp == 0xA0) cp = ' ';
    int main_style = !bold ? S_REG : faces[F_BOLD].ok ? S_BOLD : S_SYNTH;
    int g = stbtt_FindGlyphIndex(&style_face(main_style)->fi, (int)cp);
    if (g) { r.style = main_style; r.g = g; r.cp = cp; return r; }
    if (faces[F_FB].ok && (g = stbtt_FindGlyphIndex(&faces[F_FB].fi, (int)cp)) != 0) {
        r.style = bold ? S_FBSYNTH : S_FB; r.g = g; r.cp = cp; return r;
    }
    r.style = main_style; r.cp = '?'; r.g = stbtt_FindGlyphIndex(&style_face(main_style)->fi, '?');
    return r;
}

static float style_scale(int style, int px) { return stbtt_ScaleForMappingEmToPixels(&style_face(style)->fi, (float)px); }
static float glyph_adv(glyph_ref r, int px) {
    int adv, lsb; stbtt_GetGlyphHMetrics(&style_face(r.style)->fi, r.g, &adv, &lsb);
    return adv * style_scale(r.style, px) + (style_synth(r.style) ? 1.0f : 0.0f);
}

/* ---- glyph cache: (codepoint, style, size, subpixel x) -> coverage bitmap ---- */
#define SUBS 4
typedef struct { uint32_t cp; int style, px, sub; uint8_t *bm; int w, h, xoff, yoff, used; } cglyph;
enum { CACHE_N = 2048, CACHE_MAX = 1400 };
static cglyph cache[CACHE_N];
static int cache_count;
static uint8_t cov_lut[256];   /* coverage boost: light text on dark reads thinner with plain linear blending */

static void cache_flush(void) {
    for (int i = 0; i < CACHE_N; i++) { free(cache[i].bm); cache[i].bm = NULL; cache[i].used = 0; }
    cache_count = 0;
}

static const cglyph *get_glyph(glyph_ref r, int px, int sub) {
    uint32_t h = (r.cp * 2654435761u) ^ ((uint32_t)px * 40503u) ^ ((uint32_t)r.style * 9973u) ^ ((uint32_t)sub * 131u);
    if (cache_count >= CACHE_MAX) cache_flush();
    if (!cov_lut[255]) for (int i = 0; i < 256; i++) cov_lut[i] = (uint8_t)(255.0 * pow(i / 255.0, 0.8) + 0.5);
    for (uint32_t i = h % CACHE_N;; i = (i + 1) % CACHE_N) {
        cglyph *c = &cache[i];
        if (c->used) { if (c->cp == r.cp && c->style == r.style && c->px == px && c->sub == sub) return c; continue; }
        face_t *f = style_face(r.style);
        float sc = style_scale(r.style, px), sx = sub / (float)SUBS;
        int x0, y0, x1, y1, syn = style_synth(r.style);
        stbtt_GetGlyphBitmapBoxSubpixel(&f->fi, r.g, sc, sc, sx, 0, &x0, &y0, &x1, &y1);
        int w = x1 - x0, hh = y1 - y0;
        c->cp = r.cp; c->style = r.style; c->px = px; c->sub = sub; c->used = 1; c->bm = NULL;
        c->xoff = x0; c->yoff = y0; c->w = 0; c->h = 0;
        if (w > 0 && hh > 0 && w < 4096 && hh < 4096) {
            int bw = w + (syn ? 1 : 0);
            uint8_t *bm = calloc((size_t)bw * hh, 1);
            if (bm) {
                stbtt_MakeGlyphBitmapSubpixel(&f->fi, bm, w, hh, bw, sc, sc, sx, 0, r.g);
                if (syn)   /* synthetic bold: the glyph drawn twice, 1px apart */
                    for (int y = 0; y < hh; y++) {
                        uint8_t *row = bm + (size_t)y * bw;
                        for (int x = bw - 1; x > 0; x--) { int a = row[x], b = row[x - 1]; row[x] = (uint8_t)(255 - (255 - a) * (255 - b) / 255); }
                    }
                for (int i2 = 0; i2 < bw * hh; i2++) bm[i2] = cov_lut[bm[i2]];
                c->bm = bm; c->w = bw; c->h = hh;
            }
        }
        cache_count++;
        return c;
    }
}

/* ---- pixels ---- */
static void blend_px(uint32_t *d, uint32_t argb, int cov) {   /* source-over of argb (alpha scaled by cov 0..255) onto *d */
    uint32_t sa = (((argb >> 24) & 255) * (uint32_t)cov + 127) / 255;
    if (!sa) return;
    uint32_t dst = *d, da = dst >> 24;
    uint32_t sr = (argb >> 16) & 255, sg = (argb >> 8) & 255, sb = argb & 255;
    if (sa == 255) { *d = 0xFF000000u | (sr << 16) | (sg << 8) | sb; return; }
    uint32_t dr = (dst >> 16) & 255, dg = (dst >> 8) & 255, db = dst & 255;
    if (da == 255) {
        uint32_t ia = 255 - sa;
        *d = 0xFF000000u | (((sr * sa + dr * ia + 127) / 255) << 16) | (((sg * sa + dg * ia + 127) / 255) << 8) | ((sb * sa + db * ia + 127) / 255);
        return;
    }
    uint32_t oa = sa + da * (255 - sa) / 255;   /* general straight-alpha case */
    if (!oa) { *d = 0; return; }
    uint32_t wd = da * (255 - sa) / 255;
    *d = (oa << 24) | (((sr * sa + dr * wd) / oa) << 16) | (((sg * sa + dg * wd) / oa) << 8) | ((sb * sa + db * wd) / oa);
}

void ovl_clear(ovl_canvas *c, uint32_t argb) {
    if (!c || !c->px) return;
    for (int y = 0; y < c->h; y++) { uint32_t *r = c->px + (size_t)y * c->stride; for (int x = 0; x < c->w; x++) r[x] = argb; }
}

void ovl_fill_rect(ovl_canvas *c, int x, int y, int w, int h, uint32_t argb) {
    if (!c || !c->px) return;
    int x1 = x + w, y1 = y + h;
    x = x < 0 ? 0 : x; y = y < 0 ? 0 : y; x1 = x1 > c->w ? c->w : x1; y1 = y1 > c->h ? c->h : y1;
    for (int j = y; j < y1; j++) {
        uint32_t *r = c->px + (size_t)j * c->stride;
        if ((argb >> 24) == 255) for (int i = x; i < x1; i++) r[i] = argb;
        else for (int i = x; i < x1; i++) blend_px(&r[i], argb, 255);
    }
}

void ovl_fill_ellipse(ovl_canvas *c, int x, int y, int w, int h, uint32_t argb) {
    if (!c || !c->px || w <= 0 || h <= 0) return;
    enum { SS = 4 };   /* 4x4 samples per pixel */
    float cx = x + w * 0.5f, cy = y + h * 0.5f, rx = w * 0.5f, ry = h * 0.5f;
    for (int j = y < 0 ? 0 : y; j < y + h && j < c->h; j++) {
        uint32_t *row = c->px + (size_t)j * c->stride;
        for (int i = x < 0 ? 0 : x; i < x + w && i < c->w; i++) {
            int in = 0;
            for (int sy = 0; sy < SS; sy++) for (int sx = 0; sx < SS; sx++) {
                float dx = (i + (sx + 0.5f) / SS - cx) / rx, dy = (j + (sy + 0.5f) / SS - cy) / ry;
                in += dx * dx + dy * dy <= 1.0f;
            }
            if (in) blend_px(&row[i], argb, in * 255 / (SS * SS));
        }
    }
}

/* ---- text ---- */
enum { MAXCP = 1024 };
static int decode(const uint16_t *s, int len, uint32_t *cp) {   /* UTF-16 -> code points (control chars dropped), count */
    int n = 0;
    if (!s) return 0;
    for (int i = 0; (len < 0 ? s[i] != 0 : i < len) && n < MAXCP; i++) {
        uint32_t u = s[i];
        if (u >= 0xD800 && u < 0xDC00 && (len < 0 ? s[i + 1] != 0 : i + 1 < len) && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) {
            u = 0x10000 + ((u - 0xD800) << 10) + (s[i + 1] - 0xDC00); i++;
        } else if (u >= 0xD800 && u < 0xE000) u = 0xFFFD;   /* lone surrogate */
        if (u < 0x20 || u == 0x7F) continue;
        cp[n++] = u;
    }
    return n;
}

typedef struct { glyph_ref r[MAXCP + 3]; float pen[MAXCP + 3]; int n; float total; } layout_t;

/* Positions (pen x of each glyph) and total width; kerning from the font's tables where both glyphs share a face. */
static void layout(layout_t *L, const uint32_t *cp, int n, int px, int bold) {
    float pen = 0;
    L->n = n;
    for (int i = 0; i < n; i++) {
        L->r[i] = resolve(cp[i], bold);
        if (i && L->r[i].style == L->r[i - 1].style) {
            face_t *f = style_face(L->r[i].style);
            pen += stbtt_GetGlyphKernAdvance(&f->fi, L->r[i - 1].g, L->r[i].g) * style_scale(L->r[i].style, px);
        }
        L->pen[i] = pen;
        pen += glyph_adv(L->r[i], px);
    }
    L->total = pen;
}

int ovl_text_width(const uint16_t *s, int len, int px_height, int bold) {
    static layout_t L; uint32_t cp[MAXCP];
    if (!ovl_init() || px_height <= 0) return 0;
    layout(&L, cp, decode(s, len, cp), px_height, bold);
    return (int)(L.total + 0.5f);
}

void ovl_draw_text(ovl_canvas *c, const uint16_t *s, int len, int x, int y, int w, int h, int px_height, int bold, uint32_t argb, int flags) {
    static layout_t L; uint32_t cp[MAXCP + 3];
    if (!c || !c->px || !ovl_init() || px_height <= 0 || w <= 0 || h <= 0) return;
    int n = decode(s, len, cp);
    layout(&L, cp, n, px_height, bold);
    if ((flags & OVL_ELLIPSIS) && L.total > (float)w) {   /* drop characters from the end until the text and "..." fit */
        static const uint32_t dots[3] = {'.', '.', '.'};
        layout_t D; layout(&D, dots, 3, px_height, bold);
        int keep = n;
        while (keep > 0 && L.pen[keep - 1] + glyph_adv(L.r[keep - 1], px_height) + D.total > (float)w) keep--;
        for (int i = 0; i < 3; i++) cp[keep + i] = '.';
        layout(&L, cp, keep + 3, px_height, bold);
        n = keep + 3;
    }
    int wid = (int)(L.total + 0.5f);
    int tx = x;
    switch (flags & 3) { case OVL_CENTER: tx = x + (w - wid) / 2; break; case OVL_RIGHT: tx = x + w - wid; break; default: break; }
    face_t *mf = &faces[F_REG];
    int asc, desc, gap; stbtt_GetFontVMetrics(&mf->fi, &asc, &desc, &gap);
    float sc = style_scale(S_REG, px_height);
    int ascent = (int)floorf(asc * sc + 0.5f), cell = ascent - (int)floorf(desc * sc - 0.5f);
    int ty = (flags & OVL_VCENTER) ? y + (h - cell) / 2 : y;
    int base = ty + ascent;
    int cx0 = x < 0 ? 0 : x, cy0 = y < 0 ? 0 : y, cx1 = x + w > c->w ? c->w : x + w, cy1 = y + h > c->h ? c->h : y + h;   /* clip rect */
    for (int i = 0; i < n; i++) {
        float p = tx + L.pen[i]; int ix = (int)floorf(p); int sub = (int)((p - ix) * SUBS); if (sub >= SUBS) sub = SUBS - 1;
        if (L.r[i].cp == ' ') continue;
        const cglyph *g = get_glyph(L.r[i], px_height, sub);
        if (!g->bm) continue;
        int gx = ix + g->xoff, gy = base + g->yoff;
        for (int j = 0; j < g->h; j++) {
            int py = gy + j; if (py < cy0 || py >= cy1) continue;
            uint32_t *row = c->px + (size_t)py * c->stride;
            const uint8_t *src = g->bm + (size_t)j * g->w;
            for (int k = 0; k < g->w; k++) {
                int pxx = gx + k; if (pxx < cx0 || pxx >= cx1 || !src[k]) continue;
                blend_px(&row[pxx], argb, src[k]);
            }
        }
    }
}
